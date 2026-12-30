open UniversalRouter;

let rejects = f =>
  switch (f()) {
  | exception Invalid_argument(_) => ()
  | _ => failwith("Expected invalid route or parameter")
  };

let () = {
  open Yojson.Safe.Util;
  let routes = Yojson.Safe.from_file("../edge/routes.json");
  let transport = Yojson.Safe.from_file("../edge/transport.json");
  let events = member("events", transport);
  assert(events == `String("/_events"));
  assert(member("revision", transport) == member("revision", routes));
  let poker = routes |> member("apps") |> member("poker") |> to_list;
  assert(List.exists(route =>
    member("path", route) == events &&
    member("method", route) == `String("GET") &&
    member("kind", route) == `String("websocket") &&
    member("capability", route) == `String("socket"), poker));
};

module Example = {
  let make = (~params as _, ~searchParams as _, ()) => React.null;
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
    ["", "   ", " abc ", ".", "..", "...", "....", "a/b", "a?b", "a#b", "%2f"]);
  assert(validSegment(".well-known"));
  assert(validSegment("app.js"));
  rejects(() => get("/shared/.../edit"));
  rejects(() => get("/shared/   /edit"));
  rejects(() => get("/shared/:   /edit"));
  rejects(() => create(~endpoints=[show, get("/shared/:other")], []));
  rejects(() => UniversalRouterDream.endpointRoutes(~router, []));
  rejects(() => UniversalRouterDream.endpointRoutes(~router, [
    (show, respond("a")), (show, respond("b")),
  ]));
};

