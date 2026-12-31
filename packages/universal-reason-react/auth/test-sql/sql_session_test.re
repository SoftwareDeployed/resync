/* Opt-in: the SQL session store against a real PostgreSQL. Run it from the
   repository root:

     AUTH_TEST_DB_URL=postgresql://user:password@localhost:5432/db \
       dune exec packages/universal-reason-react/auth/test-sql/sql_session_test.exe

   The database has to be on this machine. The test works in a schema of its
   own, which it creates and drops. */
open Lwt.Syntax;
module Q = Caqti_request.Infix;
module T = Caqti_type;

let host = "app.test";
let checks = ref(0);
let check = (label, expected, actual) =>
  if (expected == actual) {
    incr(checks);
  } else {
    failwith(Printf.sprintf("%s: expected %s, got %s", label, expected, actual));
  };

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
let execute = (url, sql) =>
  database(url, (module Db: Caqti_lwt.CONNECTION) => Db.exec(Q.(T.unit ->. T.unit)(~oneshot=true, sql), ()));
let ask = (url, sql) =>
  database(url, (module Db: Caqti_lwt.CONNECTION) => Db.find(Q.(T.unit ->! T.string)(~oneshot=true, sql), ()));

let identify = request =>
  Lwt.map(
    fun
    | ("ada" | "bob") as id => Ok({Auth.id: id, role: "member"})
    | _ => Error("unknown user"),
    Dream.body(request),
  );

module Adapter_stub = {
  type t = unit;
  let start = () => Lwt.return_unit;
  let stop = () => Lwt.return_unit;
  let subscribe = (_, ~channel as _, ~handler as _) => Lwt.return_unit;
  let unsubscribe = (_, ~channel as _) => Lwt.return_unit;
};

/* Each call is a server process of its own as far as sessions go. A sign-in
   at /slow ends its check when [gate] opens. A socket takes [opening] seconds
   to open. */
let slow_checks = ref(0);
let server = (~cookie=?, ~gate=Lwt.return_unit, ~recheck=0.2, ~opening=0., ~size=?, url) => {
  let events =
    Middleware.create(
      ~adapter=Adapter.pack((module Adapter_stub), ()),
      ~resolve_subscription=(_, channel) => Lwt.return_some(channel),
      ~load_snapshot=(_, _) => Lwt.return("null"),
      (),
    );
  let session = AuthSession.middleware(~store=AuthSession.Sql, ~cookie?, ~recheck, ());
  let answer = request =>
    Dream.respond(
      switch (AuthSession.user(request)) {
      | Some(user) => user.Auth.id
      | None => "nobody"
      },
    );
  Dream.sql_pool(
    ~size?,
    url,
    Dream.router([
      Dream.scope("/", [session], AuthSession.routes(~sign_in=identify, ()) @ [
        Dream.get("/whoami", answer),
        /* Keeps a connection of the pool for itself. */
        Dream.post("/hold", request =>
          Lwt.bind(Dream.sql(request, _ => Lwt_unix.sleep(1.5)), () => answer(request))
        ),
        Dream.post("/slow", request =>
          Lwt.bind(
            AuthSession.sign_in(request, request => {
              incr(slow_checks);
              Lwt.bind(identify(request), found => Lwt.map(() => found, gate));
            }),
            _ => answer(request),
          )
        ),
        Dream.post("/close/:id", request =>
          Lwt.bind(AuthSession.sign_out_everywhere(request, ~user_id=Dream.param(request, "id")), () =>
            answer(request)
          )
        ),
        Dream.scope(
          "/",
          [(inner, request) => Lwt.bind(Lwt_unix.sleep(opening), () => inner(request))],
          [Middleware.route("/_events", events)],
        ),
      ]),
    ]),
  );
};

