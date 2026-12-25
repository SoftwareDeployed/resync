open Lwt.Syntax
open PokerTypes

let next_hand_delay = 2.8
let timing_rng = Random.State.make_self_init ()
let think_time = PokerPace.target_ms ~draw:(Random.State.int timing_rng)

(* Shared tables can outlive the host socket. Don't capture its solo driver. *)
let after_hand resume =
  PokerJournal.defer (fun () ->
      Lwt.async (fun () ->
          let* () = Lwt_unix.sleep next_hand_delay in
          resume ();
          Lwt.return_unit))

(* Server-only display options. No WebSocket intent can change them. *)
let cards_face_up = Sys.getenv_opt "POKER_CARDS_FACE_UP" = Some "true"
let show_jev_decisions =
  match Sys.getenv_opt "POKER_SHOW_JEV_DECISIONS" with
  | None | Some "true" -> true
  | Some _ -> false

module P = PokerProtocol

type admission = Solo | Host | Join of string | Restore of string
type failure = Invalid | Denied | Busy | Revoked
type ending = Idle | Left | Replaced | Resync | Released
type preconditions = { revision : int; hand : int; turn : int option }
type outcome = Applied | Rejected of string | Unknown
type view = { revision : int; status : Yojson.Safe.t; state : Yojson.Safe.t }
type event =
  | View of view * [ `Both | `Status | `State | `Refresh ]
  | Clock of Yojson.Safe.t
  | Thinking of Yojson.Safe.t
  | Decision of Yojson.Safe.t
  | Archive of Yojson.Safe.t
  | Replay of Yojson.Safe.t
  | Credential of string option
  | Notice of string
  | End of ending

module Journal = PokerJournal
open Mutation_result

type db = (module Caqti_lwt.CONNECTION)
type execution = {
  cursor : Action_guard.cursor;
  authorize : Action_guard.authorize;
  with_claim : Action_claim.t -> (db option -> Mutation_result.t Lwt.t) -> Mutation_result.t Lwt.t;
  apply : db option -> Yojson.Basic.t -> Mutation_result.t Lwt.t;
}

let receipts = In_memory_action_store.create ()

let decode (action : Yojson.Basic.t) =
  match action with
  | `Assoc fields when P.exact_fields ["revision"; "hand"; "turn"; "intent"] fields ->
      let get key = List.assoc key fields in
      (match get "revision", get "hand", get "turn" with
       | `Int revision, `Int hand, ((`Null | `Int _) as value) ->
           let turn = match value with `Int n -> Some n | _ -> None in
           Result.map (fun intent -> { revision; hand; turn }, intent)
             (P.parse_intent (Yojson.Basic.to_string (get "intent")))
       | _ -> Error "invalid_command")
  | _ -> Error "invalid_command"

(* A viewer is a one-shot attachment. Only the bridge keeps the viewer
   across changes of table; a participant opens a fresh one on each attach. *)
type viewer = {
  execution : unit -> execution option Lwt.t;
  serial : (unit -> unit Lwt.t) -> unit Lwt.t;
  admit : admission -> (unit, failure) result Lwt.t;
  apply : ?expected:preconditions -> P.intent -> outcome Lwt.t;
  projection : unit -> view option Lwt.t;
  release : unit -> unit;
  wake : unit -> unit;
  invalid : string -> unit Lwt.t;
}

