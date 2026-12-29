/* Sessions exercised in process, the way a browser would: each [browser]
   keeps the cookies the server sets and sends them back. */
open Melange_json.Primitives;

let host = "app.test";

type browser = {mutable cookies: list((string, string))};

let browser = () => {cookies: []};

let remember = (browser, header) => {
  let parts = List.map(String.trim, String.split_on_char(';', header));
  switch (parts) {
  | [] => ()
  | [pair, ...attributes] =>
    switch (String.index_opt(pair, '=')) {
    | None => ()
    | Some(at) =>
      let name = String.sub(pair, 0, at);
      let value = String.sub(pair, at + 1, String.length(pair) - at - 1);
      let expired =
        value == ""
        || List.exists(a => String.lowercase_ascii(a) == "max-age=0", attributes);
      let others = List.filter(((n, _)) => n != name, browser.cookies);
      browser.cookies = expired ? others : [(name, value), ...others];
    }
  };
};

/* [origin] is the Origin header to send, or [None] to leave it out. [host]
   is the Host header. */
let send =
    (
      ~origin=Some("http://" ++ host),
      ~host=host,
      ~headers=[],
      ~body="",
      browser,
      app,
      method_,
      target,
    ) => {
  let cookie =
    switch (browser.cookies) {
    | [] => []
    | cookies => [
        ("Cookie", String.concat("; ", List.map(((n, v)) => n ++ "=" ++ v, cookies))),
      ]
    };
  let origin =
    switch (origin) {
    | Some(value) => [("Origin", value)]
    | None => []
    };
  let request =
    Dream.request(~method_, ~target, ~headers=[("Host", host)] @ origin @ headers @ cookie, body);
  let response = Lwt_main.run(app(request));
  List.iter(remember(browser), Dream.headers(response, "Set-Cookie"));
  response;
};

let status = response => Dream.status_to_int(Dream.status(response));
let body = response => Lwt_main.run(Dream.body(response));
let json = response => Melange_json.of_string(body(response));
let text = (json, name) =>
  switch (json) {
  | `Assoc(fields) =>
    switch (List.assoc_opt(name, fields)) {
    | Some(`String(value)) => Some(value)
    | _ => None
    }
  | _ => None
  };

let ada: Auth.user = {id: "ada", role: "admin"};
let bob: Auth.user = {id: "bob", role: "member"};

/* The application decides who a sign-in request is. Here the body names them. */
let identify = request =>
  Lwt.map(
    name =>
      switch (name) {
      | "ada" => Ok(ada)
      | "bob" => Ok(bob)
      | _ => Error("unknown user")
      },
    Dream.body(request),
  );

let pages = [
  Dream.get("/me", AuthSession.require((user, _) => Dream.respond(user.Auth.id))),
  Dream.get(
    "/dashboard",
    AuthSession.require(~redirect_to="/welcome", (user, _) => Dream.respond(user.Auth.id)),
  ),
  Dream.get(
    "/admin",
    AuthSession.require_role(~role="admin", (user, _) => Dream.respond(user.Auth.id)),
  ),
  Dream.get("/theme", request =>
    Lwt.map(
      response => {
        Dream.set_cookie(~encrypt=false, response, request, "theme", "dark");
        Dream.set_cookie(~encrypt=false, response, request, "my.dream.session", "1");
        response;
      },
      Dream.respond("ok"),
    )
  ),
  Dream.get("/whoami", request =>
    Dream.respond(
      switch (AuthSession.user(request)) {
      | Some(user) => user.Auth.id
      | None => "nobody"
      },
    )
  ),
];

let server = (~store=?, ~secret=?, ~path=?, ()) =>
  Server_builder.make(~doc_root=".", ())
  |> AuthSession.with_sessions(~store?, ~secret?)
  |> Server_builder.with_routes(AuthSession.routes(~path?, ~sign_in=identify, ()) @ pages)
  |> Server_builder.handler;

/* JSON compared as values, so the order of object fields does not matter. */
let same_json = (label, expected, actual) =>
  Alcotest.(check(string))(
    label,
    Yojson.Basic.to_string(Yojson.Basic.sort(Melange_json.of_string(expected))),
    Yojson.Basic.to_string(Yojson.Basic.sort(actual)),
  );

