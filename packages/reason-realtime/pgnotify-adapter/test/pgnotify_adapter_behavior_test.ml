open Lwt.Syntax

let db_uri () =
  match Sys.getenv_opt "DB_URL" with
  | Some value -> value
  | None -> failwith "DB_URL is required for pgnotify adapter tests"

let make_sender_connection () =
  let host, port, user, password, dbname = Pgnotify_adapter.parse_uri (db_uri ()) in
  new Postgresql.connection ~host ~port ~user ~password ~dbname ()

let safe_finish conn =
  try conn#finish with _ -> ()

let wait_for_message received_ref =
  let rec loop remaining =
    match !received_ref with
    | Some message -> Lwt.return_some message
    | None when remaining <= 0 -> Lwt.return_none
    | None ->
        let* () = Lwt_unix.sleep 0.1 in
        loop (remaining - 1)
  in
  loop 20

let rec repeat_lwt count callback =
  if count <= 0 then Lwt.return_unit
  else
    let* () = callback count in
    repeat_lwt (count - 1) callback

let suite =
  ( "pgnotify adapter",
    [
      Alcotest.test_case "typed and legacy notifications retain source identity" `Quick (fun () ->
        let open Yojson.Safe.Util in
        let id = "019EBB8D-9185-74D6-A7B7-ED347907B650" in
        List.iter (fun fields ->
          let message = Yojson.Safe.to_string
            (`Assoc (("eventId", `String id) :: ("revision", `Int 42) :: fields)) in
          let read () =
            Pgnotify_adapter.notification_to_message message |> Option.get |> Yojson.Safe.from_string
          in
          List.iter (fun patch ->
            Alcotest.(check string) "eventId" id (member "eventId" patch |> to_string);
            Alcotest.(check int) "revision" 42 (member "revision" patch |> to_int))
            [read (); read ()])
          [[ "type", `String "patch" ];
           [ "table", `String "items"; "action", `String "INSERT"; "data", `Assoc [] ];
           [ "table", `String "items"; "action", `String "DELETE"; "id", `Int 1 ]]);
      Alcotest.test_case "subscribed handler receives patch notification" `Quick (fun () ->
          let adapter = Pgnotify_adapter.create ~db_uri:(db_uri ()) () in
          let channel = "resync_test_patch" in
          let received = ref None in
          let handler ?wrap:_ message =
            received := Some message;
            Lwt.return_unit
          in
          let result =
            Lwt_main.run
              (let* () = Pgnotify_adapter.start adapter in
               let* () = Pgnotify_adapter.subscribe adapter ~channel ~handler in
               let sender = make_sender_connection () in
               let _notify_result =
                 try
                   let result =
                     sender#exec
                       (Printf.sprintf
                          "NOTIFY \"%s\", '%s'"
                          channel
                          {|{"type":"patch","eventId":"550e8400-e29b-41d4-a716-446655440000","payload":{"hello":"world"}}|})
                   in
                   safe_finish sender;
                   result
                 with exn ->
                   safe_finish sender;
                   raise exn
               in
               let* result = wait_for_message received in
               let* () = Pgnotify_adapter.unsubscribe adapter ~channel in
               let* () = Pgnotify_adapter.stop adapter in
               Lwt.return result)
          in
          match result with
          | Some message ->
              let open Yojson.Safe.Util in
              Alcotest.(check string) "LISTEN retained the producer UUID"
                "550e8400-e29b-41d4-a716-446655440000"
                (Yojson.Safe.from_string message |> member "eventId" |> to_string)
          | None -> Alcotest.fail "Expected notification to be delivered");
      Alcotest.test_case "unsubscribe stops later delivery" `Quick (fun () ->
          let adapter = Pgnotify_adapter.create ~db_uri:(db_uri ()) () in
          let channel = "resync_test_unsub" in
          let received = ref None in
          let handler ?wrap:_ message =
            received := Some message;
            Lwt.return_unit
          in
          let result =
            Lwt_main.run
              (let* () = Pgnotify_adapter.start adapter in
               let* () = Pgnotify_adapter.subscribe adapter ~channel ~handler in
               let* () = Pgnotify_adapter.unsubscribe adapter ~channel in
               let sender = make_sender_connection () in
               let _notify_result =
                 try
                   let result =
                     sender#exec
                       (Printf.sprintf
                          "NOTIFY \"%s\", '%s'"
                          channel
                          "{\"type\":\"patch\",\"payload\":{\"ignored\":true}}")
                   in
                   safe_finish sender;
                   result
                 with exn ->
                   safe_finish sender;
                   raise exn
               in
               let* () = Lwt_unix.sleep 0.3 in
               let* () = Pgnotify_adapter.stop adapter in
               Lwt.return !received)
          in
          match result with
          | None -> ()
          | Some message -> Alcotest.fail ("Unexpected delivery after unsubscribe: " ^ message));
      Alcotest.test_case "repeated subscribe unsubscribe remains responsive" `Quick
        (fun () ->
          let adapter = Pgnotify_adapter.create ~db_uri:(db_uri ()) () in
          let final_channel = "resync_test_churn_final" in
          let received = ref None in
          let handler ?wrap:_ message =
            received := Some message;
            Lwt.return_unit
          in
          let result =
            Lwt_main.run
              (let* () = Pgnotify_adapter.start adapter in
               let* () =
                 repeat_lwt 20 (fun index ->
                     let channel = Printf.sprintf "resync_test_churn_%d" index in
                     let* () = Pgnotify_adapter.subscribe adapter ~channel ~handler in
                     Pgnotify_adapter.unsubscribe adapter ~channel)
               in
               let* () = Pgnotify_adapter.subscribe adapter ~channel:final_channel ~handler in
               let sender = make_sender_connection () in
               let _notify_result =
                 try
                   let result =
                     sender#exec
                       (Printf.sprintf
                          "NOTIFY \"%s\", '%s'"
                          final_channel
                          "{\"type\":\"patch\",\"payload\":{\"churn\":true}}")
                   in
                   safe_finish sender;
                   result
                 with exn ->
                   safe_finish sender;
                   raise exn
               in
               let* result = wait_for_message received in
               let* () = Pgnotify_adapter.unsubscribe adapter ~channel:final_channel in
               let* () = Pgnotify_adapter.stop adapter in
               Lwt.return result)
          in
          match result with
          | Some message when String.contains message 'c' -> ()
          | Some message -> Alcotest.fail ("Unexpected notification payload: " ^ message)
          | None -> Alcotest.fail "Expected notification after subscribe churn");
      Alcotest.test_case "listener reconnects and replays active subscriptions" `Quick
        (fun () ->
          let adapter = Pgnotify_adapter.create ~db_uri:(db_uri ()) () in
          let channel = "resync_test_reconnect" in
          let received = ref None in
          let handler ?wrap:_ message =
            received := Some message;
            Lwt.return_unit
          in
          (* Disconnect from the server side. Calling finish on a descriptor
             still watched by Lwt can abort libev before the adapter reconnects. *)
          let force_listener_disconnect () =
            let listener = Option.get !(adapter.Pgnotify_adapter.conn) in
            let sender = make_sender_connection () in
            Fun.protect ~finally:(fun () -> safe_finish sender) (fun () ->
              let sql = Printf.sprintf "SELECT pg_terminate_backend(%d)" listener#backend_pid in
              Alcotest.(check string) "terminated listener" "t" ((sender#exec sql)#getvalue 0 0));
            let rec reconnected remaining =
              match !(adapter.Pgnotify_adapter.conn) with
              | Some conn when conn != listener -> Lwt.return_unit
              | _ when remaining = 0 -> Alcotest.fail "LISTEN was not re-established"
              | _ ->
                  let* () = Lwt_unix.sleep 0.05 in
                  reconnected (remaining - 1)
            in
            reconnected 60
          in
          let result =
            Lwt_main.run
              (let* () = Pgnotify_adapter.start adapter in
               let* () = Pgnotify_adapter.subscribe adapter ~channel ~handler in
               let* () = force_listener_disconnect () in
               let sender = make_sender_connection () in
               let _notify_result =
                 try
                   let result =
                     sender#exec
                       (Printf.sprintf
                          "NOTIFY \"%s\", '%s'"
                          channel
                          {|{"type":"patch","eventId":"550e8400-e29b-41d4-a716-446655440001","payload":{"reconnected":true}}|})
                   in
                   safe_finish sender;
                   result
                 with exn ->
                   safe_finish sender;
                   raise exn
               in
               let* result = wait_for_message received in
               let* () = Pgnotify_adapter.unsubscribe adapter ~channel in
               let* () = Pgnotify_adapter.stop adapter in
               Lwt.return result)
          in
          match result with
          | Some message ->
              let open Yojson.Safe.Util in
              Alcotest.(check string) "source identity after reconnect"
                "550e8400-e29b-41d4-a716-446655440001"
                (Yojson.Safe.from_string message |> member "eventId" |> to_string)
          | None -> Alcotest.fail "Expected notification after listener reconnect");
    ] )
