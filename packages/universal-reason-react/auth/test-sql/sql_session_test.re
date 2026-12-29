/* Opt-in: the SQL session store against a real PostgreSQL.

   AUTH_TEST_DB_URL names a database on localhost. The test creates Dream's
   dream_session table when it is missing and deletes the session rows it made.
   The runtest alias does not build a database into the picture:

     AUTH_TEST_DB_URL=postgresql://user:password@localhost:5432/db \
       dune exec packages/universal-reason-react/auth/test-sql/sql_session_test.exe */

let host = "app.test";

let create_table =
  Caqti_request.Infix.(Caqti_type.unit ->. Caqti_type.unit)(
    "CREATE TABLE IF NOT EXISTS dream_session (id TEXT PRIMARY KEY, label TEXT NOT NULL, "
    ++ "expires_at DOUBLE PRECISION NOT NULL, payload TEXT NOT NULL)",
  );

let delete_session =
  Caqti_request.Infix.(Caqti_type.string ->. Caqti_type.unit)(
    "DELETE FROM dream_session WHERE id = ?",
  );

/* Rows with this id, and of those the ones that hold a signed-in user. */
let rows_of_session =
  Caqti_request.Infix.(Caqti_type.string ->! Caqti_type.(t2(int, int)))(
    "SELECT count(*)::int, count(*) FILTER (WHERE payload LIKE '%Authenticated%')::int "
    ++ "FROM dream_session WHERE id = ?",
  );

/* PostgreSQL's REAL has 24 bits: at today's dates it keeps time in steps of
   128 seconds, so a session would end up to a minute early or late. */
let expiry_type =
  Caqti_request.Infix.(Caqti_type.unit ->! Caqti_type.string)(
    "SELECT data_type FROM information_schema.columns "
    ++ "WHERE table_name = 'dream_session' AND column_name = 'expires_at'",
  );

let checks = ref(0);

let check = (label, expected, actual) =>
  if (expected == actual) {
    incr(checks);
  } else {
    failwith(Printf.sprintf("%s: expected %s, got %s", label, expected, actual));
  };

let ada: Auth.user = {id: "ada", role: "admin"};

let identify = request =>
  Lwt.map(name => name == "ada" ? Ok(ada) : Error("unknown user"), Dream.body(request));

/* What [Server_builder.run] serves, under its own pool: each call is a server
   process of its own as far as sessions go. */
let server = url =>
  Dream.sql_pool(
    url,
    Server_builder.make(~doc_root=".", ())
    |> AuthSession.with_sessions(~store=AuthSession.Sql)
    |> Server_builder.with_routes(
         AuthSession.routes(~sign_in=identify, ())
         /* The id of the row behind the request's cookie. */
         @ [Dream.get("/id", request => Dream.respond(Dream.session_id(request)))],
       )
    |> Server_builder.handler,
  );

/* Queries of the test itself, outside the session middleware. */
let database = (url, query) => {
  let outcome = ref(None);
  let app =
    Dream.sql_pool(url, request =>
      Lwt.bind(Dream.sql(request, query), result => {
        outcome := Some(result);
        Dream.respond("");
      })
    );
  ignore(Lwt_main.run(app(Dream.request(""))));
  switch (outcome^) {
  | Some(Ok(value)) => value
  | Some(Error(error)) => failwith(Caqti_error.show(error))
  | None => failwith("the query did not run")
  };
};

type browser = {mutable cookie: option(string)};

let send = (~body="", browser, app, method_, target) => {
  let cookie =
    switch (browser.cookie) {
    | Some(value) => [("Cookie", "dream.session=" ++ value)]
    | None => []
    };
  let headers = [("Host", host), ("Origin", "http://" ++ host)] @ cookie;
  let response = Lwt_main.run(app(Dream.request(~method_, ~target, ~headers, body)));
  List.iter(
    header =>
      switch (String.split_on_char(';', header)) {
      | [pair, ..._] when String.starts_with(~prefix="dream.session=", pair) =>
        browser.cookie = Some(String.sub(pair, 14, String.length(pair) - 14))
      | _ => ()
      },
    Dream.headers(response, "Set-Cookie"),
  );
  Lwt_main.run(Dream.body(response));
};

let () = {
  let url =
    switch (Sys.getenv_opt("AUTH_TEST_DB_URL")) {
    | Some(url) => url
    | None => failwith("AUTH_TEST_DB_URL is not set")
    };
  switch (Uri.host(Uri.of_string(url))) {
  | Some("localhost" | "127.0.0.1" | "::1") => ()
  | _ => failwith("AUTH_TEST_DB_URL must name a database on localhost")
  };
  database(url, (module Db: Caqti_lwt.CONNECTION) => Db.exec(create_table, ()));

  check(
    "the expiry column keeps seconds",
    "double precision",
    database(url, (module Db: Caqti_lwt.CONNECTION) => Db.find(expiry_type, ())),
  );

  let first = server(url);
  let tab = {cookie: None};
  let made = ref([]);
  let id = (browser, app) => {
    let id = send(browser, app, `GET, "/id");
    made := [id, ...made^];
    id;
  };
  let rows = id =>
    database(url, (module Db: Caqti_lwt.CONNECTION) => Db.find(rows_of_session, id));
  let show = ((all, signed_in)) => Printf.sprintf("%d row, %d signed in", all, signed_in);

  check("a new visitor", {|["Anonymous"]|}, send(tab, first, `GET, "/auth/session"));
  let before = id(tab, first);
  check("a visit is one row", "1 row, 0 signed in", show(rows(before)));
  check(
    "sign-in",
    {|["Authenticated",{"id":"ada","role":"admin"}]|},
    send(~body="ada", tab, first, `POST, "/auth/sign-in"),
  );
  let session = id(tab, first);
  check("sign-in starts a new session", "true", string_of_bool(session != before));
  check("the new session is a signed-in row", "1 row, 1 signed in", show(rows(session)));
  check("the old session is gone", "0 row, 0 signed in", show(rows(before)));

  /* A second server shares nothing with the first but the database. */
  let second = server(url);
  check(
    "another server reads the session",
    {|["Authenticated",{"id":"ada","role":"admin"}]|},
    send(tab, second, `GET, "/auth/session"),
  );
  check("under the same id", session, id(tab, second));
  let stranger = {cookie: None};
  check("another browser", {|["Anonymous"]|}, send(stranger, second, `GET, "/auth/session"));
  ignore(id(stranger, second));

  check("sign-out", {|["Anonymous"]|}, send(tab, second, `POST, "/auth/sign-out"));
  check("the first server agrees", {|["Anonymous"]|}, send(tab, first, `GET, "/auth/session"));
  check("the signed-in row is gone", "0 row, 0 signed in", show(rows(session)));
  ignore(id(tab, first));

  List.iter(
    id => database(url, (module Db: Caqti_lwt.CONNECTION) => Db.exec(delete_session, id)),
    List.sort_uniq(compare, made^),
  );
  Printf.printf("sql session store: %d checks passed\n", checks^);
};
