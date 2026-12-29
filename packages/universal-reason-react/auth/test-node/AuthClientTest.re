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

/* Below the range the system hands out for outgoing connections. */
let port = 20000 + pid mod 10000;
let site = "http://127.0.0.1:" ++ string_of_int(port);
let path = site ++ "/auth";
/* What a browser adds to a request from a page of this site. */
let own = [("Origin", site)];

let ada: Auth.user = {id: "ada", role: "admin"};
let server = ref(None);

let rec ready = attempts =>
  fetch(site ++ "/readyz")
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
    let settings = Js.Dict.fromArray(Js.Dict.entries(env));
    Js.Dict.set(settings, "SERVER_PORT", string_of_int(port));
    Js.Dict.set(settings, "SERVER_INTERFACE", "127.0.0.1");
    server := Some(spawn(Js.Dict.unsafeGet(env, "AUTH_TEST_SERVER"), [||], {"env": settings}));
    ready(100);
  });
  after(() => Option.iter(child => ignore(kill(child)), server^));

  test("a new visitor is anonymous", () => {
    let auth = Auth.make();
    let* answer = AuthClient.refresh(~path, auth);
    equal(answer, Ok(Auth.Anonymous));
    equal(Auth.state(auth), Auth.Anonymous);
    P.resolve();
  });

  test("signing in answers with the user and updates the holder", () => {
    let auth = Auth.make();
    let* answer = AuthClient.sign_in(~path, ~headers=own, ~body="ada", auth);
    equal(answer, Ok(Auth.Authenticated(ada)));
    equal(Auth.user(auth), Some(ada));
    equal(Auth.has_role(auth, "admin"), true);
    P.resolve();
  });

  test("a refused sign-in gives the server's message and changes nothing", () => {
    let auth = Auth.make(~initial=Auth.Authenticated(ada), ());
    let* answer = AuthClient.sign_in(~path, ~headers=own, ~body="mallory", auth);
    equal(answer, Error("unknown user"));
    equal(Auth.user(auth), Some(ada));
    P.resolve();
  });

  test("a request that does not come from the site is an error, not a rejection", () => {
    let auth = Auth.make();
    let* missing = AuthClient.sign_in(~path, ~body="ada", auth);
    equal(missing, Error("HTTP 400"));
    let* foreign =
      AuthClient.sign_in(~path, ~headers=[("Origin", "http://evil.test")], ~body="ada", auth);
    equal(foreign, Error("HTTP 400"));
    equal(Auth.state(auth), Auth.Anonymous);
    P.resolve();
  });

  test("refresh reads the session that a cookie names", () => {
    /* Sign in with a plain request to get the cookie a browser would keep. */
    let* response =
      post(
        path ++ "/sign-in",
        {"method": "POST", "headers": Js.Dict.fromList(own), "body": "ada"},
      );
    equal(status(response), 200);
    let cookie =
      Js.String.split(~sep=";", getSetCookie(headers(response))[0])[0];
    let auth = Auth.make();
    let* answer = AuthClient.refresh(~path, ~headers=[("Cookie", cookie)], auth);
    equal(answer, Ok(Auth.Authenticated(ada)));
    let* answer =
      AuthClient.sign_out(~path, ~headers=[("Cookie", cookie), ...own], auth);
    equal(answer, Ok(Auth.Anonymous));
    equal(Auth.state(auth), Auth.Anonymous);
    let* answer = AuthClient.refresh(~path, ~headers=[("Cookie", cookie)], auth);
    equal(answer, Ok(Auth.Anonymous));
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
