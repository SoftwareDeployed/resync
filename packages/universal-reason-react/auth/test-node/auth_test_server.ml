(* The server the Node tests of AuthClient talk to. SERVER_PORT picks the port.
   "slow ada" answers late, for tests of calls that overlap. *)
let sign_in request =
  let ada = { Auth.id = "ada"; role = "admin" } in
  Lwt.bind (Dream.body request) (function
    | "ada" -> Lwt.return (Ok ada)
    | "slow ada" -> Lwt.map (fun () -> Ok ada) (Lwt_unix.sleep 0.3)
    | _ -> Lwt.return (Error "unknown user"))

let () =
  Server_builder.make ~doc_root:"." ()
  |> AuthSession.with_sessions
  |> Server_builder.with_routes (AuthSession.routes ~sign_in ())
  |> Server_builder.run
