/* The server of AuthBrowserTest. A page, sign-in by name, a private inbox
   per user and a channel for everyone. POST /push/:name puts a message into
   an inbox. /page is AuthPage, rendered here for whoever asks. With a
   RESYNC_BASE_PATH this is also the proxy in front, which takes that path
   off. */
open Lwt.Syntax;

module Adapter_stub = {
  type t = unit;
  let start = () => Lwt.return_unit;
  let stop = () => Lwt.return_unit;
  let subscribe = (_, ~channel as _, ~handler as _) => Lwt.return_unit;
  let unsubscribe = (_, ~channel as _) => Lwt.return_unit;
};

let page_state = (~personal, request): AuthPage.state => {
  let auth = AuthSession.state(request);
  switch (Auth.id_of(auth)) {
  | None => {auth, notes: "none", personal, updated_at: 0.}
  | Some(id) => {
      auth,
      notes: "notes of " ++ id,
      personal,
      updated_at: Unix.gettimeofday() *. 1000.,
    }
  };
};

let rendered =
  UniversalRouterDream.app(
    ~router=AuthPage.router,
    ~getServerState=
      ({request, _}) => {
        let personal = Dream.query(request, "personal") != None;
        Lwt.return(
          UniversalRouterDream.State(AuthPage.Store.createStore(page_state(~personal, request))),
        );
      },
    ~render=
      (~context, ~serverState as store, ()) => {
        let {UniversalRouterDream.basePath, pathname, search, _} = context;
        AuthPage.render(~store, ~basePath, ~pathname, ~search);
      },
    (),
  );

let endpoint =
  Middleware.create(
    ~adapter=Adapter.pack((module Adapter_stub), ()),
    ~resolve_subscription=(request, channel) =>
      Lwt.return(
        switch (channel, AuthSession.user(request)) {
        | ("news", _) => Some(channel)
        | ("notes" | "personal", _) =>
          Option.map(_ => channel, Auth.id_of(AuthSession.state(request)))
        | (_, Some(user)) when channel == "inbox-" ++ user.Auth.id => Some(channel)
        | _ => None
        },
      ),
    ~load_snapshot=
      (request, channel) =>
        Lwt.return(
          switch (channel) {
          | "notes"
          | "personal" =>
            page_state(~personal=channel == "personal", request)
            |> AuthPage.state_to_json
            |> Melange_json.to_string
          | _ => "\"" ++ channel ++ "\""
          },
        ),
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
<button id="later">later</button>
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
  let session = AuthSession.middleware(~guests=(_, _, _) => Lwt.return_unit, ());
  let bundle = Dream.from_filesystem(Sys.getenv("AUTH_TEST_ASSETS"));
  let routes =
    UniversalRouterDream.routes(
      ~app=rendered,
      ~middleware=[("session", session)],
      [
        Server_builder.health_binding,
        Server_builder.realtime_binding(endpoint),
        ...AuthSession.bindings(~sign_in, ()),
      ],
    )
    @ [
      Dream.get("/", _ => Dream.html(page)),
      Dream.get("/app.js", bundle("AuthBrowserApp.bundle.js")),
      Dream.get("/page.js", bundle("AuthPageApp.bundle.js")),
      Dream.post("/push/:channel", push),
      Dream.scope("/", [session], [
        Dream.scope("/late", [slowly], [Middleware.route("/_events", endpoint)]),
        /* Leaves before the sign-in and is answered after it. */
        Dream.get("/slow", request => {
          let before = AuthSession.user(request) != None;
          let* () = Lwt_unix.sleep(0.6);
          Dream.respond(before ? "signed in" : "anonymous");
        }),
      ]),
    ];
  let routes =
    switch (UniversalRouter.mountPath()) {
    | "/" => routes
    | mount => [
        Dream.any(mount ++ "/**", request => {
          let target = Dream.target(request) and start = String.length(mount);
          Dream_pure.Message.set_target(
            request,
            String.sub(target, start, String.length(target) - start),
          );
          Dream.router(routes, request);
        }),
      ]
    };
  Server_builder.make(~doc_root=".", ()) |> Server_builder.with_routes(routes) |> Server_builder.run;
};
