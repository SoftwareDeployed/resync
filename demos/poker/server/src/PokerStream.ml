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

let handler ~configured_model ~configured_key ~upstream_decision request =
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
      let clock = PokerClock.create (fun () ->
          Int64.to_int (Int64.div (Mtime_clock.elapsed_ns ()) 1_000_000L)) in
      let changed = Lwt_condition.create () in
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
        PokerProtocol.status_message ~available:(configured_key () <> None)
          ~model:(configured_model ()) ~show_jev_decisions !opponent_mode
      in
      let send_status () = enqueue (status ()) in
      let invalidate_work () =
        incr epoch;
        decision_in_flight := false;
        next_hand_in_flight := false
      in
      let rec drive () =
        if not !closed && not clock.sitting_out && not !decision_in_flight then
          let current = !game in
          if current.handOver then schedule_next_hand ()
          else if PokerEngine.isRunout current then begin
            let token = !epoch in
            decision_in_flight := true;
            after_hand (fun () ->
                if not !closed && !epoch = token && !game == current then
                  commit (PokerEngine.advanceStreet ~paced:true current))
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
      and commit next =
        invalidate_work ();
        game := next;
        enqueue (solo_state ());
        drive ()
      and schedule_local ?(fallback_reason = "") ~delay () =
        let before = !game in
        match before.currentPlayer with
        | Some index when index <> PokerEngine.humanIndex && not before.handOver ->
            let token = !epoch in
            let hand_number = before.handNumber in
            let snapshot = PokerProtocol.native_snapshot before in
            decision_in_flight := true;
            if fallback_reason <> "" then
              send_error
                ("Jev fallback | " ^ before.players.(index).name
               ^ " used local rules (" ^ fallback_reason ^ ")");
            Lwt.async (fun () ->
                let* () = if delay > 0.0 then Lwt_unix.sleep delay else Lwt.return_unit in
                if
                  (not !closed) && !epoch = token
                  && (!game).handNumber = hand_number
                  && (not (!game).handOver)
                  && (!game).currentPlayer = Some index
                  && PokerProtocol.native_snapshot !game = snapshot
                then
                  let current = !game in
                  let action = PokerComputer.chooseAction current index in
                  match PokerEngine.applyAction ~paced:true current index action with
                  | Ok next -> commit next; Lwt.return_unit
                  | Error message -> decision_in_flight := false; send_error message; Lwt.return_unit
                else Lwt.return_unit)
        | _ -> decision_in_flight := false
      and schedule_jev target =
        let before = !game in
        match before.currentPlayer with
        | Some index when index <> PokerEngine.humanIndex && not before.handOver ->
            let token = !epoch in
            let hand_number = before.handNumber in
            let street = before.street in
            let snapshot = PokerProtocol.native_snapshot before in
            let request = PokerProtocol.decision_request before index in
            let model = configured_model () in
            decision_in_flight := true;
            Lwt.async (fun () ->
                let* () =
                  send_text
                    (PokerProtocol.thinking_message
                       ~seat:index ~hand_number ~street ~model)
                in
                if !closed || !epoch <> token then Lwt.return_unit
                else
                  let thinking_started = clock.now () in
                  let remaining () =
                    PokerPace.remaining_seconds ~target ~elapsed:(clock.now () - thinking_started)
                  in
                  match configured_key () with
                  | None ->
                      schedule_local
                        ~fallback_reason:"Jev is not configured"
                        ~delay:(remaining ()) ();
                      Lwt.return_unit
                  | Some key ->
                      let upstream_body = JevDecision.upstream_body ~model request in
                      let* response = upstream_decision ~key upstream_body in
                      let remaining = remaining () in
                      let* () = if remaining > 0.0 then Lwt_unix.sleep remaining else Lwt.return_unit in
                      if
                        (not !closed) && !epoch = token
                        && (!game).handNumber = hand_number
                        && (not (!game).handOver)
                        && (!game).currentPlayer = Some index
                        && PokerProtocol.native_snapshot !game = snapshot
                      then
                        match response with
                        | Error `Timeout ->
                            schedule_local ~fallback_reason:"Jev timed out" ~delay:0.0 ();
                            Lwt.return_unit
                        | Error `Upstream ->
                            schedule_local ~fallback_reason:"Jev is unavailable" ~delay:0.0 ();
                            Lwt.return_unit
                        | Ok response_body ->
                            (match JevDecision.parse_response ~request response_body with
                             | Error message ->
                                 schedule_local ~fallback_reason:message ~delay:0.0 ();
                                 Lwt.return_unit
                             | Ok decision ->
                                 (match PokerProtocol.action_of_decision decision with
                                  | Error message ->
                                      schedule_local ~fallback_reason:message ~delay:0.0 ();
                                      Lwt.return_unit
                                  | Ok action ->
                                      (match PokerEngine.applyAction ~paced:true before index action with
                                       | Error message ->
                                           schedule_local ~fallback_reason:message ~delay:0.0 ();
                                           Lwt.return_unit
                                       | Ok next ->
                                           invalidate_work ();
                                           game := next;
                                           if show_jev_decisions then begin
                                             let action_label = PokerProtocol.decision_label request action in
                                             enqueue
                                               (PokerProtocol.jev_decision_message
                                                  ~seat:index ~hand_number ~street ~action_label decision)
                                           end;
                                           enqueue (solo_state ());
                                           drive ();
                                           Lwt.return_unit)))
                      else Lwt.return_unit)
        | _ -> decision_in_flight := false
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
              let* () = Lwt_unix.sleep next_hand_delay in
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
      let membership = ref None in
      let leave () =
        Option.iter PokerRoom.leave !membership;
        membership := None
      in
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
        | Some _, PokerProtocol.Leave ->
            leave ();
            send_status ();
            enqueue (solo_state ());
            Ok ()
        | Some member, intent -> PokerRoom.handle member intent
        | None, PokerProtocol.Host ->
            enter (fun () -> PokerRoom.host ~clock ~after_hand
              ~code:(Dream.to_base64url (Dream.random 18)) ~send:enqueue)
        | None, PokerProtocol.Join code ->
            enter (fun () -> PokerRoom.join ~clock ~code ~send:enqueue)
        | None, PokerProtocol.Leave -> Error "You are not at a private table."
        | None, PokerProtocol.Resume when clock.sitting_out ->
            clock.sitting_out <- false;
            enqueue (solo_state ());
            drive ();
            Ok ()
        | None, PokerProtocol.Resume -> Error "You are already playing."
        | None, PokerProtocol.Time id ->
            if PokerClock.extend clock id then begin
              enqueue (PokerProtocol.clock_message ~owner:true clock);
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
              send_status ();
              drive ()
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
      (* Only accepted table actions renew the ten-minute lease. Automatic
         deals, bot moves, socket pings and rejected requests do not. *)
      let receive body =
        match PokerProtocol.parse_intent body with
        | Error message -> send_error message
        | Ok intent ->
            match handle_intent intent with
            | Error message -> send_error message
            | Ok () ->
                match intent with
                | Set_mode _ -> ()
                | _ -> PokerClock.activity clock
      in
      let rec receive_loop () =
        let* incoming =
          Lwt.catch
            (fun () -> Dream.receive socket)
            (fun _exn -> Lwt.return_none)
        in
        match incoming, PokerClock.due clock with
        | None, _ -> Lwt.return `Closed
        | _, `Disconnect -> Lwt.return `Idle
        | Some _, `Fold ->
            (* Don't allow a late packet to win a race with a due alarm. *)
            (match expire_turn () with Ok () -> receive_loop () | Error _ -> Lwt.return `Closed)
        | Some body, `Wait _ ->
            receive body;
            receive_loop ()
      in
      (* One cancellable wait per connection. An asynchronous table broadcast
         can start our turn while receive_loop is blocked in Dream.receive. *)
      let rec watch () =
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
          (fun () -> Lwt.pick [ receive_loop (); watch () ])
          (fun () ->
            closed := true;
            invalidate_work ();
            leave ();
            Lwt.return_unit)
      in
      match reason with
      | `Idle -> Dream.close_websocket ~code:4001 socket
      | `Closed -> Lwt.return_unit)
