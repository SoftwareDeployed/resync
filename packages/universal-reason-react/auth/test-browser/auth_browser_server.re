/* The server of AuthBrowserTest. A page, sign-in by name, a private inbox
   per user and a channel for everyone. POST /push/:name puts a message into
   an inbox. */
open Lwt.Syntax;

module Adapter_stub = {
  type t = unit;
  let start = () => Lwt.return_unit;
  let stop = () => Lwt.return_unit;
  let subscribe = (_, ~channel as _, ~handler as _) => Lwt.return_unit;
  let unsubscribe = (_, ~channel as _) => Lwt.return_unit;
};

let endpoint =
  Middleware.create(
    ~adapter=Adapter.pack((module Adapter_stub), ()),
    ~resolve_subscription=(request, channel) =>
      Lwt.return(
        switch (channel, AuthSession.user(request)) {
        | ("news", _) => Some(channel)
        | (_, Some(user)) when channel == "inbox-" ++ user.Auth.id => Some(channel)
        | _ => None
        },
      ),
    ~load_snapshot=(_, channel) => Lwt.return("\"" ++ channel ++ "\""),
    (),
  );

let push = request => {
  let channel = Dream.param(request, "channel");
  let* body = Dream.body(request);
  let* () = Middleware.broadcast(endpoint, channel, Yojson.Basic.to_string(`String(body)));
  Dream.empty(`No_Content);
};

let page = {|<!doctype html><html><body>
<p id="who"></p><p id="inbox"></p><p id="socket"></p>
<button id="ada">ada</button><button id="bob">bob</button>
<button id="out">out</button><button id="refresh">refresh</button>
<script src="/app.js"></script></body></html>|};

let sign_in = request =>
  Lwt.map(
    fun
    | ("ada" | "bob") as id => Ok({Auth.id: id, role: "member"})
    | _ => Error("unknown user"),
    Dream.body(request),
  );

let slowly = (inner, request) => Lwt.bind(Lwt_unix.sleep(0.6), () => inner(request));

let () = {
  let session = AuthSession.middleware();
  Server_builder.make(~doc_root=".", ())
  |> Server_builder.with_routes([
       Dream.get("/", _ => Dream.html(page)),
       Dream.get("/app.js",
         Dream.from_filesystem(Sys.getenv("AUTH_TEST_ASSETS"), "AuthBrowserApp.bundle.js")),
       Dream.post("/push/:channel", push),
       Dream.scope("/", [session], AuthSession.routes(~sign_in, ()) @ [
         Middleware.route("/_events", endpoint),
         Dream.scope("/late", [slowly], [Middleware.route("/_events", endpoint)]),
         /* Leaves before the sign-in and is answered after it. */
         Dream.get("/slow", request => {
           let before = AuthSession.user(request) != None;
           let* () = Lwt_unix.sleep(0.6);
           Dream.respond(before ? "signed in" : "anonymous");
         }),
       ]),
     ])
  |> Server_builder.run;
};
