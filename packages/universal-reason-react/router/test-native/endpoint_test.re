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

/* A page that declares middleware is served only through the compiled route
   Dream selected for it, once that middleware has passed the request on. */
let () = {
  let router: t(unit) = create([
    route(~id="private", ~path="private", ~middleware=["auth"], ~page=(module Example), [], ()),
    route(~id="open", ~path="open", ~page=(module Example), [], ()),
    route(~id="report", ~path=":tenant/reports/:id", ~middleware=["tenant"],
      ~page=(module Example), [], ()),
    route(~id="reports", ~path="reports/:tenant", ~middleware=["tenant"],
      ~page=(module Example), [], ()),
    route(~id="denied", ~path="denied", ~middleware=["deny"], ~page=(module Example), [], ()),
    route(~id="gated", ~path="gated", ~middleware=["once"], ~page=(module Example), [], ()),
  ]);
  let log = ref("");
  let loaded = ref([]);
  let app = UniversalRouterDream.app(
    ~router,
    ~getServerState=context => {
      let leaf = List.nth(context.matchResult.routes, List.length(context.matchResult.routes) - 1);
      loaded := [(context.basePath, leaf.id, Params.find("tenant", context.params)), ...loaded^];
      Lwt.return(UniversalRouterDream.Redirect({location: "/ok", permanent: false}));
    },
    ~render=(~context as _, ~serverState as _, ()) => React.null,
    (),
  );
  let page = UniversalRouterDream.handler(~app);
  let auth = (next, request) => {
    log := log^ ++ "auth;";
    next(request);
  };
  /* Authorizes the tenant of the route Dream selected. */
  let tenant = (next, request) => {
    log := log^ ++ "tenant:" ++ Dream.param(request, "tenant") ++ ";";
    next(request);
  };
  /* Answers through the handler itself, without going on. */
  let deny = (_next, request) => page(request);
  /* Goes on the first time, and answers through the handler after that. */
  let passes = ref(1);
  let once = (next, request) =>
    if (passes^ > 0) {
      decr(passes);
      next(request);
    } else {
      page(request);
    };
  let status = response => response |> Lwt_main.run |> Dream.status |> Dream.status_to_int;
  let dispatch = (routes, request) => {
    log := "";
    loaded := [];
    status(Dream.router(routes, request));
  };
  let visit = (routes, target) => dispatch(routes, Dream.request(~method_=`GET, ~target, ""));
  /* The handler by itself runs no middleware, so it does not serve the page. */
  let alone = [Dream.get("/**", page)];
  assert(visit(alone, "/private") == 404 && loaded^ == []);
  assert(visit(alone, "/open") == 303);
  /* Compiled routes run it. A fallback beside them cannot reach the page
     under another base path. */
  let middleware = [("auth", auth), ("tenant", tenant), ("deny", deny), ("once", once)];
  let compiled = UniversalRouterDream.mount(~router, ~page, ~middleware, [])
    @ [Dream.get("/**", page)];
  assert(visit(compiled, "/private") == 303 && log^ == "auth;");
  assert(visit(compiled, "/x/private") == 404 && log^ == "" && loaded^ == []);
  assert(visit(compiled, "/x/open") == 303 && loaded^ == [("/x", Some("open"), None)]);
  /* The handler tries /alice as a base path first, and the rest of the path
     is another guarded page there. Only the page the middleware saw is served. */
  assert(visit(compiled, "/alice/reports/bob") == 303 && log^ == "tenant:alice;"
    && loaded^ == [("/", Some("report"), Some("alice"))]);
  /* A middleware that answers through the handler has not passed the request on. */
  assert(visit(compiled, "/denied") == 404 && loaded^ == []);
  /* What the middleware decided holds for one dispatch, and only while the
     page handler runs. */
  let gated = Dream.request(~method_=`GET, ~target="/gated", "");
  assert(dispatch(compiled, gated) == 303 && List.length(loaded^) == 1);
  assert(dispatch(compiled, gated) == 404 && loaded^ == []);
  let served = Dream.request(~method_=`GET, ~target="/private", "");
  assert(dispatch(compiled, served) == 303);
  loaded := [];
  assert(status(page(served)) == 404 && loaded^ == []);
  /* A selection belongs to the router whose route made it. */
  let lookalike: t(unit) = create([
    route(~id="private", ~path="private", ~page=(module Example), [], ()),
  ]);
  let borrowed = UniversalRouterDream.mount(~router=lookalike, ~page, []);
  assert(visit(borrowed, "/private") == 404 && loaded^ == []);
};

/* A selection belongs to the dispatch that made it, for as long as a page
   handler of that dispatch is running. */
let () = {
  let router: t(unit) = create([
    route(~id="account", ~path="account/:id", ~middleware=["swap"], ~page=(module Example), [], ()),
    route(~id="twice", ~path="twice", ~middleware=["both"], ~page=(module Example), [], ()),
    route(~id="late", ~path="late", ~middleware=["detach"], ~page=(module Example), [], ()),
    route(~id="again", ~path="again", ~middleware=["after"], ~page=(module Example), [], ()),
  ]);
  let loaded = ref([]);
  let app = UniversalRouterDream.app(
    ~router,
    ~getServerState=context => {
      loaded := [Params.find("id", context.params), ...loaded^];
      Lwt.return(UniversalRouterDream.Redirect({location: "/ok", permanent: false}));
    },
    ~render=(~context as _, ~serverState as _, ()) => React.null,
    (),
  );
  let handler = UniversalRouterDream.handler(~app);
  /* Refuses bob, and hands bob's refused request on when alice asks. */
  let kept = ref(None);
  let swap = (next, request) =>
    switch (Dream.param(request, "id")) {
    | "bob" =>
      kept := Some(request);
      Dream.empty(`Forbidden);
    | _ => next(Option.get(kept^))
    };
  /* Goes on twice at once. The first page handler waits until the second
     has finished. */
  let (held, release) = Lwt.wait();
  let calls = ref(0);
  /* Starts the next handler, does not wait for it, and answers itself. */
  let (late, resume) = Lwt.wait();
  let detached = ref(Lwt.return(Dream.response("")));
  let detach = (next, request) => {
    detached := next(request);
    Dream.empty(`Accepted);
  };
  /* Passes the request on, and calls the handler itself when that returns. */
  let after = (next, request) => Lwt.bind(next(request), _served => handler(request));
  let page = request =>
    switch (Dream.target(request)) {
    | "/twice" =>
      incr(calls);
      calls^ == 1 ? Lwt.bind(held, () => handler(request)) : handler(request);
    | "/late" => Lwt.bind(late, () => handler(request))
    | _ => handler(request)
    };
  let both = (next, request) => {
    let first = next(request);
    Lwt.bind(next(request), _second => {
      Lwt.wakeup(release, ());
      first;
    });
  };
  let routes = UniversalRouterDream.mount(~router, ~page,
    ~middleware=[("swap", swap), ("both", both), ("detach", detach), ("after", after)], []);
  let visit = target => {
    loaded := [];
    Dream.router(routes, Dream.request(~method_=`GET, ~target, ""))
    |> Lwt_main.run |> Dream.status |> Dream.status_to_int;
  };
  assert(visit("/account/bob") == 403);
  assert(visit("/account/alice") == 404 && loaded^ == []);
  assert(visit("/twice") == 303 && List.length(loaded^) == 2);
  /* The page was served once. The second call is no page handler of the route. */
  assert(visit("/again") == 404 && List.length(loaded^) == 1);
  /* The dispatch settles with the answer of the middleware. The page handler
     it left running is not served afterwards. */
  assert(visit("/late") == 202 && loaded^ == []);
  Lwt.wakeup(resume, ());
  let afterwards = detached^ |> Lwt_main.run |> Dream.status |> Dream.status_to_int;
  assert(afterwards == 404 && loaded^ == []);
};

