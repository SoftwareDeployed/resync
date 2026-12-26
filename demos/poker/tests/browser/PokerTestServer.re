open Js.Promise;

let port = 9865;
let baseUrl = "http://127.0.0.1:" ++ string_of_int(port);
let (let*) = (promise, f) => then_(f, promise);

type listener;
[@mel.module "node:net"] external createServer: unit => listener = "createServer";
[@mel.send] external listen: (listener, int, string, unit => unit) => unit = "listen";
[@mel.send] external close: (listener, unit => unit) => unit = "close";
[@mel.send] external once: ('a, string, unit => unit) => unit = "once";

/* Bind first: an unrelated HTTP responder must not satisfy readiness. */
let requireFreePort = () => make((~resolve, ~reject) => {
  let probe = createServer();
  once(probe, "error", () => reject(. Failure("Poker loopback port 9865 unavailable")));
  let unitValue = ();
  listen(probe, port, "127.0.0.1", () => close(probe, () => resolve(. unitValue)));
});

type child = {process: TestServer.childProcess, mutable exited: bool};
let signal = (server, name) =>
  if (server.exited || !TestServer.kill(server.process, name)) {
    failwith("Poker server unavailable for " ++ name);
  };
let pause = server => signal(server, "SIGSTOP");
let resume = server => signal(server, "SIGCONT");
let stop = server => {
  let rec wait = (attempts, force) =>
    if (server.exited) {
      resolve();
    } else if (attempts > 0) {
      let* () = TestServer.sleep(50);
      wait(attempts - 1, force);
    } else if (!force) {
      ignore(TestServer.kill(server.process, "SIGKILL"));
      wait(40, true);
    } else {
      reject(Failure("Poker server failed to exit"));
    };
  if (server.exited) {
    reject(Failure("Poker server exited early"));
  } else {
    ignore(TestServer.kill(server.process, "SIGCONT"));
    ignore(TestServer.kill(server.process, "SIGTERM"));
    wait(40, false);
  };
};

/* Accept a single absolute Unix socket directory, never a network host,
   service or additional libpq options. Use a disposable DB only. */
let database = () => {
  let pattern = Js.Re.fromString("^postgres(ql)?://[a-zA-Z0-9_]+@/[a-zA-Z0-9_]+[?]host=/[a-zA-Z0-9_./-]+$");
  switch (Js.Dict.get(TestServer.env, "POKER_TEST_DB_URL")) {
  | None => None
  | Some(url) when pattern->Js.Re.test(~str=url) => Some(url)
  | _ => failwith("Expected postgresql://user@/database?host=/absolute/socket/directory")
  };
};

let start = (~mount=?, ~transport=?, database) => {
  let root = "./_build_browser_tests/default/demos/poker/";
  let options = TestServer.makeSpawnOptions(~cwd=TestServer.cwd(), ~stdio="inherit", ());
  TestServer.execFileSync("dune", [|
    "build", "-j", "2", "--build-dir", "_build_browser_tests",
    "demos/poker/ui/src/.build_stamp", "demos/poker/server/src/server.exe",
  |], options);
  /* env -i also drops inherited model keys, DB_URL and PG overrides. */
  let args = [|
    "-i", "SERVER_INTERFACE=127.0.0.1", "POKER_SERVER_PORT=" ++ string_of_int(port),
    "POKER_DOC_ROOT=" ++ root ++ "ui/src",
  |];
  let args = switch (mount) {
  | Some(path) => args->Js.Array.concat(~other=[|"RESYNC_BASE_PATH=" ++ path|])
  | None => args
  };
  let args = switch (transport) {
  | Some(value) => args->Js.Array.concat(~other=[|"POKER_TRANSPORT=" ++ value|])
  | None => args
  };
  let args = switch (database) {
  | Some(url) => args->Js.Array.concat(~other=[|"DB_URL=" ++ url|])
  | None => args
  };
  let* () = requireFreePort();
  let process = TestServer.spawn("env", args->Js.Array.concat(~other=[|root ++ "server/src/server.exe"|]), options);
  let server = {process, exited: false};
  once(process, "error", () => server.exited = true);
  once(process, "exit", () => server.exited = true);
  let rec wait = attempts =>
    if (server.exited) {
      reject(Failure("Poker server exited before readiness"));
    } else if (attempts == 0) {
      let* () = stop(server);
      reject(Failure("Poker test server did not start"));
    } else {
      let* ok = TestServer.fetchUrl(baseUrl)
        |> then_(response => resolve(TestServer.responseOk(response)))
        |> catch(_ => resolve(false));
      if (ok && !server.exited) {resolve(server)} else {
        let* () = TestServer.sleep(200);
        wait(attempts - 1);
      };
    };
  wait(100);
};
