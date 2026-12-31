/* AuthClient against a real server over HTTP. Node keeps no cookies and
   sends no Origin, so the tests pass both by hand; a browser does it itself. */
module P = Js.Promise;
let (let*) = (promise, fn) => P.then_(fn, promise);

[@mel.module "node:test"] external test: (string, unit => P.t(unit)) => unit = "test";
[@mel.module "node:test"] external before: (unit => P.t(unit)) => unit = "before";
[@mel.module "node:test"] external after: (unit => unit) => unit = "after";
[@mel.module "node:assert/strict"] external equal: ('a, 'a) => unit = "deepStrictEqual";
[@mel.module "node:timers/promises"] external sleep: int => P.t(unit) = "setTimeout";

type child;
[@mel.module "node:child_process"]
external spawn: (string, array(string), {. "env": Js.Dict.t(string)}) => child = "spawn";
[@mel.send] external kill: child => bool = "kill";
[@mel.scope "process"] external env: Js.Dict.t(string) = "env";
[@mel.scope "process"] external pid: int = "pid";

type listener;
[@mel.module "node:net"] external createServer: unit => listener = "createServer";
[@mel.send] external listen: (listener, int, string, unit => unit) => unit = "listen";
[@mel.send] external on: (listener, string, 'event => unit) => unit = "on";
[@mel.send] external close: (listener, unit => unit) => unit = "close";
type connection;
[@mel.send] external hang_up_after: (connection, int, unit => unit) => unit = "setTimeout";
[@mel.send] external destroy: connection => unit = "destroy";

type response;
type headers;
[@mel.get] external status: response => int = "status";
[@mel.get] external headers: response => headers = "headers";
[@mel.send] external getSetCookie: headers => array(string) = "getSetCookie";
external fetch: string => P.t(response) = "fetch";
external post:
  (
    string,
    {
      .
      "method": string,
      "headers": Js.Dict.t(string),
      "body": string,
    }
  ) =>
  P.t(response) =
  "fetch";

/* A port for the test server: below the range the system hands out for
   outgoing connections, and one that nothing listens on. Another service on
   the machine may hold any of them, so each candidate is tried first. */
let rec free_port = (candidate, attempts) =>
  P.make((~resolve, ~reject as _) => {
    let probe = createServer();
    on(probe, "error", _ => resolve(. None));
    listen(probe, candidate, "127.0.0.1", () => close(probe, () => resolve(. Some(candidate))));
  })
  |> P.then_(found =>
       switch (found) {
       | Some(port) => P.resolve(port)
       | None when attempts > 0 =>
         free_port(20000 + (candidate - 20000 + 1) mod 10000, attempts - 1)
       | None => P.reject(Failure("no free port for the test server"))
       }
     );

/* Set by [before]; the tests read them when they run. */
let site = ref("");
let path = () => site^ ++ "/auth";
/* What a browser adds to a request from a page of this site. */
let own = () => [("Origin", site^)];

let ada: Auth.user = {id: "ada", role: "admin"};
let server = ref(None);

let rec ready = attempts =>
  fetch(site^ ++ "/readyz")
  |> P.then_(response => P.resolve(status(response) == 200))
  |> P.catch(_ => P.resolve(false))
  |> P.then_(up =>
       if (up) {
         P.resolve();
       } else if (attempts == 0) {
         P.reject(Failure("the test server did not start"));
       } else {
         let* () = sleep(50);
         ready(attempts - 1);
       }
     );

let () = {
  before(() => {
    let* port = free_port(20000 + pid mod 10000, 50);
    site := "http://127.0.0.1:" ++ string_of_int(port);
    let settings = Js.Dict.fromArray(Js.Dict.entries(env));
    Js.Dict.set(settings, "SERVER_PORT", string_of_int(port));
    Js.Dict.set(settings, "SERVER_INTERFACE", "127.0.0.1");
    server := Some(spawn(Js.Dict.unsafeGet(env, "AUTH_TEST_SERVER"), [||], {"env": settings}));
    ready(100);
  });
  after(() => Option.iter(child => ignore(kill(child)), server^));

  test("a new visitor is anonymous", () => {
    let auth = Auth.make();
    let* answer = AuthClient.refresh(~path=path(), auth);
    equal(answer, Ok(Auth.Anonymous));
    equal(Auth.state(auth), Auth.Anonymous);
    P.resolve();
  });

  test("signing in answers with the user and updates the holder", () => {
    let auth = Auth.make();
    let* answer = AuthClient.sign_in(~path=path(), ~headers=own(), ~body="ada", auth);
    equal(answer, Ok(Auth.Authenticated(ada)));
    equal(Auth.user(auth), Some(ada));
    equal(Auth.has_role(auth, "admin"), true);
    P.resolve();
  });

  test("a refused sign-in gives the server's message and changes nothing", () => {
    let auth = Auth.make(~initial=Auth.Authenticated(ada), ());
    let* answer = AuthClient.sign_in(~path=path(), ~headers=own(), ~body="mallory", auth);
    equal(answer, Error("unknown user"));
    equal(Auth.user(auth), Some(ada));
    P.resolve();
  });

  test("a request that does not come from the site is an error, not a rejection", () => {
    let auth = Auth.make();
    let* missing = AuthClient.sign_in(~path=path(), ~body="ada", auth);
    equal(missing, Error("HTTP 400"));
    let* foreign =
      AuthClient.sign_in(~path=path(), ~headers=[("Origin", "http://evil.test")], ~body="ada", auth);
    equal(foreign, Error("HTTP 400"));
    equal(Auth.state(auth), Auth.Anonymous);
    P.resolve();
  });

  test("refresh reads the session that a cookie names", () => {
    /* Sign in with a plain request to get the cookie a browser would keep. */
    let* response =
      post(
        path() ++ "/sign-in",
        {"method": "POST", "headers": Js.Dict.fromList(own()), "body": "ada"},
      );
    equal(status(response), 200);
    let cookie =
      Js.String.split(~sep=";", getSetCookie(headers(response))[0])[0];
    let auth = Auth.make();
    let* answer = AuthClient.refresh(~path=path(), ~headers=[("Cookie", cookie)], auth);
    equal(answer, Ok(Auth.Authenticated(ada)));
    let* answer =
      AuthClient.sign_out(~path=path(), ~headers=[("Cookie", cookie), ...own()], auth);
    equal(answer, Ok(Auth.Anonymous));
    equal(Auth.state(auth), Auth.Anonymous);
    let* answer = AuthClient.refresh(~path=path(), ~headers=[("Cookie", cookie)], auth);
    equal(answer, Ok(Auth.Anonymous));
    P.resolve();
  });

  test("calls on one holder run in the order they were made", () => {
    /* The sign-in answers late. Sent at once, the sign-out would be answered
       first, and the late answer would leave the holder signed in. */
    let auth = Auth.make();
    let slow = AuthClient.sign_in(~path=path(), ~headers=own(), ~body="slow ada", auth);
    let quick = AuthClient.sign_out(~path=path(), ~headers=own(), auth);
    let* first = slow;
    equal(first, Ok(Auth.Authenticated(ada)));
    let* second = quick;
    equal(second, Ok(Auth.Anonymous));
    equal(Auth.state(auth), Auth.Anonymous);
    P.resolve();
  });

  test("a call that fails does not hold up the next one", () => {
    let auth = Auth.make();
    let failing = AuthClient.refresh(~path="http://127.0.0.1:1/auth", auth);
    let next = AuthClient.sign_in(~path=path(), ~headers=own(), ~body="ada", auth);
    let* first = failing;
    switch (first) {
    | Error(_) => ()
    | Ok(_) => equal("an error", "an answer")
    };
    let* second = next;
    equal(second, Ok(Auth.Authenticated(ada)));
    P.resolve();
  });

  test("a call that nobody answers does not hold up the sign-out behind it", () => {
    let auth = Auth.make(~initial=Auth.Authenticated(ada), ());
    /* Takes connections and never says a word. It hangs up after 5 s, so that
       this test ends even when the time limit does not work. */
    let silent = createServer();
    on(silent, "connection", connection => hang_up_after(connection, 5000, () => destroy(connection)));
    let* port = free_port(20000 + (pid + 5000) mod 10000, 50);
    let* _ =
      P.make((~resolve, ~reject as _) =>
        listen(silent, port, "127.0.0.1", () => resolve(. port))
      );
    let stuck =
      AuthClient.refresh(~path="http://127.0.0.1:" ++ string_of_int(port) ++ "/auth", ~timeout=300, auth);
    let leaving = AuthClient.sign_out(~path=path(), ~headers=own(), auth);
    let* first = stuck;
    let* second = leaving;
    close(silent, () => ());
    switch (first) {
    | Error(message) => equal(Js.String.includes(~search="TimeoutError", message), true)
    | Ok(_) => equal("an error", "an answer")
    };
    equal(second, Ok(Auth.Anonymous));
    equal(Auth.state(auth), Auth.Anonymous);
    P.resolve();
  });

  test("a guest is remembered, but not signed in", () => {
    let auth = Auth.make();
    let* answer = AuthClient.continue_as_guest(~path=path(), ~headers=own(), auth);
    equal(Result.is_ok(answer), true);
    equal(Auth.guest(auth) != None, true);
    equal(Auth.is_authenticated(auth), false);
    let* answer = AuthClient.sign_in(~path=path(), ~headers=own(), ~body="ada", auth);
    equal(answer, Ok(Auth.Authenticated(ada)));
    equal(Auth.guest(auth), None);
    P.resolve();
  });

  test("two holders do not wait for each other", () => {
    let waiting = Auth.make() and other = Auth.make();
    let slow = AuthClient.sign_in(~path=path(), ~headers=own(), ~body="slow ada", waiting);
    let* answer = AuthClient.refresh(~path=path(), other);
    equal(answer, Ok(Auth.Anonymous));
    /* The other holder was answered while the slow call was still out. */
    equal(Auth.state(waiting), Auth.Anonymous);
    let* _ = slow;
    equal(Auth.user(waiting), Some(ada));
    P.resolve();
  });

  test("a server that cannot be reached is an error with a message", () => {
    let auth = Auth.make(~initial=Auth.Authenticated(ada), ());
    let* answer = AuthClient.refresh(~path="http://127.0.0.1:1/auth", auth);
    switch (answer) {
    | Error(message) => equal(message != "", true)
    | Ok(_) => equal("an error", "an answer")
    };
    equal(Auth.user(auth), Some(ada));
    P.resolve();
  });
};