type browser = {mutable cookie: option(string)};
let name = "resync.session=";
let call = (~headers=[], ~body="", ~name=name, browser, app, method_, target) => {
  let cookie = Option.fold(~none=[], ~some=token => [("Cookie", name ++ token)], browser.cookie);
  let headers = [("Host", host), ("Origin", "http://" ++ host)] @ headers @ cookie;
  let* response = app(Dream.request(~method_, ~target, ~headers, body));
  List.iter(
    header => {
      let pair = List.hd(String.split_on_char(';', header));
      let at = String.length(name);
      let token = String.sub(pair, at, String.length(pair) - at);
      browser.cookie = token == "" ? None : Some(token);
    },
    Dream.headers(response, "Set-Cookie"),
  );
  Lwt.return(response);
};
let send = (~body=?, ~name=?, browser, app, method_, target) =>
  Lwt_main.run(Lwt.bind(call(~body?, ~name?, browser, app, method_, target), Dream.body));
let whoami = (browser, app) => send(browser, app, `GET, "/whoami");

/* The code the server closes a socket with. */
let closed = ws => {
  let (closed, resolve) = Lwt.wait();
  let rec read = () =>
    Dream_pure.Stream.read(
      fst(ws),
      ~data=(_, _, _, _, _) => read(),
      ~flush=read,
      ~ping=(_, _, _) => read(),
      ~pong=(_, _, _) => read(),
      ~close=code => Lwt.wakeup_later(resolve, code),
      ~exn=Lwt.wakeup_later_exn(resolve),
    );
  read();
  closed;
};
let socket = (browser, app) => {
  let response = Lwt_main.run(call(~headers=[("Upgrade", "websocket")], browser, app, `GET, "/_events"));
  closed(Option.get(Dream_pure.Message.get_websocket(response)));
};
let wait = seconds => Lwt_main.run(Lwt_unix.sleep(seconds));
let still_open = socket => string_of_bool(Lwt.is_sleeping(socket));
let closing = socket => {
  let late = Lwt.map(() => "open after 3 s", Lwt_unix.sleep(3.));
  Lwt_main.run(Lwt.pick([Lwt.map(string_of_int, socket), late]));
};