let () = {
  let change = patch("/items/:id");
  let events = websocket("/events");
  let files = staticFiles("/assets/**");
  let hidden = post("/frame");
  let reset = delete("/reset");
  let router: t(unit) = create([
    group(~path="shop", ~middleware=["outer"], [
      index(~page=(module Example), ()),
      group(~path=":store", ~middleware=["inner"], [
        resource(change),
        resource(events),
        resource(files),
      ], ()),
      group(~visibility=Internal, [resource(hidden)], ()),
      resource(~visibility=TestOnly, reset),
    ], ()),
  ]);
  assert(endpointPath(change, ~router, ~params=[("store", "demo"), ("id", "42")], ()) ==
    "/shop/demo/items/42");
  let mixed: t(unit) = create([
    resource(get("/special")),
    route(~path=":page", ~page=(module Example), [], ()),
  ]);
  assert(matchPath(~router=mixed, ~pathname="/special", ()) == None);
  assert(matchPath(~router=mixed, ~pathname="/other", ()) != None);
  assert(matchPath(~router, ~pathname="/shop", ()) != None);
  assert(matchPath(~router, ~pathname="/shop/demo/events", ()) == None);
  let log = ref("");
  let guard = name => next => req => {
    log := log^ ++ name;
    next(req);
  };
  let middleware = [("outer", guard("A")), ("inner", guard("B"))];
  let app = UniversalRouterDream.app(
    ~router,
    ~getServerState=_ => Lwt.return(UniversalRouterDream.Redirect({location: "/ok", permanent: false})),
    ~render=(~context as _, ~serverState as _, ()) => React.null,
    (),
  );
  let bindings = [
    (change, request => Dream.respond(Dream.param(request, "store") ++ Dream.param(request, "id"))),
    (events, _ => Dream.respond("upgraded")),
    (files, _ => Dream.respond("asset")),
  ];
  rejects(() => UniversalRouterDream.routes(~app, bindings));
  let routes = UniversalRouterDream.routes(~app, ~middleware, bindings);
  let run = (~headers=[], routes, verb, target) => {
    log := "";
    Dream.router(routes, Dream.request(~method_=verb, ~target, ~headers, "")) |> Lwt_main.run;
  };
  let status = response => Dream.status_to_int(Dream.status(response));
  let body = response => Dream.body(response) |> Lwt_main.run;
  assert(status(run(routes, `GET, "/shop")) == 303);
  assert(log^ == "A");
  assert(body(run(routes, `PATCH, "/shop/demo/items/42")) == "demo42");
  assert(log^ == "AB");
  assert(status(run(routes, `GET, "/shop/demo/events")) == 426);
  assert(body(run(~headers=[("Upgrade", "WebSocket")], routes, `GET, "/shop/demo/events")) == "upgraded");
  assert(body(run(routes, `GET, "/shop/demo/assets/img/card.svg")) == "asset");
  assert(status(run(routes, `POST, "/shop/frame")) == 404);
  assert(status(run(routes, `DELETE, "/shop/reset")) == 404);
  let privateRoutes = UniversalRouterDream.endpointRoutes(~router, ~visibility=Internal,
    ~middleware, [(hidden, _ => Dream.respond("frame"))]);
  assert(body(run(privateRoutes, `POST, "/shop/frame")) == "frame");
  assert(log^ == "A");
  /* Storefront roots are known only when loading the premise. */
  let storefront: t(unit) = create([
    resource(files),
    index(~page=(module Example), ()),
    route(~path="item/:id", ~page=(module Example), [], ()),
  ]);
  let shop = UniversalRouterDream.app(
    ~router=storefront,
    ~getServerState=context => Lwt.return(
      context.basePath == "/shop"
        ? UniversalRouterDream.Redirect({location: "/ok", permanent: false})
        : UniversalRouterDream.NotFound
    ),
    ~render=(~context as _, ~serverState as _, ()) => React.null,
    (),
  );
  let page = UniversalRouterDream.handler(~app=shop);
  let mounted = UniversalRouterDream.mount(~router=storefront, ~page,
    [(files, _ => Dream.respond("asset"))]);
  let shops = mounted @ [Dream.get("/**", page)];
  assert(status(run(mounted, `GET, "/shop")) == 404);
  assert(status(run(shops, `GET, "/shop")) == 303);
  assert(status(run(shops, `GET, "/shop/item/42")) == 303);
  assert(status(run(shops, `GET, "/unknown/item/42")) == 404);
  assert(body(run(shops, `GET, "/assets/app.js")) == "asset");
  let methods = [put("/x"), delete("/x"), head("/x")];
  let byMethod: t(unit) = create(List.map(e => resource(e), methods));
  let dispatch = UniversalRouterDream.endpointRoutes(~router=byMethod,
    List.map(e => (e, _ => Dream.empty(`No_Content)), methods));
  List.iter(verb => assert(status(run(dispatch, verb, "/x")) == 204), [`PUT, `DELETE, `HEAD]);
  rejects(() => create([resource(get("/:x")), resource(get("/fixed"))]));
  rejects(() => create([resource(get("/:x/edit")), resource(get("/new/:id"))]));
  rejects(() => create([resource(get("/x")), resource(websocket("/x"))]));
  rejects(() => create([index(~page=(module Example), ()), resource(get("/"))]));
  rejects(() => create([group(~path=":id", [resource(get("/:id"))], ())]));
  rejects(() => staticFiles("/assets/**/x"));
  ignore(create([resource(get("/fixed")), resource(get("/:id"))]));
};

module Frame = {
  let make = (~children, ~params as _, ~searchParams as _, ()) => children;
};

/* The page handler renders the page Dream selected. A group without a page
   that matches the same path is not a destination. */
let () = {
  let router: t(unit) = create([
    group(~id="admin", ~path="admin", ~middleware=["auth"], ~layout=(module Frame), [
      route(~id="settings", ~path="settings", ~page=(module Example), [], ()),
    ], ()),
    route(~id="slug", ~path=":slug", ~page=(module Example), [], ()),
  ]);
  let ids = (routes: list(routeConfig(unit))) => List.map((r: routeConfig(unit)) => r.id, routes);
  let chain = pathname =>
    switch (matchPath(~router, ~pathname, ())) {
    | Some(result) => ids(result.routes)
    | None => []
    };
  assert(chain("/admin") == [Some("slug")]);
  assert(chain("/admin/settings") == [Some("admin"), Some("settings")]);
  let log = ref("");
  let seen = ref([]);
  let app = UniversalRouterDream.app(
    ~router,
    ~getServerState=context => {
      seen := ids(context.matchResult.routes);
      Lwt.return(UniversalRouterDream.Redirect({location: "/ok", permanent: false}));
    },
    ~render=(~context as _, ~serverState as _, ()) => React.null,
    (),
  );
  let auth = (next, request) => {
    log := log^ ++ "auth";
    next(request);
  };
  let routes = UniversalRouterDream.routes(~app, ~middleware=[("auth", auth)], []);
  let visit = target => {
    log := "";
    seen := [];
    Dream.router(routes, Dream.request(~method_=`GET, ~target, ""))
    |> Lwt_main.run |> Dream.status |> Dream.status_to_int;
  };
  assert(visit("/admin") == 303 && log^ == "" && seen^ == [Some("slug")]);
  assert(visit("/admin/settings") == 303 && log^ == "auth"
    && seen^ == [Some("admin"), Some("settings")]);
};