let open_viewer ?store ?(wrap_connection=Fun.id) ?(bridge=false) ?(expired=fun () -> false)
    ~configured_model ~configured_key ~upstream_decision ~sink () =
  let game = ref (PokerEngine.createGame ~seed:(Random.int 1_073_741_823) ()) in
  let opponent_mode =
    ref (match configured_key () with Some _ -> PokerProtocol.Jev | None -> PokerProtocol.Local)
  in
  let closed = ref false in
  let solo = PokerSolo.create store in
  let membership = ref None in
  let journal () = match !membership with
    | None -> solo.log
    | Some member -> PokerSavedRoom.journal member in
  let owner_log () = match !membership with
    | None when Option.is_none solo.log -> solo.provisional
    | _ -> journal () in
  (* A reopen can install a new journal while a waiter is asleep. Follow
     the owner, not just the tail that was current when we entered. *)
  let rec ready () = match owner_log () with
    | None -> Lwt.return_true
    | Some log ->
        let* ok = Journal.ready log in
        match owner_log () with
        | Some next when ok && next != log -> ready ()
        | _ -> Lwt.return ok in
  let solo_lock = Lwt_mutex.create () in
  let serial f =
    let lock = match !membership with None -> solo_lock | Some m -> m.table.serial in
    Lwt_mutex.with_lock lock (fun () ->
        let* ok = ready () in
        if ok then f () else Lwt.fail_with "resync")
  in
  let clock = PokerClock.create PokerJournal.now in
  let changed = Lwt_condition.create () in
  let decision_in_flight = ref false in
  let next_hand_in_flight = ref false in
  let epoch = ref 0 in
  let wake () = Lwt_condition.signal changed () in
  let ended = ref false in
  let emit event =
    if not !closed && not !ended then begin sink event; wake () end
  in
  let finish reason =
    if not !ended then begin ended := true; sink (End reason); wake () end
  in
  let revision = ref 0 in
  let position () =
    let hand, memory = match !membership with
      | None -> (!game).handNumber, !revision
      | Some m -> m.table.game.handNumber, m.table.revision in
    let revision = match journal () with
      | Some log -> log.revision
      | None -> memory in
    { revision; hand; turn = Option.map (fun (v : PokerClock.turn) -> v.id) clock.turn }
  in
  let solo_state () =
    PokerProtocol.observe_turn clock !game PokerEngine.humanIndex;
    P.state_event ~clock ~cards_face_up
      ~sitting_out:(if clock.sitting_out then [0] else []) !game
  in
  let status () =
    P.status_event ~persistent:(Option.is_some store) ~available:(configured_key () <> None)
      ~model:(configured_model ()) ~show_jev_decisions !opponent_mode
  in
  let view state = { revision = (position ()).revision; status = status (); state } in
  let project () = view (match !membership with
    | None -> solo_state ()
    | Some m -> PokerRoom.projection m.table m.seat)
  in
  let send_status () = emit (View (project (), `Status)) in
  let send_error message = emit (Notice message) in
  (* Room.sit and restore can synchronously broadcast before returning
     the new seat. Bind the projection to that seat before delivery. *)
  let buffering = ref false and buffered = Queue.create () in
  let replacing = ref false and last_view = ref None in
  (* Retire on the last confirmed baseline. Only a fresh attachment sees
     revision one of the new journal, never a clear on this binding. *)
  let replace token =
    emit (Credential (Some token));
    finish Replaced
  in
  let deliver = function
    | P.Quarantine -> finish Resync
    | P.State state ->
        let next = view state in
        if not !ended then last_view := Some next;
        emit (View (next, `State))
    | P.Clock json ->
        let next = project () in
        last_view := Some next;
        emit (Clock json); emit (View (next, `Refresh))
    | P.Credential None when not bridge && Option.is_some !membership -> replacing := true
    | P.Credential (Some token) when !replacing -> replace token
    | P.Credential token -> emit (Credential token)
    | P.Archive json -> emit (Archive json)
    | P.Replay_result json -> emit (Replay json)
    | P.Notice message -> send_error message
  in
  let enqueue event =
    Journal.defer (fun () -> if !buffering then Queue.add event buffered else deliver event)
  in
  let invalidate_work () =
    incr epoch;
    decision_in_flight := false;
    next_hand_in_flight := false
  in
  (* Observe the clock before saving it; generate the wire countdown
     after COMMIT, so database latency cannot extend a turn. *)
  let persist ?decision ?diagnostic notify =
    PokerProtocol.observe_turn clock !game PokerEngine.humanIndex;
    if Option.is_none store then incr revision;
    PokerSolo.publish solo ~mode:!opponent_mode ~clock ~send:enqueue
      ~game:!game ~decision ~diagnostic (fun () -> if not !closed then notify ())
  in
  let live () =
    not (!closed || !ended || expired ()) && clock.now () < clock.idle_at
  in
  let rec drive () =
    if live () && not clock.sitting_out && not !decision_in_flight then
      let current = !game in
      if current.handOver then schedule_next_hand ()
      else if PokerEngine.isRunout current then begin
        let token = !epoch in
        decision_in_flight := true;
        Lwt.async (fun () ->
            let* () = Lwt_unix.sleep (PokerSolo.delay solo) in
            let* ok = ready () in
            if ok && live () && !epoch = token && !game == current then
              commit (PokerEngine.advanceStreet ~paced:true current);
            Lwt.return_unit)
      end
      else
        match current.currentPlayer with
        | Some index when index <> PokerEngine.humanIndex ->
            let target = think_time current index in
            (match !opponent_mode with
             | PokerProtocol.Local ->
                 schedule_local ~delay:(PokerPace.remaining_seconds ~target ~elapsed:0) ()
             | PokerProtocol.Jev -> schedule_jev target)
        | _ -> ()
  and commit ?decision ?diagnostic next =
    invalidate_work ();
    if !game != next then solo.due_ms <- None;
    game := next;
    persist ?decision ?diagnostic (fun () ->
        Option.iter (fun event -> emit (Decision event)) decision;
        enqueue (State (solo_state ()));
        drive ())
  and play_computer before index request ~timing ~fallback decision action =
    match PokerEngine.applyAction ~paced:true before index action with
    | Error message when Option.is_some decision ->
        local_move before index request ~timing ~fallback:message
    | Error message -> decision_in_flight := false; send_error message
    | Ok next ->
        let diagnostic = Option.map (fun _ ->
            PokerSolo.diagnostic request action ~decision ~fallback ~timing) store in
        let event = match decision with
          | Some d when show_jev_decisions ->
              Some (PokerProtocol.jev_decision_event ~timing ~seat:index
                ~hand_number:before.handNumber ~street:before.street
                ~action_label:(PokerProtocol.decision_label request action) d)
          | _ -> None in
        commit ?decision:event ?diagnostic next
  and local_move before index request ~timing ~fallback =
    if fallback <> "" then
      send_error ("Jev fallback | " ^ before.players.(index).name
                  ^ " used local rules (" ^ fallback ^ ")");
    play_computer before index request ~timing ~fallback None
      (PokerComputer.chooseAction before index)
  and schedule_local ~delay () =
    let before = !game and token = !epoch in
    let index = Option.get before.currentPlayer in
    decision_in_flight := true;
    Lwt.async (fun () ->
        let started = clock.now () in
        let* () = Lwt_unix.sleep delay in
        let* ok = ready () in
        if ok && live () && token = !epoch && !game == before then
          local_move before index (PokerProtocol.decision_request before index)
            ~timing:(0, clock.now () - started) ~fallback:"";
        Lwt.return_unit)
  and schedule_jev target =
    let before = !game and token = !epoch in
    let index = Option.get before.currentPlayer in
    let request = PokerProtocol.decision_request before index in
    let model = configured_model () in
    let current () = live () && token = !epoch && !game == before in
    decision_in_flight := true;
    Lwt.async (fun () ->
        emit (Thinking (P.thinking_event ~seat:index
            ~hand_number:before.handNumber ~street:before.street ~model));
        if not (current ()) then Lwt.return_unit else
        let started = clock.now () in
        let* response = match configured_key () with
          | None -> Lwt.return (Error "Jev is not configured")
          | Some key ->
              let+ response = upstream_decision ~key (JevDecision.upstream_body ~model request) in
              match response with
              | Error `Timeout -> Error "Jev timed out"
              | Error `Upstream -> Error "Jev is unavailable"
              | Ok body -> JevDecision.parse_response ~request body
        in
        let received = clock.now () in
        let remaining = PokerPace.remaining_seconds ~target ~elapsed:(received - started) in
        let* () = if remaining > 0. then Lwt_unix.sleep remaining else Lwt.return_unit in
        let* ok = ready () in
        if ok && current () then begin
          let timing = received - started, clock.now () - received in
          let local fallback = local_move before index request ~timing ~fallback in
          match response with
          | Error message -> local message
          | Ok decision ->
              match PokerProtocol.action_of_decision decision with
              | Error message -> local message
              | Ok action ->
                  play_computer before index request ~timing ~fallback:"" (Some decision) action
        end;
        Lwt.return_unit)
  and schedule_next_hand () =
    let before = !game in
    if
      (not !next_hand_in_flight) && before.handOver
      && before.players.(PokerEngine.humanIndex).chips > 0
      && PokerEngine.fundedCount before >= 2
    then begin
      let token = !epoch in
      let hand_number = before.handNumber in
      let snapshot = PokerProtocol.native_snapshot before in
      next_hand_in_flight := true;
      Lwt.async (fun () ->
          let* () = Lwt_unix.sleep (PokerSolo.delay solo) in
            let* ok = ready () in
          if
            ok && live () && !epoch = token && !next_hand_in_flight
            && (!game).handNumber = hand_number && (!game).handOver
            && (!game).players.(PokerEngine.humanIndex).chips > 0
            && PokerEngine.fundedCount !game >= 2
            && PokerProtocol.native_snapshot !game = snapshot
          then begin
            next_hand_in_flight := false;
            match PokerEngine.startHand ~paced:true before with
            | Ok next -> commit next; Lwt.return_unit
            | Error message -> send_error message; Lwt.return_unit
          end
          else Lwt.return_unit)
    end
  in
  (* Private tables share the native engine, never the solo driver,
     opponent scheduler or Jev requests. A socket owns exactly one seat. *)
  let enter open_room =
    if (!game).handNumber <> 0 then Error "Return to the lobby before changing tables."
    else Result.map (fun member ->
        invalidate_work ();
        membership := Some member) (open_room ())
  in
  let solo_action action =
    Result.map (fun next ->
        PokerClock.finish_turn clock;
        commit next)
      (PokerEngine.applyAction ~paced:true !game PokerEngine.humanIndex action)
  in
  let handle_intent intent =
    match !membership, intent with
    | Some member, intent -> PokerRoom.handle member intent
    | None, PokerProtocol.Host ->
        let setup table = match store with
          | Some db -> PokerSavedRoom.hook db table
          | None -> table.PokerRoom.identity <- Some (Journal.random_id ()) in
        enter (fun () ->
            PokerRoom.host_with setup ~clock ~after_hand
              ~code:(Dream.to_base64url (Dream.random 18)) ~send:enqueue)
    | None, PokerProtocol.Join code ->
        enter (fun () -> PokerRoom.join ~clock ~code ~send:enqueue)
    | None, PokerProtocol.Leave -> Error "You are not at a private table."
    | None, (PokerProtocol.Return _ | Restore _ | Replay _) -> Error "No matching table."
    | None, PokerProtocol.Resume when clock.sitting_out ->
        clock.sitting_out <- false;
        commit !game;
        Ok ()
    | None, PokerProtocol.Resume -> Error "You are already playing."
    | None, PokerProtocol.Time id ->
        if PokerClock.extend clock id then begin
          persist (fun () -> enqueue (Clock (P.clock_event ~owner:true clock)));
          Ok ()
        end else Error "Extra time is not available."
    | None, PokerProtocol.Restart ->
        clock.sitting_out <- false;
        commit (PokerEngine.restart ~seed:((!game).rngSeed + 97) ());
        Ok ()
    | None, _ when clock.sitting_out -> Error "Return to the table first."
    | None, PokerProtocol.Deal -> Result.map commit (PokerEngine.startHand ~paced:true !game)
    | None, PokerProtocol.Set_mode mode ->
        if mode <> !opponent_mode then begin
          opponent_mode := mode;
          invalidate_work ();
          persist (fun () -> send_status (); drive ())
        end;
        Ok ()
    | None, PokerProtocol.Act action -> solo_action action
  in
  let expire_turn () =
    match !membership with
    | Some member -> PokerRoom.timeout member
    | None ->
        clock.sitting_out <- true;
        solo_action Fold
  in
  let rec restore ~retry db token =
    let* saved = PokerJournal.load db ~token in
    if not (live ()) then Lwt.return (Error Busy) else match saved with
    | None ->
        enqueue (PokerJournal.session None);
        send_error "The previous session has ended.";
        Lwt.return (Error Revoked)
    | Some loaded ->
        buffering := Yojson.Safe.Util.member "kind" loaded.meta = `String "private";
        let* restored =
          match Yojson.Safe.Util.member "kind" loaded.meta with
          | `String "private" ->
              let+ result = PokerSavedRoom.restore loaded ~token ~clock ~send:enqueue ~after_hand in
              Result.map (fun member -> membership := Some member) result
          | `String "solo" ->
              let+ result = PokerSolo.restore solo loaded ~token ~clock ~send:enqueue in
              Result.map (fun mode ->
                  game := loaded.game;
                  opponent_mode := mode;
                  send_status ();
                  if show_jev_decisions && Option.is_some (configured_key ()) then
                    List.iter (fun event -> emit (Decision event)) (List.rev solo.recent);
                  deliver (State (solo_state ()));
                  drive ()) result
          | _ -> Lwt.fail_with "Invalid table"
        in
        (match restored, retry with
         | Ok (), _ when not (live ()) ->
             Option.iter PokerSavedRoom.disconnect !membership;
             membership := None;
             PokerSolo.release solo;
             Lwt.return (Error Busy)
         | Ok (), _ -> PokerClock.activity clock; Lwt.return (Ok ())
         | Error _, delay :: rest ->
             (* The previous socket may still be draining through the
                proxy. Reload from storage after each bounded delay;
                never evict the writer or reuse a stale checkpoint. *)
             let* () = Lwt_unix.sleep delay in
             restore ~retry:rest db token
         | Error message, [] ->
             (* Keep the token on transient failures, including duplicate
                sockets. Only a confirmed missing membership clears it. *)
             send_error message;
             Lwt.return (Error Busy))
  in
  let leave member =
    let log = PokerSavedRoom.journal member in
    PokerRoom.leave member;
    membership := None;
    let* () = match log with
      | None -> Lwt.return_unit
      | Some log ->
          let* ok = PokerJournal.ready log in
          if not ok then Lwt.fail_with "Could not close seat"
          else begin enqueue (PokerJournal.session None); Lwt.return_unit end in
    PokerClock.activity clock;
    if bridge then begin
      send_status ();
      enqueue (State (solo_state ()))
    end;
    Lwt.return_unit
  in
  (* Never let replay I/O stall a live action behind a slow database
     read. Keep at most one query and the newest pending selection. *)
  let reading = ref false and pending = ref None in
  let rec read_replay () =
    match !pending with
    | None -> reading := false; Lwt.return_unit
    | Some (log, seat, number, request_id) ->
        pending := None;
        let current () =
          not !closed && Option.fold ~none:false ~some:((==) log) (journal ()) in
        let send text = if current () then enqueue text in
        let* () = if not (current ()) then Lwt.return_unit else
          Lwt.catch
            (fun () -> PokerJournal.replay log ~seat ~number ~request_id ~send)
            (fun _ ->
               send (P.Replay_result (PokerProtocol.envelope "replay"
                 ["number", `Int number; "requestId", `Int request_id; "events", `List []]));
               Lwt.return_unit)
        in
        read_replay ()
  in
  let admitted = ref false in
  let current () =
    not (!closed || !ended || expired ()) &&
    match !membership with
    | None -> true
    | Some m -> not m.table.disposed &&
        match m.table.seats.(m.seat) with
        | Some c -> c.online && c.clock == clock
        | None -> false
  in
  let release () =
    if not !closed then begin
      closed := true;
      invalidate_work ();
      let detach () =
        PokerSolo.release solo;
        Option.iter (fun (m : PokerRoom.member) ->
            match m.table.seats.(m.seat) with
            | Some c when c.clock == clock && c.online -> PokerSavedRoom.disconnect m
            | _ -> ()) !membership in
      (match owner_log () with
       | Some log when log.guarded ->
           Lwt.async (fun () -> let+ _ = Journal.ready log in detach ())
       | _ -> detach ());
      finish Released
    end
  in
  let rec watch () =
    let* ok = ready () in
    if !ended then Lwt.return_unit
    else if not ok || not (current ()) then (finish Resync; Lwt.return_unit)
    else match PokerClock.due clock with
    | `Disconnect -> finish Idle; Lwt.return_unit
    | `Fold ->
        (match expire_turn () with Ok () -> watch () | Error _ -> finish Resync; Lwt.return_unit)
    | `Wait ms ->
        let* () = Lwt.pick [ Lwt_unix.sleep (float ms /. 1000.); Lwt_condition.wait changed ] in
        watch ()
  in
  let valid n s = String.length s = n &&
    String.for_all (function 'A'..'Z' | 'a'..'z' | '0'..'9' | '-' | '_' -> true | _ -> false) s in
  let admitting = ref false in
  let rec ready_to_join code =
    match Hashtbl.find_opt PokerSavedRoom.active code with
    | None -> Lwt.return_true
    | Some live ->
        let* ok = Journal.ready live.log in
        match Hashtbl.find_opt PokerSavedRoom.active code with
        | Some next when ok && next != live -> ready_to_join code
        | _ -> Lwt.return ok
  in
  let admit_once (admission : admission) =
    let first = not !admitted in
    let* result = match admission with
      | _ when not (current ()) || (not first && not bridge) -> Lwt.return (Error Denied)
      | Join code when not (valid 24 code) -> Lwt.return (Error Invalid)
      | Restore token when not (valid 43 token) -> Lwt.return (Error Invalid)
      | Solo when first ->
          emit (View (project (), `Both));
          Lwt.return (Ok ())
      | Solo -> Lwt.return (Error Denied)
      | Restore token when !membership = None && (!game).handNumber = 0 ->
          (match store with
           | None -> send_error "Sessions are not enabled."; Lwt.return (Error Denied)
           | Some db ->
               let retry = if bridge then [0.25; 0.5; 1.; 1.5] else [] in
               Lwt.catch (fun () -> restore ~retry db token)
                 (function Lwt.Canceled -> Lwt.fail Lwt.Canceled
                     | exn -> if bridge then Lwt.fail exn else Lwt.return (Error Busy)))
      | Restore _ -> send_error (if Option.is_none !membership then "No matching table."
                                 else "Leave this table first."); Lwt.return (Error Denied)
      | Host | Join _ ->
          let* ok = match admission with
            | Join code -> ready_to_join code
            | _ -> Lwt.return_true in
          if not ok || not (current ()) then Lwt.return (Error Busy) else begin
            buffering := true;
            match handle_intent (match admission with Join s -> P.Join s | _ -> P.Host) with
            | Error message -> send_error message; Lwt.return (Error Denied)
            | Ok () ->
                PokerClock.activity clock;
                let* ok = if bridge then Lwt.return_true else ready () in
                Lwt.return (if ok && current () then Ok () else Error Busy)
          end in
    buffering := false;
    if Result.is_ok result then begin
      Queue.iter deliver buffered;
      admitted := true;
      if first then Lwt.async watch
    end;
    Queue.clear buffered;
    result |> Lwt.return
  in
  let admit admission =
    if !admitting then Lwt.return (Error Busy)
    else begin
      admitting := true;
      Lwt.finalize (fun () -> admit_once admission)
        (fun () -> admitting := false; Lwt.return_unit)
    end
  in
  let check expected =
    let actual = position () in
    match expected with
    | Some (p : preconditions) when p.revision <> actual.revision -> Error "stale_revision"
    | Some p when p.hand <> actual.hand -> Error "stale_hand"
    | Some p when p.turn <> actual.turn -> Error "stale_turn"
    | _ -> Ok ()
  in
  let apply_now intent =
    match (intent : P.intent) with
    | Host | Join _ | Restore _ -> Lwt.return (Rejected "invalid_command")
    | Replay (number, request_id) ->
        (match journal () with
         | None -> if bridge then send_error "No saved hands."; Lwt.return (Rejected "no_archive")
         | Some log ->
             let seat = match !membership with None -> 0 | Some m -> m.seat in
             pending := Some (log, seat, number, request_id);
             Journal.defer (fun () ->
                 if not !reading then begin reading := true; Lwt.async read_replay end);
             Lwt.return Applied)
    | Leave when Option.is_some !membership ->
        if bridge then (let+ () = leave (Option.get !membership) in Applied)
        else begin
          PokerRoom.leave (Option.get !membership);
          Journal.defer (fun () -> finish Left);
          Lwt.return Applied
        end
    | _ ->
        match handle_intent intent with
        | Error message ->
            if bridge then send_error message;
            let code = match intent with
              | Act _ | Time _ when clock.turn = None -> "out_of_turn"
              | Time id when (position ()).turn <> Some id -> "stale_turn"
              | _ -> "illegal_move" in
            Lwt.return (Rejected code)
        | Ok () ->
            (match intent with Set_mode _ -> () | _ -> PokerClock.activity clock);
            if not bridge && intent = P.Restart && !membership = None
               && Option.is_some solo.log then Journal.defer (fun () -> finish Left);
            Lwt.return Applied
  in
  let receive ?expected f =
    let* ok = ready () in
    if not ok || !admitting || not !admitted || not (current ()) then Lwt.return Unknown else
    match check expected, PokerClock.due clock with
    | Error code, _ -> Lwt.return (Rejected code)
    | Ok (), `Fold when Option.is_some expected -> Lwt.return (Rejected "stale_turn")
    | Ok (), `Disconnect -> finish Idle; Lwt.return Unknown
    | Ok (), `Fold ->
        (match expire_turn () with
         | Ok () -> Lwt.return (Rejected "stale_turn")
         | Error _ -> finish Resync; Lwt.return Unknown)
    | Ok (), `Wait _ -> f ()
  in
  let apply ?expected (intent : P.intent) =
    if not bridge && Option.is_some store then Lwt.return (Rejected "guard_required")
    else receive ?expected (fun () -> match intent with
      | (P.Host | Join _ | Restore _) when bridge ->
          let+ result = admit (match intent with Join s -> Join s | Restore s -> Restore s | _ -> Host) in
          if Result.is_ok result then Applied else Rejected "denied"
      | _ -> apply_now intent)
  in
  let invalid message =
    let+ _ = receive (fun () -> send_error message; Lwt.return (Rejected "invalid_command")) in ()
  in
  let projection () =
    let+ ok = ready () in
    if !replacing then !last_view
    else if ok && !admitted && current () then Some (project ()) else None
  in
  let occupant = Journal.random_id () and solo_id = Journal.random_id () in
  let scope () =
    let id, principal = match store, !membership with
      | None, None -> solo_id, occupant
      | None, Some m -> Option.get m.table.identity, occupant
      | Some pool, _ ->
          let log = match journal () with
            | Some log -> log
            | None -> PokerSolo.prepare solo pool in
          let seat = match !membership with None -> 0 | Some m -> m.seat in
          let hash = match log.provisional with
            | Some token -> Journal.digest token
            | None -> List.assoc seat log.members in
          log.id, hash in
    { Action_claim.resource = "river-room/v1/" ^ id; principal = "occupant/" ^ principal }
  in
  let quarantine member =
    invalidate_work ();
    PokerSolo.release solo;
    Option.iter (fun (m : PokerRoom.member) ->
        (match PokerSavedRoom.find m.table with
         | Some live -> PokerSavedRoom.discard live
         | None -> PokerRoom.dispose m.table);
        PokerRoom.iter m.table (fun _ c -> Journal.deliver c.send P.Quarantine)) member;
    finish Resync
  in
  let execution_for identity cursor =
    let authorized () = current () && scope () = identity in
    let authorize () =
      let+ ok = ready () in
      if not ok then failwith "resync"
      else if authorized () then Ok identity
      else Error "revoked"
    in
    let apply db action =
      match Lwt.get Journal.capture, decode action with
      | None, _ -> Lwt.return NoAck
      | _, Error _ -> Lwt.return (Ack (Error "invalid_command"))
      | Some batch, Ok (expected, intent) ->
          let* outcome =
            if not (authorized ()) then Lwt.return Unknown
            else match check (Some expected), PokerClock.due clock with
              | Error code, _ -> Lwt.return (Rejected code)
              | Ok (), (`Disconnect | `Fold) -> Lwt.return (Rejected "stale_turn")
              | Ok (), `Wait _ ->
                  batch.entered <- true;
                  apply_now intent in
          match outcome with
          | Rejected code -> Lwt.return (Ack (Error code))
          | Unknown -> Lwt.return NoAck
          | Applied ->
              let* () = match db with
                | None -> Lwt.return_unit
                | Some db -> Journal.commit_on db batch in
              Lwt.return (Ack (Ok ()))
    in
    let with_claim claim callback =
      let* ok = ready () in
      if not ok || not (authorized ()) then Lwt.return NoAck else
      let member = !membership in
      let batch = Journal.begin_command (owner_log ()) in
      let invoke db () = Lwt.with_value Journal.capture (Some batch) (fun () -> callback db) in
      let* result = Lwt.catch (fun () ->
          match store with
          | None -> In_memory_action_store.with_claim receipts claim (invoke None)
          | Some pool -> PokerStore.with_connection pool (fun connection ->
              let db = wrap_connection connection in
              Sql_action_store.with_claim db claim (invoke (Some db))))
          (fun _ -> Lwt.return NoAck) in
      let finish_batch failed =
        Journal.finish batch ~failed;
        wake () in
      match result with
      | NoAck when not batch.entered && not (current ()) ->
          (* A detach during acquisition aborted the claim before play.
             No speculative engine state exists to quarantine. *)
          finish_batch false;
          Lwt.return NoAck
      | NoAck ->
          Fun.protect ~finally:(fun () -> finish_batch true) (fun () -> quarantine member);
          Lwt.return NoAck
      | Ack (Ok ()) when not (Queue.is_empty batch.writes && Queue.is_empty batch.notifications) ->
          (* The guard advances the cursor before calling this hook. Keep
             the game fenced until the new baseline can include that cursor. *)
          Lwt.return (Ack_after_commit (fun () ->
              if Lwt.is_sleeping batch.barrier then
                Fun.protect ~finally:(fun () -> finish_batch false) (fun () -> Journal.publish batch);
              Lwt.return_unit))
      | _ -> finish_batch false; Lwt.return result
    in
    { cursor; authorize; with_claim; apply }
  in
  let cached = ref None in
  let execution () =
    let* ok = ready () in
    if bridge || not ok || not !admitted || not (current ()) then Lwt.return_none else
    match !cached with
    | Some job -> Lwt.protected job
    | None ->
        let identity = scope () in
        let job =
          let* cursor = match store with
            | None -> Lwt.return (Action_guard.cursor ~scope:identity ~last_processed:0)
            | Some pool ->
                PokerStore.with_connection pool (fun db -> Sql_action_store.load_cursor db ~scope:identity) in
          let+ ok = ready () in
          if ok && current () && scope () = identity then Some (execution_for identity cursor)
          else None in
        cached := Some job;
        Lwt.protected job
  in
  { admit; apply; release; projection; wake; invalid; execution; serial }