let auth_state =
  Alcotest.testable(
    (ppf, state) =>
      Format.pp_print_string(ppf, Melange_json.to_string(Auth.auth_state_to_json(state))),
    (==),
  );

/* The body of a session route, read with the codec a client would use. */
let check_state = (label, expected, response) =>
  Alcotest.check(auth_state, label, expected, Auth.auth_state_of_json(json(response)));
let check_status = (label, expected, response) =>
  Alcotest.(check(int))(label, expected, status(response));
let check_not_stored = (label, response) =>
  Alcotest.(check(option(string)))(label, Some("no-store"), Dream.header(response, "Cache-Control"));

let anonymous_by_default = () => {
  let app = server() and tab = browser();
  let response = send(tab, app, `GET, "/auth/session");
  check_status("session route answers", 200, response);
  check_state("nobody is signed in", Auth.Anonymous, response);
  check_not_stored("no cache keeps the answer", response);
  Alcotest.(check(option(string)))(
    "it is JSON",
    Some("application/json"),
    Dream.header(response, "Content-Type"),
  );
  Alcotest.(check(string))("handlers see nobody", "nobody", body(send(tab, app, `GET, "/whoami")));
};

let sign_in_and_out = () => {
  let app = server() and tab = browser();
  ignore(send(tab, app, `GET, "/auth/session"));
  let before = tab.cookies;
  let response = send(~body="ada", tab, app, `POST, "/auth/sign-in");
  check_status("sign-in answers", 200, response);
  check_state("the answer is the new state", Auth.Authenticated(ada), response);
  check_not_stored("no cache keeps the sign-in answer", response);
  same_json(
    "in the derived wire format",
    {|["Authenticated",{"id":"ada","role":"admin"}]|},
    json(response),
  );
  Alcotest.(check(bool))("the session cookie changed", true, tab.cookies != before && tab.cookies != []);
  check_state("later requests are signed in", Auth.Authenticated(ada), send(tab, app, `GET, "/auth/session"));
  Alcotest.(check(string))("handlers see the user", "ada", body(send(tab, app, `GET, "/whoami")));
  let response = send(tab, app, `POST, "/auth/sign-out");
  check_status("sign-out answers", 200, response);
  check_state("the answer is anonymous", Auth.Anonymous, response);
  check_not_stored("nor the sign-out answer", response);
  check_state("later requests are anonymous", Auth.Anonymous, send(tab, app, `GET, "/auth/session"));
  Alcotest.(check(string))("handlers see nobody again", "nobody", body(send(tab, app, `GET, "/whoami")));
};

let rejected_sign_in = () => {
  let app = server() and tab = browser();
  let response = send(~body="mallory", tab, app, `POST, "/auth/sign-in");
  check_status("unknown users get 401", 401, response);
  check_not_stored("no cache keeps a refusal", response);
  Alcotest.(check(option(string)))("with the reason", Some("unknown user"), text(json(response), "error"));
  check_state("and stay anonymous", Auth.Anonymous, send(tab, app, `GET, "/auth/session"));
  ignore(send(~body="bob", tab, app, `POST, "/auth/sign-in"));
  ignore(send(~body="mallory", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("a failed attempt keeps the session", "bob", body(send(tab, app, `GET, "/whoami")));
};

let sessions_are_separate = () => {
  let app = server() and first = browser() and second = browser();
  ignore(send(~body="ada", first, app, `POST, "/auth/sign-in"));
  ignore(send(~body="bob", second, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("first browser", "ada", body(send(first, app, `GET, "/whoami")));
  Alcotest.(check(string))("second browser", "bob", body(send(second, app, `GET, "/whoami")));
  Alcotest.(check(string))("a third has no session", "nobody", body(send(browser(), app, `GET, "/whoami")));
};

let cross_site_posts = () => {
  let app = server() and tab = browser();
  check_status(
    "no Origin or Referer",
    400,
    send(~origin=None, ~body="ada", tab, app, `POST, "/auth/sign-in"),
  );
  check_status(
    "another site",
    400,
    send(~origin=Some("http://evil.test"), ~body="ada", tab, app, `POST, "/auth/sign-in"),
  );
  check_state("nobody was signed in", Auth.Anonymous, send(tab, app, `GET, "/auth/session"));
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  check_status(
    "sign-out from another site",
    400,
    send(~origin=Some("http://evil.test"), tab, app, `POST, "/auth/sign-out"),
  );
  Alcotest.(check(string))("is ignored", "ada", body(send(tab, app, `GET, "/whoami")));
};

/* The Set-Cookie header of the session, as the server wrote it. */
let session_cookie = response =>
  List.find_opt(
    cookie => String.length(cookie) >= 14 && String.sub(cookie, 0, 14) == "dream.session=",
    Dream.headers(response, "Set-Cookie"),
  );

let is_secure = cookie =>
  List.exists(
    attribute => String.lowercase_ascii(String.trim(attribute)) == "secure",
    String.split_on_char(';', cookie),
  );

let secure_behind_a_proxy = () => {
  let app = server();
  let visit = headers => session_cookie(send(~headers, browser(), app, `GET, "/auth/session"));
  let secure = headers => Option.map(is_secure, visit(headers));
  Alcotest.(check(option(bool)))("plain HTTP: not Secure", Some(false), secure([]));
  Alcotest.(check(option(bool)))(
    "an https page behind a proxy: Secure",
    Some(true),
    secure([("X-Forwarded-Proto", "https")]),
  );
  Alcotest.(check(option(bool)))(
    "the first hop is the browser's",
    Some(true),
    secure([("X-Forwarded-Proto", "HTTPS, http")]),
  );
  Alcotest.(check(option(bool)))(
    "an http page behind a proxy: not Secure",
    Some(false),
    secure([("X-Forwarded-Proto", "http")]),
  );
  /* A cookie of the application is its own business. */
  let themed = send(~headers=[("X-Forwarded-Proto", "https")], browser(), app, `GET, "/theme");
  let theme =
    List.find_opt(
      cookie => String.length(cookie) >= 6 && String.sub(cookie, 0, 6) == "theme=",
      Dream.headers(themed, "Set-Cookie"),
    );
  Alcotest.(check(option(bool)))("other cookies are left alone", Some(false), Option.map(is_secure, theme));
  let lookalike =
    List.find_opt(
      cookie => String.starts_with(~prefix="my.dream.session=", cookie),
      Dream.headers(themed, "Set-Cookie"),
    );
  Alcotest.(check(option(bool)))(
    "also one with a similar name",
    Some(false),
    Option.map(is_secure, lookalike),
  );
  Alcotest.(check(option(bool)))(
    "next to a Secure session cookie",
    Some(true),
    Option.map(is_secure, session_cookie(themed)),
  );
  /* The cookie written at sign-in is the one the browser keeps. */
  let response =
    send(
      ~headers=[("X-Forwarded-Proto", "https")],
      ~origin=Some("https://app.test"),
      ~body="ada",
      browser(),
      app,
      `POST,
      "/auth/sign-in",
    );
  check_status("sign-in through the proxy", 200, response);
  Alcotest.(check(option(bool)))("its cookie is Secure", Some(true), Option.map(is_secure, session_cookie(response)));
  Alcotest.(check(int))(
    "and is written once",
    1,
    List.length(
      List.filter(
        cookie => String.length(cookie) >= 14 && String.sub(cookie, 0, 14) == "dream.session=",
        Dream.headers(response, "Set-Cookie"),
      ),
    ),
  );
};

/* What a browser and a proxy can send with a POST, and whether it is let in. */
let same_origin = () => {
  let app = server();
  let post = (~origin=None, ~host=?, headers) =>
    status(send(~origin, ~host?, ~headers, ~body="ada", browser(), app, `POST, "/auth/sign-in"));
  let check = (label, expected, actual) => Alcotest.(check(int))(label, expected, actual);
  check("https page behind a proxy that ends TLS", 200, post(~origin=Some("https://app.test"), []));
  check("the browser says same-origin", 200, post([("Sec-Fetch-Site", "same-origin")]));
  check(
    "the browser says cross-site, whatever Origin claims",
    400,
    post(~origin=Some("http://app.test"), [("Sec-Fetch-Site", "cross-site")]),
  );
  check(
    "a sibling subdomain is another origin",
    400,
    post(~origin=Some("http://app.test"), [("Sec-Fetch-Site", "same-site")]),
  );
  check("Referer stands in for a missing Origin", 200, post([("Referer", "http://app.test/sign-in")]));
  check(
    "and for a null Origin",
    400,
    post(~origin=Some("null"), [("Referer", "http://evil.test/")]),
  );
  check("another port is another origin", 400, post(~origin=Some("http://app.test:8081"), []));
  check("a default port written out is the same origin", 200, post(~origin=Some("http://app.test:80"), []));
  check(
    "also in Host, as some proxies write it",
    200,
    post(~origin=Some("https://app.test"), ~host="app.test:443", []),
  );
  check(
    "and for plain HTTP",
    200,
    post(~origin=Some("http://app.test"), ~host="app.test:80", []),
  );
  check(
    "a port that is not the default stays another origin",
    400,
    post(~origin=Some("https://app.test:8443"), []),
  );
  check(
    "in Host as well",
    400,
    post(~origin=Some("https://app.test"), ~host="app.test:8443", []),
  );
  check(
    "an http page is another origin once the proxy says the browser used https",
    400,
    post(~origin=Some("http://app.test"), [("X-Forwarded-Proto", "https")]),
  );
  check(
    "the https page still passes there",
    200,
    post(~origin=Some("https://app.test"), [("X-Forwarded-Proto", "https")]),
  );
  check("host names compare without case", 200, post(~origin=Some("http://APP.test"), []));
  check("an Origin that is not a URL", 400, post(~origin=Some("app.test"), []));
  check("a page that is neither http nor https", 400, post(~origin=Some("ftp://app.test"), []));
  /* On routes of the application, and without the session middleware. */
  let guarded =
    Dream.router([
      Dream.post("/save", AuthSession.same_origin(_ => Dream.respond("saved"))),
      Dream.get("/save", AuthSession.same_origin(_ => Dream.respond("form"))),
    ]);
  check(
    "a state-changing route of the app",
    400,
    status(send(~origin=Some("http://evil.test"), browser(), guarded, `POST, "/save")),
  );
  check("from its own site", 200, status(send(browser(), guarded, `POST, "/save")));
  check(
    "reading stays open",
    200,
    status(send(~origin=Some("http://evil.test"), browser(), guarded, `GET, "/save")),
  );
};

let guards = () => {
  let app = server() and tab = browser();
  let response = send(tab, app, `GET, "/me");
  check_status("anonymous gets 401", 401, response);
  Alcotest.(check(string))("with an empty body", "", body(response));
  let response = send(tab, app, `GET, "/dashboard");
  check_status("or a redirect", 303, response);
  Alcotest.(check(option(string)))("to the given page", Some("/welcome"), Dream.header(response, "Location"));
  check_status("roles need a user first", 401, send(tab, app, `GET, "/admin"));
  ignore(send(~body="bob", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("a user passes", "bob", body(send(tab, app, `GET, "/me")));
  Alcotest.(check(string))("the redirecting guard too", "bob", body(send(tab, app, `GET, "/dashboard")));
  let response = send(tab, app, `GET, "/admin");
  check_status("the wrong role gets 403", 403, response);
  Alcotest.(check(string))("with an empty body", "", body(response));
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("the right role passes", "ada", body(send(tab, app, `GET, "/admin")));
};

let other_stores_and_paths = () => {
  let app = server(~store=AuthSession.Cookie, ~secret="0123456789abcdef0123456789abcdef", ~path="/api/auth", ());
  let tab = browser();
  check_status("the default path is gone", 404, send(tab, app, `GET, "/auth/session"));
  check_state("custom path", Auth.Anonymous, send(tab, app, `GET, "/api/auth/session"));
  check_state("cookie store signs in", Auth.Authenticated(ada), send(~body="ada", tab, app, `POST, "/api/auth/sign-in"));
  Alcotest.(check(string))("and remembers", "ada", body(send(tab, app, `GET, "/whoami")));
  /* A second server with the same secret reads the same cookie. */
  let twin = server(~store=AuthSession.Cookie, ~secret="0123456789abcdef0123456789abcdef", ());
  Alcotest.(check(string))("a server with the same secret agrees", "ada", body(send(tab, twin, `GET, "/whoami")));
};

/* The cookie store keeps nothing on the server, so it cannot take back a
   cookie it has handed out. The guide says so; this keeps it honest. */
let cookie_store_keeps_no_record = () => {
  let secret = "0123456789abcdef0123456789abcdef";
  let app = server(~store=AuthSession.Cookie, ~secret, ());
  let tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let copied = {cookies: tab.cookies};
  check_state("sign-out answers anonymous", Auth.Anonymous, send(tab, app, `POST, "/auth/sign-out"));
  Alcotest.(check(string))("the browser is signed out", "nobody", body(send(tab, app, `GET, "/whoami")));
  Alcotest.(check(string))(
    "a copy of the old cookie still signs in",
    "ada",
    body(send(copied, app, `GET, "/whoami")),
  );
  /* The stores that keep sessions on the server do take it back. */
  let app = server() and tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let copied = {cookies: tab.cookies};
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  Alcotest.(check(string))(
    "the memory store forgets the old session",
    "nobody",
    body(send(copied, app, `GET, "/whoami")),
  );
};

let middleware_alone = () => {
  let app = AuthSession.middleware((), Dream.router(AuthSession.routes(~sign_in=identify, ()) @ pages));
  let tab = browser();
  ignore(send(~body="bob", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("works without Server_builder", "bob", body(send(tab, app, `GET, "/whoami")));
  let direct = AuthSession.middleware((), request =>
    Lwt.bind(AuthSession.sign_in(request, ada), () =>
      Dream.respond(
        switch (AuthSession.state(request)) {
        | Auth.Authenticated(user) => user.id
        | Auth.Anonymous => "nobody"
        },
      )
    )
  );
  Alcotest.(check(string))("sign_in is visible in the same request", "ada", body(send(browser(), direct, `GET, "/")));
};

let middleware_order = () => {
  let tag = (name, inner, request) =>
    Lwt.map(
      response => {
        Dream.add_header(response, "X-Order", name);
        response;
      },
      inner(request),
    );
  let app =
    Server_builder.make(~doc_root=".", ())
    |> Server_builder.with_dream_middleware(tag("first"))
    |> Server_builder.with_dream_middleware(tag("second"))
    |> Server_builder.with_routes([Dream.get("/", _ => Dream.respond("ok"))])
    |> Server_builder.handler;
  let response = send(browser(), app, `GET, "/");
  /* The innermost middleware adds its header first. */
  Alcotest.(check(list(string)))("first added is outermost", ["second", "first"], Dream.headers(response, "X-Order"));
  let probe = send(browser(), app, `GET, "/readyz");
  check_status("readiness is still served", 200, probe);
  Alcotest.(check(list(string)))("outside the middlewares", [], Dream.headers(probe, "X-Order"));
  let tab = browser();
  check_status("with sessions on", 200, send(tab, server(), `GET, "/readyz"));
  Alcotest.(check(int))("a probe opens no session", 0, List.length(tab.cookies));
};

/* A state record of an application, deriving its codec from Auth's. */
[@deriving json]
type page = {
  title: string,
  auth: Auth.auth_state,
  viewer: option(Auth.user),
};

let json_codec = () => {
  let wire = state => Auth.auth_state_to_json(state);
  same_json("anonymous on the wire", {|["Anonymous"]|}, wire(Auth.Anonymous));
  same_json(
    "a user on the wire",
    {|["Authenticated",{"id":"ada","role":"admin"}]|},
    wire(Auth.Authenticated(ada)),
  );
  same_json("a user alone", {|{"id":"bob","role":"member"}|}, Auth.user_to_json(bob));
  let read = text => Auth.auth_state_of_json(Melange_json.of_string(text));
  let same = (label, state) =>
    Alcotest.check(auth_state, label, state, read(Melange_json.to_string(wire(state))));
  same("anonymous", Auth.Anonymous);
  same("a user", Auth.Authenticated(ada));
  same("awkward text", Auth.Authenticated({id: "a\"b\\c\n\t</script>", role: "r\195\169le \240\159\153\130"}));
  Alcotest.check(
    auth_state,
    "unknown user fields are ignored",
    Auth.Authenticated(ada),
    read({|["Authenticated",{"id":"ada","role":"admin","email":"ada@example.test"}]|}),
  );
  Alcotest.(check(bool))(
    "a user reads back",
    true,
    Auth.user_of_json(Melange_json.of_string({|{"role":"member","id":"bob"}|})) == bob,
  );
  List.iter(
    bad =>
      switch (read(bad)) {
      | exception (Melange_json.Of_json_error(_)) => ()
      | _ => Alcotest.fail("accepted " ++ bad)
      },
    [
      "[]",
      "{}",
      "null",
      {|["Other"]|},
      {|["Authenticated"]|},
      {|["Authenticated",{"id":"u"}]|},
      {|["Authenticated",{"id":1,"role":"r"}]|},
      {|{"state":"anonymous"}|},
    ],
  );
  let page = {title: "Home", auth: Auth.Authenticated(ada), viewer: Some(bob)};
  Alcotest.(check(bool))(
    "a record with auth fields derives its codec",
    true,
    page_of_json(Melange_json.of_string(Melange_json.to_string(page_to_json(page)))) == page,
  );
  same_json(
    "and nests the same wire format",
    {|{"title":"Home","auth":["Anonymous"],"viewer":null}|},
    page_to_json({title: "Home", auth: Auth.Anonymous, viewer: None}),
  );
};

/* Shared code names AuthClient on the server too, where it does nothing. */
let client_on_the_server = () => {
  let auth = Auth.make();
  let answer = Lwt_main.run(AuthClient.sign_in(~body="ada", auth));
  Alcotest.(check(bool))(
    "the server does not call its own routes",
    true,
    answer == Error("AuthClient only runs in the browser"),
  );
  Alcotest.(check(bool))("and the holder is untouched", false, Auth.is_authenticated(auth));
};

/* A session field that is not a state means nobody is signed in. */
let damaged_session = () => {
  let app =
    AuthSession.middleware((), request =>
      Lwt.bind(Dream.set_session_field(request, "resync.auth", "not a state"), () =>
        Dream.respond(
          switch (AuthSession.user(request)) {
          | Some(user) => user.Auth.id
          | None => "nobody"
          },
        )
      )
    );
  Alcotest.(check(string))("reads as anonymous", "nobody", body(send(browser(), app, `GET, "/")));
};

let () =
  Alcotest.run(
    "sessions",
    [
      (
        "session",
        [
          Alcotest.test_case("anonymous by default", `Quick, anonymous_by_default),
          Alcotest.test_case("sign in and out", `Quick, sign_in_and_out),
          Alcotest.test_case("rejected sign-in", `Quick, rejected_sign_in),
          Alcotest.test_case("separate browsers", `Quick, sessions_are_separate),
          Alcotest.test_case("cross-site posts", `Quick, cross_site_posts),
          Alcotest.test_case("same origin", `Quick, same_origin),
          Alcotest.test_case("secure behind a proxy", `Quick, secure_behind_a_proxy),
          Alcotest.test_case("guards", `Quick, guards),
          Alcotest.test_case("cookie store and custom path", `Quick, other_stores_and_paths),
          Alcotest.test_case("what the cookie store cannot take back", `Quick, cookie_store_keeps_no_record),
          Alcotest.test_case("middleware alone", `Quick, middleware_alone),
          Alcotest.test_case("damaged session", `Quick, damaged_session),
        ],
      ),
      (
        "server builder",
        [Alcotest.test_case("middleware order", `Quick, middleware_order)],
      ),
      (
        "auth",
        [
          Alcotest.test_case("json codec", `Quick, json_codec),
          Alcotest.test_case("client on the server", `Quick, client_on_the_server),
        ],
      ),
    ],
  );
