open UniversalRouter;

let rejects = f =>
  switch (f()) {
  | exception Invalid_argument(_) => ()
  | _ => failwith("Expected invalid route or parameter")
  };

let () = {
  let show = get("/shared/:token");
  let update = post("/shared/:token");
  let router: t(unit) = create(~endpoints=[show, update], []);
  let target = endpointPath(show, ~params=[("token", "abc_123")], ());
  assert(target == "/shared/abc_123");
  assert(matchPath(~router, ~pathname=target, ()) == None);
  let respond = prefix => request => Dream.respond(prefix ++ Dream.param(request, "token"));
  let routes = UniversalRouterDream.endpointRoutes(~router, [
    (update, respond("post:")),
    (show, respond("get:")),
  ]);
  let dispatch = verb => {
    let request = Dream.request(~method_=verb, ~target, "");
    Dream.router(routes, request) |> Lwt_main.run |> Dream.body |> Lwt_main.run;
  };
  assert(dispatch(`GET) == "get:abc_123");
  assert(dispatch(`POST) == "post:abc_123");
  rejects(() => endpointPath(show, ()));
  List.iter(token => rejects(() => endpointPath(show, ~params=[("token", token)], ())),
    ["", "..", "a/b", "a?b", "a#b", "%2f"]);
  rejects(() => create(~endpoints=[show, get("/shared/:other")], []));
  rejects(() => UniversalRouterDream.endpointRoutes(~router, []));
  rejects(() => UniversalRouterDream.endpointRoutes(~router, [
    (show, respond("a")), (show, respond("b")),
  ]));
};
