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

let suite = (
  "Cloudflare compatibility",
  [
    Alcotest.test_case("explicit server opt-in", `Quick, flag),
    Alcotest.test_case("SDK probe and redirect isolation", `Quick, probes),
    Alcotest.test_case("private route needs both opt-ins", `Quick, frames),
  ],
);