/* An app that names its router once serves the same page as one that hands it
   to every function. It is mounted below a path here and the address has a
   query, because both have to reach the page. */
let () = {
  module Place = {
    [@react.component]
    let make = () => React.string("below " ++ useBasePath());
  };
  module Item = {
    let make = (~params, ~searchParams, ()) =>
      <p>
        {React.string(
           "item "
           ++ Option.value(Params.find("id", params), ~default="?")
           ++ ", size "
           ++ Option.value(SearchParams.get("size", searchParams), ~default="?"),
         )}
        <Place />
      </p>;
  };
  module App =
    Make({
      type state = string;

      let router =
        create(
          ~document=document(~title="Shop", ~afterMain=React.string("(document)"), ()),
          [
            route(
              ~id="item",
              ~path="items/:id",
              ~page=(module Item),
              ~resolveTitleWithState=
                (~pathname as _, ~params as _, ~searchParams as _, ~state) =>
                  "Shop of " ++ state,
              [],
              (),
            ),
          ],
        );
    });
  module Server = UniversalRouterDream.Make(App);

  let getServerState = (context: UniversalRouterDream.serverContext(string)) =>
    Lwt.return(
      context.basePath == "/shop"
        ? UniversalRouterDream.State("Ada") : UniversalRouterDream.NotFound,
    );
  let order = React.string("(order)");
  let wrapped = ref(0);
  let withRenderContext = (_, respond) => {
    incr(wrapped);
    respond();
  };
  let once =
    Server.app(
      ~getServerState,
      ~render=
        (~context, ~serverState, ()) =>
          Server.document(
            ~context,
            ~state=serverState,
            ~serializedState="{\"of\": \"Ada\"}",
            ~serializedQueries="{\"queries\": 1}",
            ~afterMain=order,
            (),
          ),
      ~withRenderContext,
      (),
    );
  let byHand =
    UniversalRouterDream.app(
      ~router=App.router,
      ~getServerState,
      ~render=
        (~context, ~serverState, ()) => {
          let UniversalRouterDream.{basePath, pathname, search, _} = context;
          let afterMain = mergeAfterMain(App.router.document.afterMain, order);
          renderDocument(
            ~router={...App.router, document: {...App.router.document, afterMain}},
            ~children=
              <UniversalRouter
                router=App.router
                state=serverState
                basePath
                serverPathname=pathname
                serverSearch=search
              />,
            ~basePath,
            ~pathname,
            ~search,
            ~serializedState="{\"of\": \"Ada\"}",
            ~serializedQueries="{\"queries\": 1}",
            ~state=serverState,
            (),
          );
        },
      ~withRenderContext,
      (),
    );
  let serve = app =>
    Dream.request(~method_=`GET, ~target="/shop/items/42?size=xl", "")
    |> UniversalRouterDream.handler(~app)
    |> Lwt_main.run
    |> Dream.body
    |> Lwt_main.run;
  let html = serve(once);
  assert(wrapped^ == 1);
  assert(html == serve(byHand));
  let at = text => {
    let index = Js.String.indexOf(~search=text, html);
    index < 0 ? failwith("Not on the page: " ++ text) : index;
  };
  ignore(at("<title>Shop of Ada</title>"));
  assert(at("item 42, size xl") < at("below /shop"));
  assert(at("below /shop") < at("(document)"));
  assert(at("(document)") < at("(order)"));
  assert(at("(order)") < at(hydrationScriptId));

  /* The component that the browser mounts. */
  let mounted =
    ReactDOM.renderToString(
      <App state="Ada" basePath="/shop" serverPathname="/items/42" serverSearch="?size=xl" />,
    );
  List.iter(
    text => assert(Js.String.includes(~search=text, mounted)),
    ["item 42, size xl", "below /shop"],
  );
};
