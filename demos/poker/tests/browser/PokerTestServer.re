open Js.Promise;

let baseUrl = "http://127.0.0.1:9865";
let (let*) = (promise, f) => then_(f, promise);

let signal = (server: TestServer.t, name) => ignore(TestServer.kill(server.process, name));
let pause = server => signal(server, "SIGSTOP");
let resume = server => signal(server, "SIGCONT");
let stop = server => {
  resume(server);
  TestServer.stop(server);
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

let start = database => {
  let root = "./_build_browser_tests/default/demos/poker/";
  let options = TestServer.makeSpawnOptions(~cwd=TestServer.cwd(), ~stdio="inherit", ());
  TestServer.execFileSync("dune", [|
    "build", "-j", "2", "--build-dir", "_build_browser_tests",
    "demos/poker/ui/src/.build_stamp", "demos/poker/server/src/server.exe",
  |], options);
  /* env -i also drops inherited model keys, DB_URL and PG overrides. */
  let args = [|
    "-i", "SERVER_INTERFACE=127.0.0.1", "POKER_SERVER_PORT=9865",
    "POKER_DOC_ROOT=" ++ root ++ "ui/src",
  |];
  let args = switch (database) {
  | Some(url) => args->Js.Array.concat(~other=[|"DB_URL=" ++ url|])
  | None => args
  };
  let process = TestServer.spawn("env", args->Js.Array.concat(~other=[|root ++ "server/src/server.exe"|]), options);
  let server: TestServer.t = {baseUrl, process};
  let rec wait = attempts =>
    if (attempts == 0) {
      let* () = stop(server);
      reject(Failure("Poker test server did not start"));
    } else {
      let* ok = TestServer.fetchUrl(baseUrl)
        |> then_(response => resolve(TestServer.responseOk(response)))
        |> catch(_ => resolve(false));
      if (ok) {resolve(server)} else {
        let* () = TestServer.sleep(200);
        wait(attempts - 1);
      };
    };
  wait(100);
};
