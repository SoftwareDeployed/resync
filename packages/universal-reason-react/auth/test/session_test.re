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
let request =
    (
      ~origin=Some("http://" ++ host),
      ~host=host,
      ~headers=[],
      ~body="",
      browser,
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
  Dream.request(~method_, ~target, ~headers=[("Host", host)] @ origin @ headers @ cookie, body);
};
/* The browser's side of an answer that may still be on its way. */
let finish = (browser, response) => {
  let response = Lwt_main.run(response);
  List.iter(remember(browser), Dream.headers(response, "Set-Cookie"));
  response;
};
let send = (~origin=?, ~host=?, ~headers=?, ~body=?, browser, app, method_, target) =>
  finish(browser, app(request(~origin?, ~host?, ~headers?, ~body?, browser, method_, target)));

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
  Dream.get("/broken", _ => Lwt.fail_with("broken")),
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

let server = (~path=?, ~cookie=?, ~lifetime=?, ~secure=?, ()) => {
  let session = AuthSession.middleware(~cookie?, ~lifetime?, ~secure?, ());
  Dream.router([
    Dream.scope("/", [session], AuthSession.routes(~path?, ~sign_in=identify, ()) @ pages),
  ]);
};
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

let whoami = (browser, app) => body(send(browser, app, `GET, "/whoami"));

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
  Alcotest.(check(string))("handlers see nobody", "nobody", whoami(tab, app));
  /* A session per visitor would let anyone fill the store. */
  Alcotest.(check(int))("a visitor gets no cookie", 0, List.length(tab.cookies));
};

let sign_in_and_out = () => {
  let app = server() and tab = browser();
  let response = send(~body="ada", tab, app, `POST, "/auth/sign-in");
  check_status("sign-in answers", 200, response);
  check_state("the answer is the new state", Auth.Authenticated(ada), response);
  check_not_stored("no cache keeps the sign-in answer", response);
  same_json(
    "in the derived wire format",
    {|["Authenticated",{"id":"ada","role":"admin"}]|},
    json(response),
  );
  Alcotest.(check(list(string)))("one cookie", ["resync.session"], List.map(fst, tab.cookies));
  check_state("later requests are signed in", Auth.Authenticated(ada), send(tab, app, `GET, "/auth/session"));
  Alcotest.(check(string))("handlers see the user", "ada", body(send(tab, app, `GET, "/whoami")));
  let response = send(tab, app, `POST, "/auth/sign-out");
  check_status("sign-out answers", 200, response);
  check_state("the answer is anonymous", Auth.Anonymous, response);
  check_not_stored("nor the sign-out answer", response);
  check_state("later requests are anonymous", Auth.Anonymous, send(tab, app, `GET, "/auth/session"));
  Alcotest.(check(string))("handlers see nobody again", "nobody", body(send(tab, app, `GET, "/whoami")));
  Alcotest.(check(int))("and the cookie is gone", 0, List.length(tab.cookies));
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

/* The one Set-Cookie header of an answer: its name, and its attributes in
   lower case. */
let written = response =>
  switch (Dream.headers(response, "Set-Cookie")) {
  | [cookie] =>
    let parts = List.map(String.trim, String.split_on_char(';', cookie));
    let name = List.hd(String.split_on_char('=', List.hd(parts)));
    let attributes = List.map(String.lowercase_ascii, List.tl(parts));
    (name, List.sort(compare, attributes));
  | cookies => Alcotest.fail(string_of_int(List.length(cookies)) ++ " cookies")
  };

let cookie_attributes = () => {
  let app = server();
  let sign_in = (~headers=[], ~origin="http://app.test", browser) =>
    send(~headers, ~origin=Some(origin), ~body="ada", browser, app, `POST, "/auth/sign-in");
  let shape = Alcotest.(pair(string, list(string)));
  let plain = ["httponly", "max-age=1209600", "path=/", "samesite=lax"];
  let secure = List.sort(compare, ["secure", ...plain]);
  Alcotest.check(shape, "plain HTTP", ("resync.session", plain), written(sign_in(browser())));
  let https = [("X-Forwarded-Proto", "https")];
  let tab = browser();
  Alcotest.check(
    shape,
    "behind a proxy that ends TLS",
    ("__Host-resync.session", secure),
    written(sign_in(~headers=https, ~origin="https://app.test", tab)),
  );
  Alcotest.check(
    shape,
    "the first hop is the browser's",
    ("__Host-resync.session", secure),
    written(sign_in(~headers=[("X-Forwarded-Proto", "HTTPS, http")], ~origin="https://app.test", browser())),
  );
  Alcotest.(check(string))("and it signs in", "ada", body(send(~headers=https, tab, app, `GET, "/whoami")));
  /* A sibling subdomain can set the plain name for this host, not the other. */
  let planted = {cookies: List.map(((_, value)) => ("resync.session", value), tab.cookies)};
  Alcotest.(check(string))(
    "over https only the protected name counts",
    "nobody",
    body(send(~headers=https, planted, app, `GET, "/whoami")),
  );
  let response = send(~headers=https, ~origin=Some("https://app.test"), tab, app, `POST, "/auth/sign-out");
  let (name, attributes) = written(response);
  Alcotest.(check(string))("sign-out removes the same cookie", "__Host-resync.session", name);
  Alcotest.(check(bool))("at once", true, List.mem("max-age=0", attributes));
  /* A server that was told needs no header, and no header talks it out of it. */
  let app = server(~secure=true, ()) and tab = browser();
  let sign_in = (~headers=[], browser) =>
    send(~headers, ~origin=Some("https://app.test"), ~body="ada", browser, app, `POST, "/auth/sign-in");
  let expected = ("__Host-resync.session", secure);
  Alcotest.check(shape, "told to be secure", expected, written(sign_in(tab)));
  Alcotest.check(
    shape, "whatever a proxy says", expected,
    written(sign_in(~headers=[("X-Forwarded-Proto", "http")], browser())),
  );
  Alcotest.(check(string))("it signs in", "ada", whoami(tab, app));
  let planted = {cookies: List.map(((_, value)) => ("resync.session", value), tab.cookies)};
  Alcotest.(check(string))("never by the plain name", "nobody", whoami(planted, app));
  check_status(
    "an http page is another site",
    400,
    send(~origin=Some("http://app.test"), ~body="ada", tab, app, `POST, "/auth/sign-in"),
  );
};

/* A page sends several requests at a time. One that left before the sign-in
   and is answered after it must not take the new cookie away. */
let answers_out_of_order = () => {
  let (gate, go_on) = Lwt.wait();
  let session = AuthSession.middleware();
  let app =
    Dream.router([
      Dream.scope("/", [session], AuthSession.routes(~sign_in=identify, ()) @ pages @ [
        Dream.get("/slow", request =>
          Lwt.bind(gate, () =>
            Dream.respond(Option.fold(~none="nobody", ~some=user => user.Auth.id, AuthSession.user(request)))
          )
        ),
      ]),
    ]);
  let tab = browser();
  ignore(send(~body="bob", tab, app, `POST, "/auth/sign-in"));
  let earlier = {cookies: tab.cookies};
  let slow = app(request(tab, `GET, "/slow"));
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let signed_in = tab.cookies;
  Alcotest.(check(bool))("still on its way", true, Lwt.is_sleeping(slow));
  Lwt.wakeup_later(go_on, ());
  let slow = finish(tab, slow);
  Alcotest.(check(string))("it was bob's request", "bob", body(slow));
  Alcotest.(check(list(string)))("its answer sets no cookie", [], Dream.headers(slow, "Set-Cookie"));
  Alcotest.(check(bool))("the browser keeps the new one", true, tab.cookies == signed_in);
  Alcotest.(check(string))("and the new session", "ada", whoami(tab, app));
  Alcotest.(check(string))("the earlier one is over", "nobody", whoami(earlier, app));
};

/* Every request with a cookie is noted while it is served. Answers for three
   of them whether they are still there afterwards. */
let requests_kept = (tab, app) => {
  let served = Weak.create(3);
  let serve = (at, target) => {
    let request = request(tab, `GET, target);
    Weak.set(served, at, Some(request));
    ignore(Lwt_main.run(Lwt.catch(() => app(request), _ => Dream.respond(""))));
  };
  serve(0, "/whoami");
  serve(1, "/missing");
  serve(2, "/broken");
  Gc.full_major();
  List.init(3, Weak.check(served));
};
let requests_are_forgotten = () => {
  let app = server() and tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let kept = requests_kept(tab, app);
  /* Used once more, so that it was there all along. */
  Alcotest.(check(string))("the server still knows ada", "ada", whoami(tab, app));
  Alcotest.(check(list(bool)))("but none of her requests", [false, false, false], kept);
};

let tokens = () => {
  let app = server();
  let token = browser => List.assoc("resync.session", browser.cookies);
  let first = browser() and second = browser();
  ignore(send(~body="ada", first, app, `POST, "/auth/sign-in"));
  ignore(send(~body="ada", second, app, `POST, "/auth/sign-in"));
  Alcotest.(check(int))("256 random bits", 43, String.length(token(first)));
  Alcotest.(check(bool))("never the same", true, token(first) != token(second));
  List.iter(
    value => {
      let response = send({cookies: [("resync.session", value)]}, app, `GET, "/whoami");
      Alcotest.(check(string))("an unknown token is nobody", "nobody", body(response));
      Alcotest.(check(list(string)))("and gets no cookie", [], Dream.headers(response, "Set-Cookie"));
    },
    ["x", String.make(43, 'A'), String.make(100000, 'A'), String.sub(token(first), 0, 42)],
  );
};

/* A copy of the cookie is worth nothing once the session has ended, and
   using it does not make the session last longer. */
let sessions_end = () => {
  let app = server() and tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let copy = {cookies: tab.cookies};
  Alcotest.(check(string))("a copy works while the session lives", "ada", whoami(copy, app));
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  Alcotest.(check(string))("not after sign-out", "nobody", whoami(copy, app));
  let app = server(~lifetime=1.2, ()) and tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let copy = {cookies: tab.cookies};
  let rec use = remaining =>
    if (remaining > 0) {
      Lwt_main.run(Lwt_unix.sleep(0.35));
      ignore(whoami(copy, app));
      use(remaining - 1);
    };
  Alcotest.(check(string))("signed in", "ada", whoami(copy, app));
  use(4);
  Alcotest.(check(string))("nor after its lifetime, however much it is used", "nobody", whoami(copy, app));
  let rejects = build =>
    switch (build()) {
    | exception (Invalid_argument(_)) => ()
    | _ => Alcotest.fail("accepted")
    };
  rejects(() => AuthSession.middleware(~lifetime=0., ()));
  rejects(() => AuthSession.middleware(~lifetime=nan, ()));
  rejects(() => AuthSession.middleware(~recheck=0., ()));
};

let everywhere = () => {
  let session = AuthSession.middleware();
  let app =
    Dream.router([
      Dream.scope("/", [session], AuthSession.routes(~sign_in=identify, ()) @ pages @ [
        Dream.post("/reset/:id", request =>
          Lwt.bind(AuthSession.sign_out_everywhere(request, ~user_id=Dream.param(request, "id")), () =>
            Dream.respond(
              switch (AuthSession.user(request)) {
              | Some(user) => user.Auth.id
              | None => "nobody"
              },
            )
          )
        ),
      ]),
    ]);
  let phone = browser() and laptop = browser() and other = browser();
  ignore(send(~body="ada", phone, app, `POST, "/auth/sign-in"));
  ignore(send(~body="ada", laptop, app, `POST, "/auth/sign-in"));
  ignore(send(~body="bob", other, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("bob stays signed in", "bob", body(send(other, app, `POST, "/reset/ada")));
  Alcotest.(check(string))("ada's phone is signed out", "nobody", whoami(phone, app));
  Alcotest.(check(string))("and her laptop", "nobody", whoami(laptop, app));
  Alcotest.(check(string))("not bob", "bob", whoami(other, app));
  Alcotest.(check(string))("one's own session ends at once", "nobody", body(send(other, app, `POST, "/reset/bob")));
  Alcotest.(check(int))("with its cookie", 0, List.length(other.cookies));
};

/* Somebody who knows the old password signs in again and again. The check of
   one of these sign-ins reads the account just before the password changes,
   and ends after all sessions were ended. */
let overtaken_sign_in = () => {
  let password = ref("old") and role = ref("admin");
  let hold = ref(Lwt.return_unit) and checks = ref(0);
  /* Reads the account, then takes its time with the password. */
  let check = request => {
    incr(checks);
    let expected = password^ and user = {Auth.id: "ada", role: role^} and wait = hold^;
    Lwt.bind(Dream.body(request), given =>
      Lwt.map(() => given == expected ? Ok(user) : Error("wrong password"), wait)
    );
  };
  let account = _ => Lwt.return_ok({Auth.id: "ada", role: role^});
  let everywhere = request => AuthSession.sign_out_everywhere(request, ~user_id="ada");
  let answer = request =>
    Dream.respond(
      switch (AuthSession.user(request)) {
      | Some(user) => user.Auth.id ++ " " ++ user.role
      | None => "nobody"
      },
    );
  let session = AuthSession.middleware();
  let app =
    Dream.router([
      Dream.scope("/", [session], AuthSession.routes(~sign_in=check, ()) @ [
        Dream.get("/who", answer),
        /* Changes the password and keeps this browser signed in. */
        Dream.post("/password", request => {
          password := "new";
          Lwt.bind(everywhere(request), () =>
            Lwt.bind(AuthSession.sign_in(request, account), _ => answer(request))
          );
        }),
        Dream.post("/demote", request => {
          role := "member";
          Lwt.bind(everywhere(request), () => answer(request));
        }),
        /* The interface says not to do this. */
        Dream.post("/inside", request =>
          Lwt.bind(
            AuthSession.sign_in(request, request => Lwt.bind(everywhere(request), () => account(request))),
            _ => answer(request),
          )
        ),
      ]),
    ]);
  let who = browser => body(send(browser, app, `GET, "/who"));
  /* Starts a sign-in, lets [change] happen while its check runs, ends it. */
  let overtaken = (browser, password, change) => {
    let (gate, go_on) = Lwt.wait();
    hold := gate;
    checks := 0;
    let late = app(request(~body=password, browser, `POST, "/auth/sign-in"));
    change();
    hold := Lwt.return_unit;
    Alcotest.(check(bool))("the sign-in is under way", true, Lwt.is_sleeping(late));
    Lwt.wakeup_later(go_on, ());
    let late = finish(browser, late);
    Alcotest.(check(int))("its check runs again", 2, checks^);
    late;
  };
  let thief = browser() and owner = browser() and phone = browser();
  let late =
    overtaken(thief, "old", () =>
      Alcotest.(check(string))("the password changes", "ada admin", body(send(owner, app, `POST, "/password")))
    );
  check_status("the old password no longer counts", 401, late);
  Alcotest.(check(list(string)))("no cookie", [], Dream.headers(late, "Set-Cookie"));
  Alcotest.(check(string))("no session", "nobody", who(thief));
  Alcotest.(check(string))("the owner stays signed in", "ada admin", who(owner));
  let late =
    overtaken(phone, "new", () =>
      Alcotest.(check(string))("the account is demoted", "nobody", body(send(owner, app, `POST, "/demote")))
    );
  check_state("the sign-in gets the new role", Auth.Authenticated({id: "ada", role: "member"}), late);
  Alcotest.(check(string))("and keeps it", "ada member", who(phone));
  switch (send(phone, app, `POST, "/inside")) {
  | exception (Failure(_)) => ()
  | _ => Alcotest.fail("a check that ends the sessions it is about to add to went through")
  };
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
  /* Names that a URL parser can cut short, or read past. */
  check("a name that begins with this address", 400, post(~origin=Some("http://1.2.3.4.evil.test"), ~host="1.2.3.4", []));
  check(
    "two names that begin with the same address",
    400,
    post(~origin=Some("http://1.2.3.4.a.app.test"), ~host="1.2.3.4.b.app.test", []),
  );
  check("the address itself", 200, post(~origin=Some("http://1.2.3.4:8080"), ~host="1.2.3.4:8080", []));
  check("this name as a user of another", 400, post(~origin=Some("http://app.test@evil.test"), []));
  check("an IPv6 address", 200, post(~origin=Some("http://[::1]:8080"), ~host="[::1]:8080", []));
  check("another one", 400, post(~origin=Some("http://[::2]:8080"), ~host="[::1]:8080", []));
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

/* Two applications under one host, such as two demos behind one Worker. */
let paths_and_names = () => {
  let one = server(~path="/api/auth", ~cookie="one.session", ()) and two = server();
  let tab = browser();
  check_status("the default path is gone", 404, send(tab, one, `GET, "/auth/session"));
  check_state("custom path", Auth.Authenticated(ada), send(~body="ada", tab, one, `POST, "/api/auth/sign-in"));
  ignore(send(~body="bob", tab, two, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("the first keeps its session", "ada", whoami(tab, one));
  Alcotest.(check(string))("the second has its own", "bob", whoami(tab, two));
};

let middleware_alone = () => {
  let app = AuthSession.middleware((), Dream.router(AuthSession.routes(~sign_in=identify, ()) @ pages));
  let tab = browser();
  ignore(send(~body="bob", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("works around a router", "bob", whoami(tab, app));
  let direct = AuthSession.middleware((), request =>
    Lwt.bind(AuthSession.sign_in(request, _ => Lwt.return_ok(ada)), _ =>
      Dream.respond(
        switch (AuthSession.state(request)) {
        | Auth.Authenticated(user) => user.id
        | Auth.Guest(_)
        | Auth.Anonymous => "nobody"
        },
      )
    )
  );
  Alcotest.(check(string))("sign_in is visible in the same request", "ada", body(send(browser(), direct, `GET, "/")));
  switch (AuthSession.user(Dream.request(""))) {
  | exception (Failure(_)) => ()
  | _ => Alcotest.fail("answered without the middleware")
  };
};

/* An application as its server mounts it: the route tree names the session
   and has the session's own routes. */
module HomePage = {
  let make = (~params as _, ~searchParams as _, ()) => React.null;
};
let in_a_route_tree = () => {
  let page = UniversalRouter.get("/account");
  let router: UniversalRouter.t(unit) =
    UniversalRouter.(
      create([
        mount(Health.routes()),
        group(~middleware=["session"], [
          mount(Session.routes()),
          mount(fragment(() => [resource(page)])),
          index(~id="home", ~page=(module HomePage), ()),
        ], ()),
      ])
    );
  /* Server rendering reads the same session. */
  let rendered =
    UniversalRouterDream.app(
      ~router,
      ~getServerState=context =>
        Lwt.return(UniversalRouterDream.Redirect({
          location: "/as/" ++ Option.fold(~none="nobody", ~some=user => user.Auth.id, AuthSession.user(context.request)),
          permanent: false,
        })),
      ~render=(~context as _, ~serverState as _, ()) => React.null,
      (),
    );
  let session = AuthSession.middleware();
  let app =
    Dream.router(
      UniversalRouterDream.mount(
        ~router,
        ~page=UniversalRouterDream.handler(~app=rendered),
        ~middleware=[("session", session)],
        [
          Server_builder.health_binding,
          (page, AuthSession.require((user, _) => Dream.respond(user.Auth.id))),
          ...AuthSession.bindings(~sign_in=identify, ()),
        ],
      ),
    );
  let tab = browser();
  let probe = send(tab, app, `GET, "/readyz");
  check_status("the probe", 200, probe);
  Alcotest.(check(list(string)))("opens no session", [], Dream.headers(probe, "Set-Cookie"));
  check_status("the page needs a user", 401, send(tab, app, `GET, "/account"));
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("and sees the one who signed in", "ada", body(send(tab, app, `GET, "/account")));
  Alcotest.(check(option(string)))("so does a rendered page", Some("/as/ada"),
    Dream.header(send(tab, app, `GET, "/"), "Location"));
};

/* The session's routes answer the same in a route tree and as a list. */
let in_a_tree_or_a_list = () => {
  let answers = (~sign_in=?, ~in_a_tree, ()) => {
    let session = AuthSession.middleware(~guests=(_, _, _) => Lwt.return_unit, ());
    let router: UniversalRouter.t(unit) =
      UniversalRouter.(create([group(~middleware=["session"], [mount(Session.routes())], ())]));
    let app =
      Dream.router(
        in_a_tree
          ? UniversalRouterDream.endpointRoutes(
              ~router,
              ~middleware=[("session", session)],
              AuthSession.bindings(~sign_in?, ()),
            )
          : [Dream.scope("/", [session], AuthSession.routes(~sign_in?, ()))],
      );
    let tab = browser();
    let here = "http://" ++ host and evil = "http://evil.test";
    [
      (here, "", `GET, "/auth/session"),
      (here, "", `POST, "/auth/guest"),
      (evil, "", `POST, "/auth/guest"),
      (here, "mallory", `POST, "/auth/sign-in"),
      (here, "ada", `POST, "/auth/sign-in"),
      (evil, "ada", `POST, "/auth/sign-in"),
      (evil, "", `POST, "/auth/sign-out"),
      (here, "", `POST, "/auth/sign-out"),
      (here, "", `GET, "/auth/sign-in"),
    ]
    |> List.map(((origin, sent, method_, target)) => {
         let response = send(~origin=Some(origin), ~body=sent, tab, app, method_, target);
         let said = body(response);
         String.concat(" ", [
           string_of_int(status(response)),
           Option.value(Dream.header(response, "Cache-Control"), ~default="-"),
           String.starts_with(~prefix={|["Guest"|}, said) ? "a guest" : said,
         ]);
       });
  };
  let anonymous = {|200 no-store ["Anonymous"]|};
  let compare = (label, ~sign_in=?, expected) =>
    List.iter(
      in_a_tree =>
        Alcotest.(check(list(string)))(
          label ++ (in_a_tree ? ", in a tree" : ", as a list"),
          expected,
          answers(~sign_in?, ~in_a_tree, ()),
        ),
      [true, false],
    );
  compare("with accounts", ~sign_in=identify, [
    anonymous,
    "200 no-store a guest",
    "400 no-store ",
    {|401 no-store {"error":"unknown user"}|},
    {|200 no-store ["Authenticated",{"id":"ada","role":"admin"}]|},
    "400 no-store ",
    "400 no-store ",
    anonymous,
    "404 - ",
  ]);
  compare("with guests only", [
    anonymous,
    "200 no-store a guest",
    "400 no-store ",
    "404 no-store ",
    "404 no-store ",
    "400 no-store ",
    "400 no-store ",
    anonymous,
    "404 - ",
  ]);
};

/* A page over TLS, on a wildcard route. */
let wildcard_over_tls = () => {
  let session = AuthSession.middleware();
  let app =
    Dream.router([
      Dream.scope("/", [session], AuthSession.routes(~sign_in=identify, ()) @ [
        Dream.get("/files/**", AuthSession.require((user, _) => Dream.respond(user.Auth.id))),
      ]),
    ]);
  let call = (~cookie=[], ~body="", method_, target) => {
    let request =
      Dream.request(~method_, ~target, ~headers=[("Host", host), ("Origin", "https://" ++ host)] @ cookie, body);
    Dream__server.Helpers.set_tls(request, true);
    Lwt_main.run(app(request));
  };
  let signed_in = call(~body="ada", `POST, "/auth/sign-in");
  let (name, attributes) = written(signed_in);
  Alcotest.(check(string))("the protected name", "__Host-resync.session", name);
  Alcotest.(check(bool))("is Secure", true, List.mem("secure", attributes));
  let pair = List.hd(String.split_on_char(';', List.hd(Dream.headers(signed_in, "Set-Cookie"))));
  Alcotest.(check(string))("signs in there too", "ada", body(call(~cookie=[("Cookie", pair)], `GET, "/files/a/b.txt")));
};

/* Realtime: the endpoint of the framework, with a private channel per user. */
module Adapter_stub = {
  type t = unit;
  let start = () => Lwt.return_unit;
  let stop = () => Lwt.return_unit;
  let subscribe = (_, ~channel as _, ~handler as _) => Lwt.return_unit;
  let unsubscribe = (_, ~channel as _) => Lwt.return_unit;
};
module Stream = Dream_pure.Stream;
module Message = Dream_pure.Message;

type realtime = {
  app: Dream.handler,
  broadcast: (string, string) => Lwt.t(unit),
  writers: ref(list(string)),
};
let realtime =
    (~lifetime=?, ~recheck=?, ~guests=?, ~guest_lifetime=?, ~between=inner => inner, ()) => {
  let writers = ref([]);
  let name = request => Option.value(Auth.id_of(AuthSession.state(request)), ~default="nobody");
  let endpoint =
    Middleware.create(
      ~adapter=Adapter.pack((module Adapter_stub), ()),
      ~resolve_subscription=(request, channel) =>
        Lwt.return(channel == "inbox:" ++ name(request) ? Some(channel) : None),
      ~load_snapshot=(_, channel) => Lwt.return("\"" ++ channel ++ "\""),
      ~handle_mutation_without_db=(_, request, ~action_id as _, ~mutation_name as _, _) => {
        writers := [name(request), ...writers^];
        Lwt.return(Mutation_result.Ack(Ok()));
      },
      (),
    );
  let session = AuthSession.middleware(~lifetime?, ~recheck?, ~guests?, ~guest_lifetime?, ());
  let app =
    Dream.router([
      Dream.scope("/", [session], AuthSession.routes(~sign_in=identify, ()) @ pages
        @ [
          Dream.scope("/", [between], [Middleware.route("/_events", endpoint)]),
          Dream.post("/close/:id", request =>
            Lwt.bind(AuthSession.sign_out_everywhere(request, ~user_id=Dream.param(request, "id")), () =>
              Dream.empty(`No_Content)
            )
          ),
        ]),
    ]);
  {app, broadcast: (channel, payload) => Middleware.broadcast(endpoint, channel, payload), writers};
};

let connect = (~headers=[], ~origin="http://app.test", tab, app) =>
  send(~headers=[("Upgrade", "websocket"), ...headers], ~origin=Some(origin), tab, app, `GET, "/_events");
let socket = (tab, app) =>
  switch (Message.get_websocket(connect(tab, app))) {
  | Some(socket) => socket
  | None => Alcotest.fail("no websocket")
  };
let within = promise =>
  Lwt.pick([promise, Lwt.bind(Lwt_unix.sleep(3.), () => Lwt.fail_with("nothing within 3 s"))]);
let receive = socket => within(Message.receive(fst(socket)));
let say = (socket, frame) => Message.send(fst(socket), frame);
let subscribe = (socket, channel) =>
  Lwt.bind(say(socket, {|{"type":"select","subscription":"|} ++ channel ++ {|"}|}), () => receive(socket));
/* The code the server closes with. Anything it sends before that is an
   error. */
let closing = socket => {
  let (closed, resolve) = Lwt.wait();
  let rec read = () =>
    Stream.read(
      fst(socket),
      ~data=(data, at, length, _, _) => {
        let text = Bigstringaf.substring(data, ~off=at, ~len=length);
        Lwt.wakeup_later_exn(resolve, Failure("a frame before the close: " ++ text));
      },
      ~flush=read,
      ~ping=(_, _, _) => read(),
      ~pong=(_, _, _) => read(),
      ~close=code => Lwt.wakeup_later(resolve, code),
      ~exn=Lwt.wakeup_later_exn(resolve),
    );
  read();
  within(closed);
};
let snapshot = channel =>
  Some({|{"type":"snapshot","channel":"|} ++ channel ++ {|","payload":"|} ++ channel ++ {|"}|});
let frame = Alcotest.(option(string));

let sockets_end_with_the_session = () => {
  let {app, broadcast, writers} = realtime();
  let tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let first = socket(tab, app) and second = socket(tab, app);
  let run = Lwt_main.run;
  Alcotest.check(frame, "ada reads her inbox", snapshot("inbox:ada"), run(subscribe(first, "inbox:ada")));
  Alcotest.check(frame, "in two tabs", snapshot("inbox:ada"), run(subscribe(second, "inbox:ada")));
  let write = {|{"type":"mutation","actionId":"7f5f3c1e-6d1f-4c4e-9b0a-1d2c3b4a5f60","action":{"kind":"post"}}|};
  run(say(first, write));
  ignore(run(receive(first)));
  Alcotest.(check(list(string)))("and writes", ["ada"], writers^);
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  /* The new user of this browser, before the old page notices anything. */
  ignore(send(~body="bob", tab, app, `POST, "/auth/sign-in"));
  run(Lwt.catch(() => say(first, String.map(c => c == '7' ? '8' : c, write)), _ => Lwt.return_unit));
  run(broadcast("inbox:ada", {|{"type":"custom","payload":"private"}|}));
  Alcotest.(check(int))("sign-out closes the socket", 4401, run(closing(first)));
  Alcotest.(check(int))("every one of them", 4401, run(closing(second)));
  run(Lwt_unix.sleep(0.05));
  Alcotest.(check(list(string)))("nothing is written as ada any more", ["ada"], writers^);
  let next = socket(tab, app);
  Alcotest.check(frame, "a new socket is bob's", snapshot("inbox:bob"), run(subscribe(next, "inbox:bob")));
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(int))("signing in as somebody else closes it too", 4401, run(closing(next)));
};

/* A message can arrive in pieces. When the socket closes before the last one,
   Dream hands over what there is as if it were all. */
let unfinished_message = () => {
  let {app, writers, _} = realtime();
  let tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let ws = socket(tab, app);
  let write = {|{"type":"mutation","actionId":"7f5f3c1e-6d1f-4c4e-9b0a-1d2c3b4a5f61","action":{"kind":"post"}}|};
  Lwt_main.run(Message.send(~end_of_message=`Continues, fst(ws), write));
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  Alcotest.(check(int))("the socket closes", 4401, Lwt_main.run(closing(ws)));
  Lwt_main.run(Lwt_unix.sleep(0.05));
  Alcotest.(check(list(string)))("and the write is dropped", [], writers^);
};

/* A middleware of the application signs in whoever opens the socket. */
let socket_of_a_sign_in = () => {
  let between = (inner, request) =>
    switch (AuthSession.user(request)) {
    | Some(_) => inner(request)
    | None => Lwt.bind(AuthSession.sign_in(request, _ => Lwt.return_ok(ada)), _ => inner(request))
    };
  let {app, _} = realtime(~between, ());
  let tab = browser();
  Alcotest.(check(int))("it closes at once", 4401, Lwt_main.run(closing(socket(tab, app))));
  let ws = socket(tab, app);
  Alcotest.check(frame, "the next one is hers", snapshot("inbox:ada"), Lwt_main.run(subscribe(ws, "inbox:ada")));
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  Alcotest.(check(int))("and ends with her session", 4401, Lwt_main.run(closing(ws)));
};

let sockets_end_everywhere = () => {
  let {app, _} = realtime();
  let phone = browser() and laptop = browser() and other = browser();
  ignore(send(~body="ada", phone, app, `POST, "/auth/sign-in"));
  ignore(send(~body="ada", laptop, app, `POST, "/auth/sign-in"));
  ignore(send(~body="bob", other, app, `POST, "/auth/sign-in"));
  let first = socket(phone, app) and second = socket(laptop, app) and bobs = socket(other, app);
  ignore(send(other, app, `POST, "/close/ada"));
  Alcotest.(check(int))("ada's phone", 4401, Lwt_main.run(closing(first)));
  Alcotest.(check(int))("and her laptop", 4401, Lwt_main.run(closing(second)));
  Alcotest.check(frame, "not bob's", snapshot("inbox:bob"), Lwt_main.run(subscribe(bobs, "inbox:bob")));
};

/* The session is there when the request arrives and gone when the socket
   opens, because a middleware of the application waits in between. */
let sign_out_while_a_socket_opens = () => {
  let (gate, go_on) = Lwt.wait();
  let {app, _} = realtime(~between=(inner, request) => Lwt.bind(gate, () => inner(request)), ());
  let tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let opening = app(request(~headers=[("Upgrade", "websocket")], tab, `GET, "/_events"));
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  Lwt.wakeup_later(go_on, ());
  switch (Message.get_websocket(Lwt_main.run(opening))) {
  | Some(ws) => Alcotest.(check(int))("it closes as soon as it is open", 4401, Lwt_main.run(closing(ws)))
  | None => Alcotest.fail("no websocket")
  };
};

let sockets_end_with_the_lifetime = () => {
  /* Checked at the end itself, long before the next regular check. */
  let {app, _} = realtime(~lifetime=1.2, ());
  let tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let ws = socket(tab, app);
  Alcotest.check(frame, "open", snapshot("inbox:ada"), Lwt_main.run(subscribe(ws, "inbox:ada")));
  Alcotest.(check(int))("closed at the end", 4401, Lwt_main.run(closing(ws)));
};

/* A middleware of the application waits before the socket opens. Meanwhile
   the lifetime runs out, or what was known about the session gets too old. */
let sockets_that_open_late = () => {
  let opens = (~lifetime=?, ~recheck=?, seconds) => {
    let between = (inner, request) => Lwt.bind(Lwt_unix.sleep(seconds), () => inner(request));
    let {app, _} = realtime(~lifetime?, ~recheck?, ~between, ());
    let tab = browser();
    ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
    let ws = socket(tab, app);
    let late = Lwt.map(() => 0, Lwt_unix.sleep(0.3));
    Lwt_main.run(Lwt.pick([closing(ws), late]));
  };
  Alcotest.(check(int))("after the end", 4401, opens(~lifetime=1.2, 1.5));
  Alcotest.(check(int))("later than the next check", 4401, opens(~recheck=0.4, 0.6));
  Alcotest.(check(int))("in time", 0, opens(~recheck=1.5, 0.2));
};

let sockets_of_other_sites = () => {
  let {app, _} = realtime();
  let tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  check_status("another site", 403, connect(~origin="http://evil.test", tab, app));
  check_status("a sibling subdomain", 403, connect(~origin="http://evil.app.test", tab, app));
  check_status(
    "whatever Origin claims",
    403,
    connect(~headers=[("Sec-Fetch-Site", "same-site")], tab, app),
  );
  Alcotest.(check(bool))("this site", true, Message.get_websocket(connect(tab, app)) != None);
  Alcotest.(check(bool))(
    "and anybody without a session",
    true,
    Message.get_websocket(connect(~origin="http://evil.test", browser(), app)) != None,
  );
  /* A refused subscription gets no answer, so ask for an open one after it. */
  let ws = socket(browser(), app);
  Lwt_main.run(say(ws, {|{"type":"select","subscription":"inbox:ada"}|}));
  Alcotest.check(frame, "who reads nothing private", snapshot("inbox:nobody"),
    Lwt_main.run(subscribe(ws, "inbox:nobody")));
};

/* Guests: visitors without an account whom the application remembers. Answers
   with the app, whose things went to whom, and a switch that makes the move
   fail. A request to /slow-keep waits for [gate]. */
let with_guests = (~guest_lifetime=?, ~secure=?, ~gate=Lwt.return_unit, ()) => {
  let moves = ref([]) and failing = ref(false);
  let move = (_request, guest: Auth.guest, user: Auth.user) =>
    if (failing^) {
      Lwt.fail_with("the database is away");
    } else {
      moves := [(guest.id, user.id), ...moves^];
      Lwt.return_unit;
    };
  let session = AuthSession.middleware(~guests=move, ~guest_lifetime?, ~secure?, ());
  let sign_in_as = (id, request) =>
    Lwt.bind(AuthSession.sign_in(request, _ => Lwt.return_ok({Auth.id: id, role: "member"})), _ =>
      Dream.respond("in")
    );
  let app =
    Dream.router([
      Dream.scope("/", [session], AuthSession.routes(~sign_in=identify, ()) @ pages @ [
        Dream.post("/keep", request =>
          Lwt.bind(AuthSession.continue_as_guest(request), id => Dream.respond(id))
        ),
        Dream.post("/slow-keep", request =>
          Lwt.bind(gate, () =>
            Lwt.bind(AuthSession.continue_as_guest(request), id => Dream.respond(id))
          )
        ),
        Dream.get("/things", AuthSession.require_guest_or_user((id, _) => Dream.respond(id))),
        Dream.get(
          "/shelf",
          AuthSession.require_guest_or_user(~redirect_to="/welcome", (id, _) => Dream.respond(id)),
        ),
        Dream.post("/as/:id", request => sign_in_as(Dream.param(request, "id"), request)),
      ]),
    ]);
  (app, moves, failing);
};
let guest_id = response =>
  switch (Auth.auth_state_of_json(json(response))) {
  | Auth.Guest({id}) => id
  | _ => Alcotest.fail("not a guest")
  };
let keep = (browser, app) => body(send(browser, app, `POST, "/keep"));
let things = (browser, app) => body(send(browser, app, `GET, "/things"));

let guests_are_optional = () => {
  let app = server() and tab = browser();
  let refused = send(tab, app, `POST, "/auth/guest");
  check_status("no route without them", 404, refused);
  check_not_stored("which no cache keeps", refused);
  tab.cookies = [("resync.session.guest", String.make(43, 'A'))];
  check_state("and no such cookie", Auth.Anonymous, send(tab, app, `GET, "/auth/session"));
  let direct = AuthSession.middleware((), request =>
    Lwt.bind(AuthSession.continue_as_guest(request), id => Dream.respond(id))
  );
  switch (send(browser(), direct, `POST, "/")) {
  | exception (Failure(_)) => ()
  | _ => Alcotest.fail("a guest of an application without guests")
  };
};

let becoming_a_guest = () => {
  let (app, _, _) = with_guests() and tab = browser();
  ignore(send(tab, app, `GET, "/auth/session"));
  check_status("strangers stay out", 401, send(tab, app, `GET, "/things"));
  Alcotest.(check(option(string)))(
    "or are sent elsewhere",
    Some("/welcome"),
    Dream.header(send(tab, app, `GET, "/shelf"), "Location"),
  );
  Alcotest.(check(int))("looking around makes nobody a guest", 0, List.length(tab.cookies));
  let response = send(tab, app, `POST, "/auth/guest");
  check_status("continue as a guest", 200, response);
  check_not_stored("no cache keeps the answer", response);
  let (name, attributes) = written(response);
  Alcotest.(check(string))("with a cookie of their own", "resync.session.guest", name);
  Alcotest.(check(list(string)))(
    "for 90 days",
    ["httponly", "max-age=7776000", "path=/", "samesite=lax"],
    attributes,
  );
  let id = guest_id(response);
  same_json("the wire format", {|["Guest",{"id":"|} ++ id ++ {|"}]|}, json(response));
  Alcotest.(check(string))("the same guest next time", id, guest_id(send(tab, app, `GET, "/auth/session")));
  Alcotest.(check(string))("whom a page for both lets in", id, things(tab, app));
  Alcotest.(check(string))("a guest is no user", "nobody", whoami(tab, app));
  check_status("and stays out of the pages for users", 401, send(tab, app, `GET, "/me"));
  check_status("whatever the role", 401, send(tab, app, `GET, "/admin"));
  Alcotest.(check(string))("continuing again changes nothing", id, keep(tab, app));
  let cookies = tab.cookies;
  let (_, again) = written(send(tab, app, `POST, "/auth/guest"));
  Alcotest.(check(bool))("not even the cookie", true, tab.cookies == cookies);
  Alcotest.(check(list(string)))("which starts its 90 days again", attributes, again);
  Alcotest.(check(bool))("another browser is another guest", true, keep(browser(), app) != id);
  let (app, _, _) = with_guests(~secure=true, ());
  let (name, attributes) =
    written(send(~origin=Some("https://app.test"), browser(), app, `POST, "/auth/guest"));
  Alcotest.(check(string))("over https", "__Host-resync.session.guest", name);
  Alcotest.(check(bool))("it is Secure", true, List.mem("secure", attributes));
};

let guest_signs_in = () => {
  let (app, moves, failing) = with_guests() and tab = browser();
  let guest = keep(tab, app);
  let copy = {cookies: tab.cookies};
  check_status("a refused sign-in", 401, send(~body="mallory", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(string))("leaves the guest", guest, things(tab, app));
  failing := true;
  switch (send(~body="ada", tab, app, `POST, "/auth/sign-in")) {
  | exception (Failure(message)) =>
    Alcotest.(check(string))("so does one whose move fails", "the database is away", message)
  | _ => Alcotest.fail("signed in without the guest's things")
  };
  Alcotest.(check(string))("with everything", guest, things(tab, app));
  failing := false;
  check_state("then it works", Auth.Authenticated(ada), send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  Alcotest.(check(list(pair(string, string))))("the things went to the user", [(guest, "ada")], moves^);
  Alcotest.(check(list(string)))("one cookie is left", ["resync.session"], List.map(fst, tab.cookies));
  Alcotest.(check(string))("who gets into both kinds of page", "ada", things(tab, app));
  check_state("a copy of the guest's cookie is nobody", Auth.Anonymous, send(copy, app, `GET, "/auth/session"));
};

let guest_and_user = () => {
  let (app, moves, _) = with_guests() and tab = browser();
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  let signed_in = tab.cookies;
  Alcotest.(check(string))("a user keeps things under her own id", "ada", keep(tab, app));
  Alcotest.(check(bool))("and gets no second cookie", true, tab.cookies == signed_in);
  /* The start of a guest was answered after the sign-in. */
  let late = browser();
  ignore(keep(late, app));
  tab.cookies = tab.cookies @ late.cookies;
  check_state("she stays signed in", Auth.Authenticated(ada), send(tab, app, `GET, "/auth/session"));
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  Alcotest.(check(int))("signing out leaves no cookie", 0, List.length(tab.cookies));
  check_state("and ends that guest", Auth.Anonymous, send(late, app, `GET, "/auth/session"));
  let id = keep(tab, app);
  let copy = {cookies: tab.cookies};
  check_state("a guest can leave too", Auth.Anonymous, send(tab, app, `POST, "/auth/sign-out"));
  check_state("for good", Auth.Anonymous, send(copy, app, `GET, "/auth/session"));
  Alcotest.(check(bool))("the next one is another guest", true, keep(tab, app) != id);
  Alcotest.(check(int))("nothing was moved", 0, List.length(moves^));
};

let guests_end = () => {
  let (app, _, _) = with_guests(~guest_lifetime=1.2, ()) and tab = browser();
  let id = keep(tab, app);
  let copy = {cookies: tab.cookies};
  let wait = () => Lwt_main.run(Lwt_unix.sleep(0.8));
  wait();
  Alcotest.(check(string))("continuing again", id, keep(copy, app));
  wait();
  Alcotest.(check(string))("makes it last longer", id, things(copy, app));
  wait();
  check_state("being used does not", Auth.Anonymous, send(copy, app, `GET, "/auth/session"));
  let refused = build =>
    switch (build()) {
    | exception (Invalid_argument(_)) => true
    | _ => false
    };
  Alcotest.(check(bool))("a lifetime has to be positive", true,
    refused(() => AuthSession.middleware(~guest_lifetime=0., ())));
};

let guest_requests_are_forgotten = () => {
  let (app, _, _) = with_guests() and tab = browser();
  let id = keep(tab, app);
  let kept = requests_kept(tab, app);
  Alcotest.(check(string))("the server still knows the guest", id, things(tab, app));
  Alcotest.(check(list(bool)))("but none of the requests", [false, false, false], kept);
};

/* The guest signs out while another request is on its way. */
let guest_left_meanwhile = () => {
  let (gate, go_on) = Lwt.wait();
  let (app, _, _) = with_guests(~gate, ()) and tab = browser();
  let id = keep(tab, app);
  let late = app(request(tab, `POST, "/slow-keep"));
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  Lwt.wakeup_later(go_on, ());
  let next = body(finish(tab, late));
  Alcotest.(check(bool))("it starts another guest", true, next != id);
  Alcotest.(check(string))("who is remembered", next, things(tab, app));
};

let guest_ids = () => {
  let (app, _, _) = with_guests() and tab = browser();
  let id = keep(browser(), app);
  let digits = String.sub(id, 6, String.length(id) - 6);
  Alcotest.(check(bool))(
    "guest- and 128 random bits",
    true,
    String.starts_with(~prefix="guest-", id)
    && String.length(digits) == 32
    && String.for_all(
         fun
         | '0' .. '9'
         | 'a' .. 'f' => true
         | _ => false,
         digits,
       ),
  );
  switch (send(tab, app, `POST, "/as/" ++ id)) {
  | exception (Failure(_)) => ()
  | _ => Alcotest.fail("a user with the id of a guest")
  };
  Alcotest.(check(int))("no user can have one", 0, List.length(tab.cookies));
  ignore(send(tab, app, `POST, "/as/guest-house"));
  Alcotest.(check(string))("a name that only begins like it is fine", "guest-house", whoami(tab, app));
  /* Where nobody is a guest there is nothing to mix up. */
  let plain = AuthSession.middleware((), request =>
    Lwt.bind(AuthSession.sign_in(request, _ => Lwt.return_ok({Auth.id: id, role: "member"})), _ =>
      Dream.respond(Option.fold(~none="nobody", ~some=user => user.Auth.id, AuthSession.user(request)))
    )
  );
  Alcotest.(check(string))("without guests any id will do", id, body(send(browser(), plain, `GET, "/")));
};

/* Continuing makes the session last longer, and the sockets that are open. */
let socket_of_a_guest_who_continues = () => {
  let {app, _} = realtime(~guests=(_, _, _) => Lwt.return_unit, ~guest_lifetime=1.2, ());
  let tab = browser() and run = Lwt_main.run;
  let id = guest_id(send(tab, app, `POST, "/auth/guest"));
  let ws = socket(tab, app);
  Alcotest.check(frame, "open", snapshot("inbox:" ++ id), run(subscribe(ws, "inbox:" ++ id)));
  let closed = closing(ws);
  run(Lwt_unix.sleep(0.8));
  ignore(send(tab, app, `POST, "/auth/guest"));
  run(Lwt_unix.sleep(0.7));
  Alcotest.(check(bool))("still open after the first end", true, Lwt.is_sleeping(closed));
  Alcotest.(check(int))("closed at the second", 4401, run(closed));
};

let sockets_of_guests = () => {
  let {app, broadcast, _} = realtime(~guests=(_, _, _) => Lwt.return_unit, ());
  let tab = browser() and run = Lwt_main.run;
  let id = guest_id(send(tab, app, `POST, "/auth/guest"));
  let ws = socket(tab, app);
  Alcotest.check(frame, "a guest has an inbox", snapshot("inbox:" ++ id), run(subscribe(ws, "inbox:" ++ id)));
  check_status("no other site can open it", 403, connect(~origin="http://evil.app.test", tab, app));
  ignore(send(~body="ada", tab, app, `POST, "/auth/sign-in"));
  run(broadcast("inbox:" ++ id, {|"private"|}));
  Alcotest.(check(int))("signing in closes the socket", 4401, run(closing(ws)));
  let ws = socket(tab, app);
  Alcotest.check(frame, "the next one is the user's", snapshot("inbox:ada"), run(subscribe(ws, "inbox:ada")));
  ignore(send(tab, app, `POST, "/auth/sign-out"));
  Alcotest.(check(int))("and ends with her session", 4401, run(closing(ws)));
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
  same("a guest", Auth.Guest({id: "guest-1"}));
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
      {|["Guest"]|},
      {|["Guest",{}]|},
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
          Alcotest.test_case("cookie attributes", `Quick, cookie_attributes),
          Alcotest.test_case("answers out of order", `Quick, answers_out_of_order),
          Alcotest.test_case("requests are forgotten", `Quick, requests_are_forgotten),
          Alcotest.test_case("tokens", `Quick, tokens),
          Alcotest.test_case("sessions end", `Quick, sessions_end),
          Alcotest.test_case("sign out everywhere", `Quick, everywhere),
          Alcotest.test_case("overtaken sign-in", `Quick, overtaken_sign_in),
          Alcotest.test_case("guards", `Quick, guards),
          Alcotest.test_case("paths and names", `Quick, paths_and_names),
          Alcotest.test_case("middleware alone", `Quick, middleware_alone),
          Alcotest.test_case("in a route tree", `Quick, in_a_route_tree),
          Alcotest.test_case("in a tree or a list", `Quick, in_a_tree_or_a_list),
          Alcotest.test_case("wildcard route over TLS", `Quick, wildcard_over_tls),
        ],
      ),
      (
        "realtime",
        [
          Alcotest.test_case("sockets end with the session", `Quick, sockets_end_with_the_session),
          Alcotest.test_case("sockets end everywhere", `Quick, sockets_end_everywhere),
          Alcotest.test_case("a message cut short", `Quick, unfinished_message),
          Alcotest.test_case("the socket of a sign-in", `Quick, socket_of_a_sign_in),
          Alcotest.test_case("sign-out while a socket opens", `Quick, sign_out_while_a_socket_opens),
          Alcotest.test_case("sockets end with the lifetime", `Quick, sockets_end_with_the_lifetime),
          Alcotest.test_case("sockets that open late", `Quick, sockets_that_open_late),
          Alcotest.test_case("sockets of other sites", `Quick, sockets_of_other_sites),
        ],
      ),
      (
        "guests",
        [
          Alcotest.test_case("optional", `Quick, guests_are_optional),
          Alcotest.test_case("becoming a guest", `Quick, becoming_a_guest),
          Alcotest.test_case("a guest signs in", `Quick, guest_signs_in),
          Alcotest.test_case("a guest and a user", `Quick, guest_and_user),
          Alcotest.test_case("guests end", `Quick, guests_end),
          Alcotest.test_case("ids", `Quick, guest_ids),
          Alcotest.test_case("requests are forgotten", `Quick, guest_requests_are_forgotten),
          Alcotest.test_case("a guest who left meanwhile", `Quick, guest_left_meanwhile),
          Alcotest.test_case("sockets", `Quick, sockets_of_guests),
          Alcotest.test_case("the socket of a guest who continues", `Quick, socket_of_a_guest_who_continues),
        ],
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
