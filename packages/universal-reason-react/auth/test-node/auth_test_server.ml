(* The server the Node tests of AuthClient talk to. SERVER_PORT picks the port. *)
let sign_in request =
  Lwt.map
    (function
      | "ada" -> Ok { Auth.id = "ada"; role = "admin" }
      | _ -> Error "unknown user")
    (Dream.body request)

let () =
  Server_builder.make ~doc_root:"." ()
  |> AuthSession.with_sessions
  |> Server_builder.with_routes (AuthSession.routes ~sign_in ())
  |> Server_builder.run
