let defaultPort = 9998;

let baseUrl = "http://127.0.0.1:" ++ Js.Int.toString(defaultPort);

/* The suite drops tables and deletes every thread of the local visitor, so
   it never uses DB_URL, which may name a database someone wants to keep.
   Name a disposable database in LLM_CHAT_TEST_DB_URL; without it the suite
   uses the compose database. Its server and its own SQL use the same one. */
let dbUrl =
  switch (Js.Dict.get(TestServer.env, "LLM_CHAT_TEST_DB_URL")) {
  | Some(url) => url
  | None => "postgres://executor:executor-password@localhost:5432/executor_db"
  };

let start = () =>
  TestServer.buildAndStart(
    ~buildArgs=[|
      "build",
      "--build-dir",
      "_build_browser_tests",
      "demos/llm-chat/ui/src/.build_stamp",
      "demos/llm-chat/server/src/server.exe",
    |],
      ~spawnArgs=[|
        "LLM_CHAT_DOC_ROOT=./_build_browser_tests/default/demos/llm-chat/ui/src",
         "SERVER_PORT=" ++ Js.Int.toString(defaultPort),
        "SERVER_INTERFACE=127.0.0.1",
        "DB_URL=" ++ dbUrl,
        "./_build_browser_tests/default/demos/llm-chat/server/src/server.exe",
      |],
    ~baseUrl,
    ~timeoutLabel="llm-chat browser test server",
    (),
  );

let stop = TestServer.stop;
