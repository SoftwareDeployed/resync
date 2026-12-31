/* The server the Node tests of AuthClient talk to. SERVER_PORT picks the port.
   "slow ada" answers late, for tests of calls that overlap. */
let ada: Auth.user = {id: "ada", role: "admin"};

let sign_in = request =>
  Lwt.bind(
    Dream.body(request),
    fun
    | "ada" => Lwt.return(Ok(ada))
    | "slow ada" => Lwt.map(() => Ok(ada), Lwt_unix.sleep(0.3))
    | _ => Lwt.return(Error("unknown user")),
  );

let () =
  Server_builder.make(~doc_root=".", ())
  |> Server_builder.with_routes([
       Dream.scope(
         "/",
         [AuthSession.middleware(~guests=(_, _, _) => Lwt.return_unit, ())],
         AuthSession.routes(~sign_in, ()),
       ),
     ])
  |> Server_builder.run;
