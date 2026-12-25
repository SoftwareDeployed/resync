open Lwt.Syntax
open PokerTypes

let next_hand_delay = 2.8
let timing_rng = Random.State.make_self_init ()
let think_time = PokerPace.target_ms ~draw:(Random.State.int timing_rng)

(* Shared tables can outlive the host socket. Don't capture its solo driver. *)
let after_hand resume =
  Lwt.async (fun () ->
      let* () = Lwt_unix.sleep next_hand_delay in
      resume ();
      Lwt.return_unit)

(* Server-only display options. No WebSocket intent can change them. *)
let cards_face_up = Sys.getenv_opt "POKER_CARDS_FACE_UP" = Some "true"
let show_jev_decisions =
  match Sys.getenv_opt "POKER_SHOW_JEV_DECISIONS" with
  | None | Some "true" -> true
  | Some _ -> false

let handler ?store ?(heartbeat_timeout_ms = 15_000) ~configured_model ~configured_key ~upstream_decision request =
  let origin = Dream.header request "origin" in
  let host = Dream.header request "host" in
  if not (PokerProtocol.origin_allowed ~origin ~host) then
    Dream.respond ~status:`Forbidden "WebSocket origin is not allowed"
  else
    Dream.websocket (fun socket ->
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
      let ready () = match journal () with
        | None -> Lwt.return_true
        | Some log -> PokerJournal.ready log in
      let clock = PokerClock.create (fun () ->
          Int64.to_int (Int64.div (Mtime_clock.elapsed_ns ()) 1_000_000L)) in
      let changed = Lwt_condition.create () in
      (* Only heartbeat-capable clients opt into this transport lease. A lost
         close frame must not hold a saved seat until the ten-minute idle alarm.
         Keep it out of the player clock and the persisted checkpoint. *)
      let heartbeat_deadline = ref None in
      let first_ping = Lwt_condition.create () in
      let expired () = Option.fold ~none:false
          ~some:(fun deadline -> clock.now () >= deadline) !heartbeat_deadline in
      (* Never wait for the journal here. A renewal only moves the deadline
         later, so the previous alarm can wake and recheck it. *)
      let rec watch_transport () =
        match !heartbeat_deadline with
        | None ->
            let* () = Lwt_condition.wait first_ping in
            watch_transport ()
        | Some deadline ->
            let remaining = deadline - clock.now () in
            if remaining <= 0 then Lwt.return `Closed else
            let* () = Lwt_unix.sleep (float remaining /. 1000.) in
            watch_transport ()
      in
      let decision_in_flight = ref false in
      let next_hand_in_flight = ref false in
      let epoch = ref 0 in
      let send_tail = ref Lwt.return_unit in
      let send_text text =
        if !closed then Lwt.return_unit
        else
          let operation =
            Lwt.catch
              (fun () ->
                 let* () = !send_tail in
                 if !closed then Lwt.return_unit else Dream.send socket text)
              (fun _exn -> Lwt.return_unit)
          in
          send_tail := operation;
          operation
      in
      let enqueue text =
        Lwt.ignore_result (send_text text);
        Lwt_condition.signal changed ()
      in
      let solo_state () =
        PokerProtocol.observe_turn clock !game PokerEngine.humanIndex;
        PokerProtocol.state_message ~clock ~cards_face_up
          ~sitting_out:(if clock.sitting_out then [0] else []) !game
      in
      let send_error message = enqueue (PokerProtocol.error_message message) in
      let status () =
        PokerProtocol.status_message ~persistent:(Option.is_some store) ~available:(configured_key () <> None)
          ~model:(configured_model ()) ~show_jev_decisions !opponent_mode
      in
      let send_status () = enqueue (status ()) in
      let invalidate_work () =
        incr epoch;
        decision_in_flight := false;
        next_hand_in_flight := false
      in
      (* Observe the clock before saving it; generate the wire countdown
         after COMMIT, so database latency cannot extend a turn. *)
      let persist ?decision ?diagnostic notify =
        PokerProtocol.observe_turn clock !game PokerEngine.humanIndex;
        PokerSolo.publish solo ~mode:!opponent_mode ~clock ~send:enqueue
          ~game:!game ~decision ~diagnostic (fun () -> if not !closed then notify ())
      in
      let rec drive () =
        if not !closed && not clock.sitting_out && not !decision_in_flight then
          let current = !game in
          if current.handOver then schedule_next_hand ()
          else if PokerEngine.isRunout current then begin
            let token = !epoch in
            decision_in_flight := true;
            Lwt.async (fun () ->
                let* () = Lwt_unix.sleep (PokerSolo.delay solo) in
                if not !closed && !epoch = token && !game == current then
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
            Option.iter (fun event -> enqueue (PokerProtocol.message event)) decision;
            enqueue (solo_state ());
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
            if not !closed && token = !epoch && !game == before then
              local_move before index (PokerProtocol.decision_request before index)
                ~timing:(0, clock.now () - started) ~fallback:"";
            Lwt.return_unit)
      and schedule_jev target =
        let before = !game and token = !epoch in
        let index = Option.get before.currentPlayer in
        let request = PokerProtocol.decision_request before index in
        let model = configured_model () in
        let current () = not !closed && token = !epoch && !game == before in
        decision_in_flight := true;
        Lwt.async (fun () ->
            let* () = send_text (PokerProtocol.thinking_message ~seat:index
                ~hand_number:before.handNumber ~street:before.street ~model) in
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
            if current () then begin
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
              if
                (not !closed) && !epoch = token && !next_hand_in_flight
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
            let setup table = Option.iter (fun db -> PokerSavedRoom.hook db table) store in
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
              persist (fun () -> enqueue (PokerProtocol.clock_message ~owner:true clock));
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
        match saved with
        | None ->
            enqueue (PokerJournal.session None);
            send_error "The previous session has ended.";
            Lwt.return_unit
        | Some loaded ->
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
                        List.iter (fun event -> enqueue (PokerProtocol.message event)) (List.rev solo.recent);
                      enqueue (solo_state ());
                      drive ()) result
              | _ -> Lwt.fail_with "Invalid table"
            in
            (match restored, retry with
             | Ok (), _ -> PokerClock.activity clock; Lwt.return_unit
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
                 Lwt.return_unit)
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
        send_status ();
        enqueue (solo_state ());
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
                   send (PokerProtocol.message (PokerProtocol.envelope "replay"
                     ["number", `Int number; "requestId", `Int request_id; "events", `List []]));
                   Lwt.return_unit)
            in
            read_replay ()
      in
      (* Replay is a read, not a turn or lease extension. Ignore credentials
         submitted after joining or dealing; a socket cannot switch owners. *)
      let receive (frame : (PokerProtocol.intent, string) result) = match frame with
        | Error message -> send_error message; Lwt.return_unit
        | Ok (Restore token) when !membership = None && (!game).handNumber = 0 ->
            (match store with
             | None -> send_error "Sessions are not enabled."; Lwt.return_unit
             | Some db -> restore ~retry:[0.25; 0.5; 1.; 1.5] db token)
        | Ok (Replay (number, request_id)) ->
            (match journal () with
             | None -> send_error "No saved hands."; Lwt.return_unit
             | Some log ->
                 let seat = match !membership with None -> 0 | Some m -> m.seat in
                 pending := Some (log, seat, number, request_id);
                 if not !reading then begin reading := true; Lwt.async read_replay end;
                 Lwt.return_unit)
        | Ok Leave when Option.is_some !membership -> leave (Option.get !membership)
        | Ok intent ->
            (match handle_intent intent with
             | Error message -> send_error message
             | Ok () -> (match intent with Set_mode _ -> () | _ -> PokerClock.activity clock));
            Lwt.return_unit
      in
      let receive_game frame =
        let* ok = ready () in
        if !closed || not ok || expired () then Lwt.return `Closed else
        match PokerClock.due clock with
        | `Disconnect -> Lwt.return `Idle
        | `Fold ->
            (* Don't allow a late action to win a race with a due alarm. *)
            (match expire_turn () with Ok () -> Lwt.return `Continue | Error _ -> Lwt.return `Closed)
        | `Wait _ -> let+ () = receive frame in `Continue
      in
      let rec receive_loop () =
        let* incoming =
          Lwt.catch
            (fun () -> Dream.receive socket)
            (fun _exn -> Lwt.return_none)
        in
        (* Receipt means Dream returned the frame, not when bytes reached
           the network. Buffered pings cannot revive an expired lease. *)
        if !closed || expired () then Lwt.return `Closed else
        match incoming with
        | None -> Lwt.return `Closed
        | Some body ->
            let* result = match PokerProtocol.parse_frame body with
            | Ok `Ping ->
                (* Even a due fold belongs to the game watchdog. Wake it
                   without making this pong wait for a pending save. *)
                let first = !heartbeat_deadline = None in
                heartbeat_deadline := Some (clock.now () + heartbeat_timeout_ms);
                if first then Lwt_condition.signal first_ping ();
                Lwt_condition.signal changed ();
                let+ () = send_text (Yojson.Safe.to_string (`Assoc ["type", `String "pong"])) in
                `Continue
            | Ok (`Intent intent) -> receive_game (Ok intent)
            | Error message -> receive_game (Error message)
            in
            match result with
            | `Continue -> receive_loop ()
            | (`Idle | `Closed) as reason -> Lwt.return reason
      in
      (* An asynchronous table broadcast
         can start our turn while receive_loop is blocked in Dream.receive. *)
      let rec watch () =
        let* ok = ready () in
        if !closed || not ok || expired () then Lwt.return `Closed else
        match PokerClock.due clock with
        | `Disconnect -> Lwt.return `Idle
        | `Fold ->
            (match expire_turn () with Ok () -> watch () | Error _ -> Lwt.return `Closed)
        | `Wait ms ->
            let* () = Lwt.pick [ Lwt_unix.sleep (float ms /. 1000.); Lwt_condition.wait changed ] in
            watch ()
      in
      let* () = send_text (status ()) in
      let* () = send_text (solo_state ()) in
      let* reason =
        Lwt.finalize
          (fun () -> Lwt.catch (fun () -> Lwt.pick [ watch_transport (); receive_loop (); watch () ])
              (function Lwt.Canceled -> Lwt.fail Lwt.Canceled
                      | _ -> Lwt.return `Closed))
          (fun () ->
            closed := true;
            invalidate_work ();
            PokerSolo.release solo;
            Option.iter PokerSavedRoom.disconnect !membership;
            Lwt.return_unit)
      in
      match reason with
      | `Idle -> Dream.close_websocket ~code:4001 socket
      | `Closed -> Lwt.return_unit)
