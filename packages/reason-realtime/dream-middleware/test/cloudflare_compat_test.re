module Compat = Cloudflare_compat;

let flag = () => {
  Alcotest.check(Alcotest.bool, "unset", false, Compat.parse(None));
  Alcotest.check(Alcotest.bool, "off", false, Compat.parse(Some("false")));
  Alcotest.check(Alcotest.bool, "on", true, Compat.parse(Some("true")));
  Alcotest.check_raises(
    "fail fast on a typo",
    Invalid_argument("RESYNC_CLOUDFLARE must be true or false"),
    () => ignore(Compat.parse(Some("treu"))),
  );
};

let probes = () => {
  let host = "containerstarthealthcheck";
  let run = (enabled, hostname, verb, target) => {
    let route = Compat.wrap(
      ~enabled,
      ~ready=_ => Dream.respond("ok"),
      _ => Dream.respond(~status=`See_Other, ""),
    );
    route(Dream.request(~method_=verb, ~target, ~headers=[("Host", hostname)], ""))
    |> Lwt_main.run;
  };
  let normal = run(false, host, `GET, "/");
  Alcotest.check(Alcotest.bool, "off: original route", true, Dream.status(normal) == `See_Other);
  Alcotest.check(Alcotest.bool, "off: no proxy headers", true, Dream.header(normal, "Connection") == None);
  let probe = run(true, host, `GET, "/");
  Alcotest.check(Alcotest.string, "on: read-only probe", "ok", Lwt_main.run(Dream.body(probe)));
  List.iter(
    response => {
      Alcotest.check(Alcotest.bool, "real redirect", true, Dream.status(response) == `See_Other);
      Alcotest.check(Alcotest.string, "close only on proxy redirect", "close",
        Dream.header(response, "Connection") |> Option.value(~default=""));
    },
    [run(true, "example.com", `GET, "/"), run(true, host, `POST, "/"), run(true, host, `GET, "/other")],
  );
};

let frames = () => {
  let middleware = Middleware_behavior_test.make_runtime(
    Middleware_behavior_test.Fake_adapter.create(()),
  );
  let key = Some(String.make(48, 'a'));
  let status = (enabled, token) => {
    let routes = Compat.addFrameRoute(~enabled, ~token, middleware, []);
    let req = Dream.request(~method_=`POST, ~target="/api/resync/frame", "");
    Dream.router(routes, req) |> Lwt_main.run |> Dream.status |> Dream.status_to_int;
  };
  Alcotest.check(Alcotest.int, "off ignores stray token", 404, status(false, key));
  Alcotest.check(Alcotest.int, "on still defaults to direct", 404, status(true, None));
  Alcotest.check(Alcotest.int, "opt-in requires authentication", 403, status(true, key));
};

let mounted = () => {
  open UniversalRouter;
  let router: t(unit) = create([
    mount(Health.routes()),
    group(~middleware=["visitor"], [
      mount(~path="/room", Realtime.routes(~edge=true, ())),
      mount(~path="/ui", Assets.routes()),
    ], ()),
  ]);
  let runtime = Middleware_behavior_test.make_runtime(
    Middleware_behavior_test.Fake_adapter.create(()),
  );
  let visits = ref(0);
  let guard = next => request => {
    incr(visits);
    next(request);
  };
  let middleware = [("visitor", guard)];
  let bindings = [
    Server_builder.health_binding,
    Server_builder.realtime_binding(runtime),
    ...Server_builder.asset_bindings(~doc_root=".")
  ];
  let public = UniversalRouterDream.endpointRoutes(~router, ~middleware, bindings);
  let run = (routes, verb, target) =>
    Dream.router(routes, Dream.request(~method_=verb, ~target, "")) |> Lwt_main.run;
  let status = response => Dream.status_to_int(Dream.status(response));
  let check = Alcotest.check(Alcotest.int);
  let ready = run(public, `GET, "/readyz");
  check("health", 200, status(ready));
  Alcotest.check(Alcotest.string, "probe", "ok", Dream.body(ready) |> Lwt_main.run);
  check("unscoped health", 0, visits^);
  check("mounted asset", 204, status(run(public, `GET, "/ui/favicon.ico")));
  check("socket needs upgrade", 426, status(run(public, `GET, "/room/_events")));
  check("inherited guard", 2, visits^);
  check("no implicit socket", 404, status(run(public, `GET, "/_events")));
  check("frame excluded", 404, status(run(public, `POST, "/room/api/resync/frame")));
  let internal = UniversalRouterDream.endpointRoutes(~router, ~middleware, ~visibility=Internal,
    [(Realtime.frame, Edge_transport.handle(runtime, ~token=String.make(48, 'a')))]);
  check("mounted frame requires authentication", 403, status(run(internal, `POST, "/room/api/resync/frame")));
  check("internal guard", 3, visits^);
};

let suite = (
  "Cloudflare compatibility",
  [
    Alcotest.test_case("mounted providers and inherited guards", `Quick, mounted),
    Alcotest.test_case("explicit server opt-in", `Quick, flag),
    Alcotest.test_case("SDK probe and redirect isolation", `Quick, probes),
    Alcotest.test_case("private route needs both opt-ins", `Quick, frames),
  ],
);