/* Compiled routes can sit inside a Dream scope. Dream leaves the request
   target as it was, so a page is resolved where the routes are mounted. */
let () = {
  let router: t(unit) = create([
    index(~id="home", ~page=(module Example), ()),
    route(~id="shop", ~path="shop", ~page=(module Example), [], ()),
    route(~id="item", ~path="item/:id", ~page=(module Example), [], ()),
    route(~id="moved", ~path="moved", ~middleware=["forward"], ~page=(module Example), [], ()),
  ]);
  let seen = ref(("", "", None));
  let app = UniversalRouterDream.app(
    ~router,
    ~getServerState=context => {
      let leaf = List.nth(context.matchResult.routes, List.length(context.matchResult.routes) - 1);
      seen := (context.basePath, context.pathname, leaf.id);
      Lwt.return(UniversalRouterDream.Redirect({location: "/ok", permanent: false}));
    },
    ~render=(~context as _, ~serverState as _, ()) => React.null,
    (),
  );
  /* A middleware that hands on another request than the one it was given,
     for a page that exists at the root. */
  let forward = (next, _request) => next(Dream.request(~method_=`GET, ~target="/shop", ""));
  let routes = UniversalRouterDream.routes(~app, ~middleware=[("forward", forward)], []);
  let visit = (routes, target) => {
    seen := ("", "", None);
    Dream.router(routes, Dream.request(~method_=`GET, ~target, ""))
    |> Lwt_main.run |> Dream.status |> Dream.status_to_int;
  };
  assert(visit(routes, "/shop") == 303 && seen^ == ("/", "/shop", Some("shop")));
  assert(visit(routes, "/") == 303 && seen^ == ("/", "/", Some("home")));
  let scoped = [Dream.scope("/app", [], routes)];
  assert(visit(scoped, "/app/shop") == 303 && seen^ == ("/app", "/shop", Some("shop")));
  assert(visit(scoped, "/app/item/42?tab=1") == 303 && seen^ == ("/app", "/item/42", Some("item")));
  assert(visit(scoped, "/shop") == 404);
  let nested = [Dream.scope("/a", [], [Dream.scope("/b", [], routes)])];
  assert(visit(nested, "/a/b/item/7") == 303 && seen^ == ("/a/b", "/item/7", Some("item")));
  /* Every spelling Dream routes to an index inside the scope resolves the
     home page there. */
  let sentinel = [Dream.scope("/app", [], [Dream.get("/", _ => Dream.empty(`OK))])];
  let spellings = List.filter(target => visit(sentinel, target) == 200, ["/app", "/app/"]);
  assert(spellings != []);
  List.iter(target =>
    assert(visit(scoped, target) == 303 && seen^ == ("/app", "/", Some("home"))), spellings);
  /* The page handler is not given the request Dream routed, so nothing says
     where it is mounted. It serves no page, at the root or elsewhere. */
  assert(visit(scoped, "/app/moved") == 404 && seen^ == ("", "", None));
  assert(visit(routes, "/moved") == 404 && seen^ == ("", "", None));
};