let exercise = (~strict, url) => {
  /* Runs a statement in a transaction that stays open until [gate] opens. When
     a check fails first, the time limit lets the cleanup go on. */
  let locked = (~gate, statement) =>
    Dream.sql_pool(
      url,
      request =>
        Lwt.bind(
          Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) => {
            let* _ = Db.start();
            let* _ = Db.exec(Q.(T.unit ->. T.unit)(~oneshot=true, statement), ());
            let* () = Lwt.pick([gate, Lwt_unix.sleep(10.)]);
            Db.rollback();
          }),
          _ => Dream.respond(""),
        ),
      Dream.request(""),
    );
  let rows = () => ask(url, "SELECT count(*)::text FROM resync_session");
  let users = () => ask(url, "SELECT string_agg(user_id, ' ' ORDER BY user_id) FROM resync_session");
  let first = server(url) and second = server(url);
  let tab = {cookie: None} and phone = {cookie: None};

  check("a visitor", "nobody", whoami(tab, first));
  check("is not a row", "0", rows());
  ignore(send(~body="ada", tab, first, `POST, "/auth/sign-in"));
  check("sign-in", "ada", whoami(tab, first));
  check("is one row", "1", rows());
  let token = Option.get(tab.cookie);
  check(
    "with a hash of the token",
    Digestif.SHA256.(to_hex(digest_string(name ++ token))) ++ " ada member",
    ask(url, "SELECT concat_ws(' ', token_hash, user_id, role) FROM resync_session"),
  );
  check(
    "and an end two weeks away",
    "336 hours",
    ask(url, "SELECT round(extract(epoch FROM expires_at - now()) / 3600)::int || ' hours' FROM resync_session"),
  );

  /* The second server shares nothing with the first but the database. */
  check("another server knows the session", "ada", whoami(tab, second));
  let here = socket(tab, first) and there = socket(tab, second);
  wait(0.5);
  check("sockets stay open meanwhile", "true true", still_open(here) ++ " " ++ still_open(there));
  /* An application that shares the tables, under a cookie name of its own. */
  let elsewhere = server(~cookie="other.session", url);
  check("another application does not take the token", "nobody",
    send(~name="other.session=", {cookie: tab.cookie}, elsewhere, `GET, "/whoami"));
  let copy = {cookie: tab.cookie};
  ignore(send(tab, first, `POST, "/auth/sign-out"));
  check("sign-out", "nobody", whoami(tab, second));
  check("holds for a copy of the cookie", "nobody", whoami(copy, second));
  check("removes the row", "0", rows());
  check("closes the socket here", "4401", closing(here));
  check("and on the other server", "4401", closing(there));

  ignore(send(~body="ada", tab, first, `POST, "/auth/sign-in"));
  ignore(send(~body="ada", phone, second, `POST, "/auth/sign-in"));
  let other = {cookie: None};
  ignore(send(~body="bob", other, first, `POST, "/auth/sign-in"));
  let there = socket(phone, second);
  check("somebody closes ada's sessions", "bob", send(other, first, `POST, "/close/ada"));
  check("everywhere", "nobody nobody", whoami(tab, first) ++ " " ++ whoami(phone, second));
  check("sockets too", "4401", closing(there));
  check("bob stays", "bob", whoami(other, second));

  /* A sign-in whose check began before ada's sessions were ended. */
  let (gate, go_on) = Lwt.wait();
  let slow = server(~gate, url) and late = {cookie: None};
  slow_checks := 0;
  let under_way = call(~body="ada", late, slow, `POST, "/slow");
  wait(0.1);
  check("bob ends ada's sessions again", "bob", send(other, first, `POST, "/close/ada"));
  Lwt.wakeup_later(go_on, ());
  check("the late sign-in", "ada", Lwt_main.run(Lwt.bind(under_way, Dream.body)));
  check("had to check again", "2", string_of_int(slow_checks^));
  ignore(send(late, first, `POST, "/auth/sign-out"));

  /* The session is being written when ada's sessions are ended: the trigger
     holds the insert until the test lets go of the lock. */
  execute(
    url,
    "CREATE FUNCTION hold() RETURNS trigger LANGUAGE plpgsql AS "
    ++ "'BEGIN PERFORM pg_advisory_xact_lock(4242); RETURN NEW; END'",
  );
  execute(url, "CREATE TRIGGER hold BEFORE INSERT ON resync_session FOR EACH ROW EXECUTE FUNCTION hold()");
  let (gate, go_on) = Lwt.wait();
  let holding = locked(~gate, "DO 'BEGIN PERFORM pg_advisory_xact_lock(4242); END'");
  wait(0.1);
  let writing = call(~body="ada", late, first, `POST, "/auth/sign-in");
  wait(0.2);
  /* This server's connections default to a stricter isolation level. */
  let ending = call(other, server(strict), `POST, "/close/ada");
  wait(0.2);
  check("ending waits for the sign-in", "true true",
    string_of_bool(Lwt.is_sleeping(writing)) ++ " " ++ string_of_bool(Lwt.is_sleeping(ending)));
  Lwt.wakeup_later(go_on, ());
  let written = Lwt_main.run(Lwt.bind(writing, Dream.body));
  check("which goes through", {|["Authenticated",{"id":"ada","role":"member"}]|}, written);
  ignore(Lwt_main.run(ending));
  ignore(Lwt_main.run(holding));
  check("and is ended with the rest", "nobody", whoami(late, first));
  check("its row is gone", "bob", users());
  execute(url, "DROP TRIGGER hold ON resync_session");

  /* A database that cannot answer is an error, never an anonymous visitor.
     It ends open sockets, since a sign-out would go unnoticed. */
  let failing = socket(other, second);
  wait(0.1);
  execute(url, "ALTER TABLE resync_session RENAME TO moved");
  let outcome = run =>
    switch (run()) {
    | exception (Caqti_error.Exn(_)) => "error"
    | answer => answer
    };
  check("a request", "error", outcome(() => whoami(other, first)));
  check("a visitor without a cookie", "nobody", outcome(() => whoami({cookie: None}, first)));
  check("a sign-in", "error", outcome(() => send(~body="ada", {cookie: None}, first, `POST, "/auth/sign-in")));
  check("an open socket", "4401", closing(failing));
  execute(url, "ALTER TABLE moved RENAME TO resync_session");
  check("and afterwards", "bob", whoami(other, first));

  /* The same when it does not answer at all. */
  let stalled = socket(other, second);
  let (gate, go_on) = Lwt.wait();
  let holding = locked(~gate, "LOCK TABLE resync_session IN ACCESS EXCLUSIVE MODE");
  check("a stalled check", "4401", closing(stalled));
  Lwt.wakeup_later(go_on, ());
  ignore(Lwt_main.run(holding));
  check("is over with the stall", "bob", whoami(other, second));

  /* A sign-out on another server while a socket takes its time to open. The
     check that has become due meanwhile runs at once. */
  ignore(send(~body="ada", tab, first, `POST, "/auth/sign-in"));
  let patient = server(~recheck=1.5, ~opening=1.7, url);
  let opening = call(~headers=[("Upgrade", "websocket")], tab, patient, `GET, "/_events");
  wait(0.3);
  ignore(send({cookie: tab.cookie}, first, `POST, "/auth/sign-out"));
  let ws = Option.get(Dream_pure.Message.get_websocket(Lwt_main.run(opening)));
  let soon = Lwt.map(() => "still open", Lwt_unix.sleep(0.7));
  check("an overdue socket", "4401", Lwt_main.run(Lwt.pick([Lwt.map(string_of_int, closed(ws)), soon])));

  /* The question comes before the end of the session, the answer after it. */
  execute(url, "UPDATE resync_session SET expires_at = now() + interval '1 second'");
  let (gate, go_on) = Lwt.wait();
  let holding = locked(~gate, "LOCK TABLE resync_session IN ACCESS EXCLUSIVE MODE");
  wait(0.1);
  let asking = call({cookie: other.cookie}, first, `GET, "/whoami");
  wait(1.2);
  check("the answer is late", "true", string_of_bool(Lwt.is_sleeping(asking)));
  Lwt.wakeup_later(go_on, ());
  check("and names nobody", "nobody", Lwt_main.run(Lwt.bind(asking, Dream.body)));
  ignore(Lwt_main.run(holding));
  ignore(send(~body="bob", other, first, `POST, "/auth/sign-in"));

  /* The pool is busy until the session is nearly over. By then the lookup
     names nobody, but the sign-out still ends the session. */
  let busy = server(~size=1, url);
  execute(
    url,
    "UPDATE resync_session SET expires_at = now() + interval '2 seconds' WHERE expires_at > now()",
  );
  let holding = call({cookie: None}, busy, `POST, "/hold");
  wait(0.1);
  ignore(send({cookie: other.cookie}, busy, `POST, "/auth/sign-out"));
  check("a sign-out after a long wait", "0",
    ask(url, "SELECT count(*)::text FROM resync_session WHERE expires_at > now()"));
  ignore(Lwt_main.run(holding));
  ignore(send(~body="bob", other, first, `POST, "/auth/sign-in"));

  let expiring = socket(other, first);
  execute(url, "UPDATE resync_session SET expires_at = now() - interval '1 second'");
  check("an expired session", "nobody", whoami(other, first));
  check("closes its socket", "4401", closing(expiring));
  check("and waits for the next sweep", "bob", users());
  ignore(send(~body="ada", tab, server(url), `POST, "/auth/sign-in"));
  check("which a sign-in does", "ada", users());
};

