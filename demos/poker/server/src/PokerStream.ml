open Lwt.Syntax
open PokerOwner

let frames = function
  | View (v, `Both) -> List.map P.message [v.status; v.state]
  | View (v, `Status) -> [P.message v.status]
  | View (v, `State) -> [P.message v.state]
  | View (_, `Refresh) | End _ -> []
  | Clock json | Thinking json | Decision json | Archive json | Replay json -> [P.message json]
  | Notice message -> [P.error_message message]
  | Credential token ->
      [P.message (P.envelope "session" ["token", match token with None -> `Null | Some s -> `String s])]

let with_origin handler request =
  let origin = Dream.header request "origin" in
  let host = Dream.header request "host" in
  if not (PokerProtocol.origin_allowed ~origin ~host) then
    Dream.respond ~status:`Forbidden "WebSocket origin is not allowed"
  else handler request

let handler ?store ?(heartbeat_timeout_ms = 15_000) ~configured_model ~configured_key ~upstream_decision request =
  with_origin (fun _ ->
    Dream.websocket (fun socket ->
      let closed = ref false in
      let now = PokerJournal.now in
      (* Only heartbeat-capable clients opt into this transport lease. A lost
         close frame must not hold a saved seat until the ten-minute idle alarm.
         Keep it out of the player clock and the persisted checkpoint. *)
      let heartbeat_deadline = ref None in
      let first_ping = Lwt_condition.create () in
      let expired () = Option.fold ~none:false
          ~some:(fun deadline -> now () >= deadline) !heartbeat_deadline in
      (* Never wait for the journal here. A renewal only moves the deadline
         later, so the previous alarm can wake and recheck it. *)
      let rec watch_transport () =
        match !heartbeat_deadline with
        | None ->
            let* () = Lwt_condition.wait first_ping in
            watch_transport ()
        | Some deadline ->
            let remaining = deadline - now () in
            if remaining <= 0 then Lwt.return `Closed else
            let* () = Lwt_unix.sleep (float remaining /. 1000.) in
            watch_transport ()
      in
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
      let terminated, stop = Lwt.wait () in
      let sink = function
        | End reason ->
            if Lwt.is_sleeping terminated then
              Lwt.wakeup_later stop (if reason = Idle then `Idle else `Closed)
        | event -> List.iter (fun text -> Lwt.ignore_result (send_text text)) (frames event)
      in
      let viewer = open_viewer ?store ~bridge:true ~expired
          ~configured_model ~configured_key ~upstream_decision ~sink () in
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
                heartbeat_deadline := Some (now () + heartbeat_timeout_ms);
                if first then Lwt_condition.signal first_ping ();
                viewer.wake ();
                let+ () = send_text (Yojson.Safe.to_string (`Assoc ["type", `String "pong"])) in
                `Continue
            | Ok (`Intent intent) ->
                let+ outcome = viewer.apply intent in
                (* An idle input ends the viewer synchronously. Preserve its
                   reason even if receive wins the race with the watchdog. *)
                (match Lwt.state terminated with
                 | Lwt.Return `Idle -> `Idle
                 | Lwt.Return `Closed -> `Closed
                 | _ -> if outcome = Unknown then `Closed else `Continue)
            | Error message -> let+ () = viewer.invalid message in `Continue
            in
            match result with
            | `Continue -> receive_loop ()
            | (`Idle | `Closed) as reason -> Lwt.return reason
      in
      let* _ = viewer.admit Solo in
      let* () = !send_tail in
      let* reason =
        Lwt.finalize
          (fun () -> Lwt.catch (fun () -> Lwt.pick [ watch_transport (); receive_loop (); terminated ])
              (function Lwt.Canceled -> Lwt.fail Lwt.Canceled
                      | _ -> Lwt.return `Closed))
          (fun () ->
            closed := true;
            viewer.release ();
            Lwt.return_unit)
      in
      match reason with
      | `Idle -> Dream.close_websocket ~code:4001 socket
      | `Closed -> Lwt.return_unit)) request
