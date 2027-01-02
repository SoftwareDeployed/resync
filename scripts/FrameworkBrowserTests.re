/* Runs the browser tests of the framework, one after another. Some of them look at the
   todo demo, so its server runs meanwhile. */
open TestServer;
module P = Js.Promise;

let built = "./_build_browser_tests/default/";
let tests = [|
  ("packages/universal-reason-react/router/test-browser/", "RouterBrowserTest"),
  ("packages/universal-reason-react/store/test-browser/", "StoreBrowserTest"),
  ("packages/universal-reason-react/components/test-browser/", "ComponentsBrowserTest"),
  ("packages/universal-reason-react/lucide-icons/test-browser/", "LucideIconsBrowserTest"),
  ("packages/universal-reason-react/sonner/test-browser/", "SonnerBrowserTest"),
  ("packages/universal-reason-react/intl/test-browser/", "IntlBrowserTest"),
  ("demos/todo/tests/browser/", "TodoBrowserTest"),
|];

let options = makeSpawnOptions(~cwd=cwd(), ~stdio="inherit", ());
let passes = ((folder, name)) =>
  try({
    let test = built ++ folder ++ "dist/" ++ folder ++ name ++ ".mjs";
    execFileSync("node", [|test|], options);
    true;
  }) {
  | _ => false
  };

let server = {
  baseUrl: "http://127.0.0.1:8080/",
  process:
    spawn(
      "env",
      [|
        "TODO_DOC_ROOT=" ++ built ++ "demos/todo/ui/src",
        "SERVER_INTERFACE=127.0.0.1",
        built ++ "demos/todo/server/src/server.exe",
      |],
      options,
    ),
};
let finish = failed => {
  failed->Js.Array.forEach(~f=name => Js.Console.error("Failed: " ++ name));
  stop(server)
  |> P.then_(() => {
       BrowserTestUtils.exitProcess(failed == [||] ? 0 : 1);
       P.resolve();
     });
};

waitForReady(~url=server.baseUrl, ~attempts=50, ())
|> P.then_(() => {
     let failed = tests->Js.Array.filter(~f=test => !passes(test));
     finish(failed->Js.Array.map(~f=snd));
   })
|> P.catch(_ => finish([|"the server of the todo demo"|]))
|> ignore;