/* A browser that keeps several cookies, for guests. */
let visit = (~body="", ~headers=[], jar, app, method_, target) => {
  let cookies = String.concat("; ", List.map(((name, value)) => name ++ "=" ++ value, jar^));
  let headers =
    [("Host", host), ("Origin", "http://" ++ host), ...headers]
    @ (cookies == "" ? [] : [("Cookie", cookies)]);
  let* response = app(Dream.request(~method_, ~target, ~headers, body));
  List.iter(
    header => {
      let pair = List.hd(String.split_on_char(';', header));
      let at = String.index(pair, '=');
      let name = String.sub(pair, 0, at);
      let value = String.sub(pair, at + 1, String.length(pair) - at - 1);
      let others = List.remove_assoc(name, jar^);
      jar := value == "" ? others : [(name, value), ...others];
    },
    Dream.headers(response, "Set-Cookie"),
  );
  Lwt.return(response);
};

/* Guests: rows of their own, which leave nothing behind. */
let guests = url => {
  let failing = ref(false) and moves = ref([]);
  let server = () => {
    let events =
      Middleware.create(
        ~adapter=Adapter.pack((module Adapter_stub), ()),
        ~resolve_subscription=(_, channel) => Lwt.return_some(channel),
        ~load_snapshot=(_, _) => Lwt.return("null"),
        (),
      );
    let session =
      AuthSession.middleware(
        ~store=AuthSession.Sql,
        ~recheck=0.2,
        ~guests=
          (_, guest, user) =>
            if (failing^) {
              Lwt.fail_with("the move failed");
            } else {
              moves := [guest.Auth.id ++ " to " ++ user.Auth.id, ...moves^];
              Lwt.return_unit;
            },
        (),
      );
    Dream.sql_pool(
      url,
      Dream.router([
        Dream.scope("/", [session], AuthSession.routes(~sign_in=identify, ()) @ [
          Dream.post("/keep", request =>
            Lwt.bind(AuthSession.continue_as_guest(request), id => Dream.respond(id))
          ),
          Dream.get("/who", request =>
            Dream.respond(Option.value(Auth.id_of(AuthSession.state(request)), ~default="nobody"))
          ),
          Middleware.route("/_events", events),
        ]),
      ]),
    );
  };
  let run = (~body=?, jar, app, method_, target) =>
    Lwt_main.run(Lwt.bind(visit(~body?, jar, app, method_, target), Dream.body));
  let who = (jar, app) => run(jar, app, `GET, "/who");
  let outcome = run =>
    switch (run()) {
    | exception (Failure(message)) => message
    | exception (Caqti_error.Exn(_)) => "error"
    | answer => answer
    };
  let rows = () => ask(url, "SELECT count(*)::text FROM resync_guest");
  let users = () =>
    ask(url, "SELECT (SELECT count(*) FROM resync_session)::text || ' ' || (SELECT count(*) FROM resync_session_user)");
  execute(url, "DELETE FROM resync_session");
  execute(url, "DELETE FROM resync_session_user");

  let first = server() and second = server();
  let tab = ref([]);
  check("a stranger", "nobody", who(tab, first));
  check("is not a row", "0", rows());
  let id = run(tab, first, `POST, "/keep");
  let token = List.assoc("resync.session.guest", tab^);
  check(
    "a guest is one, with a hash of the token",
    Digestif.SHA256.(to_hex(digest_string("resync.session.guest=" ++ token))) ++ " " ++ id,
    ask(url, "SELECT concat_ws(' ', token_hash, guest_id) FROM resync_guest"),
  );
  let days = () =>
    ask(url, "SELECT round(extract(epoch FROM expires_at - now()) / 86400)::int::text FROM resync_guest");
  check("for 90 days", "90", days());
  check("another server knows the guest", id, who(tab, second));
  execute(url, "UPDATE resync_guest SET expires_at = now() + interval '3 days'");
  check("continuing keeps the id", id, run(tab, second, `POST, "/keep"));
  check("and starts the 90 days again", "90 1", days() ++ " " ++ rows());
  check("nothing of it is a user's", "0 0", users());

  let ws = {
    let response = Lwt_main.run(visit(~headers=[("Upgrade", "websocket")], tab, second, `GET, "/_events"));
    closed(Option.get(Dream_pure.Message.get_websocket(response)));
  };
  wait(0.5);
  check("the guest's socket stays open", "true", still_open(ws));
  failing := true;
  check("a sign-in whose move fails", "the move failed",
    outcome(() => run(~body="ada", tab, first, `POST, "/auth/sign-in")));
  check("leaves no session", "0", ask(url, "SELECT count(*)::text FROM resync_session"));
  check("and the guest", id, who(tab, first));
  failing := false;
  let copy = ref(tab^);
  ignore(run(~body="ada", tab, first, `POST, "/auth/sign-in"));
  check("then the guest is ada", "ada", who(tab, second));
  check("her things moved once", id ++ " to ada", String.concat(", ", moves^));
  check("the guest's row is gone", "0", rows());
  check("a copy of the cookie is nobody", "nobody", who(copy, second));
  check("the socket on the other server closes", "4401", closing(ws));

  let tab = ref([]);
  ignore(run(tab, first, `POST, "/keep"));
  execute(url, "ALTER TABLE resync_guest RENAME TO moved");
  check("no answer from the database", "error", outcome(() => who(tab, first)));
  execute(url, "ALTER TABLE moved RENAME TO resync_guest");
  execute(url, "UPDATE resync_guest SET expires_at = now() - interval '1 second'");
  check("an expired guest", "nobody", who(tab, first));
  let next = run(tab, first, `POST, "/keep");
  check("comes back as another one", "true", string_of_bool(next != id && who(tab, first) == next));
  check("the expired row waits for a sweep", "2", rows());
  ignore(run(ref([]), server(), `POST, "/keep"));
  check("which a new guest does", "2", rows());
  check("guests leave no trace among the users", "1",
    ask(url, "SELECT count(*)::text FROM resync_session_user"));
};

let () = {
  let given =
    switch (Sys.getenv_opt("AUTH_TEST_DB_URL")) {
    | Some(url) => Uri.of_string(url)
    | None => failwith("AUTH_TEST_DB_URL is not set")
    };
  switch (Uri.host(given), Uri.get_query_param(given, "host")) {
  | (Some("localhost" | "127.0.0.1" | "::1"), None) => ()
  | (_, Some(socket)) when String.starts_with(~prefix="/", socket) => ()
  | _ => failwith("AUTH_TEST_DB_URL must name a database on this machine")
  };
  let schema = Printf.sprintf("auth_test_%d", Unix.getpid());
  let base = Uri.to_string(given);
  let with_options = options =>
    Uri.to_string(Uri.add_query_param'(given, ("options", "-csearch_path=" ++ schema ++ options)));
  let url = with_options("");
  let strict = with_options(" -cdefault_transaction_isolation=repeatable\\ read");
  execute(base, "CREATE SCHEMA " ++ schema);
  Fun.protect(
    ~finally=() => execute(base, "DROP SCHEMA " ++ schema ++ " CASCADE"),
    () => {
      let file = open_in_bin("packages/universal-reason-react/auth/sql/sessions.sql");
      let script = really_input_string(file, in_channel_length(file));
      close_in(file);
      String.split_on_char('\n', script)
      |> List.filter(line => !String.starts_with(~prefix="--", String.trim(line)))
      |> String.concat("\n")
      |> String.split_on_char(';')
      |> List.iter(statement => if (String.trim(statement) != "") {execute(url, statement)});
      exercise(~strict, url);
      guests(url);
    },
  );
  Printf.printf("sql session store: %d checks passed\n", checks^);
};
