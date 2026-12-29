# universal-reason-react/auth

> ⚠️ **API Stability**: APIs are **not stable** and are **subject to change**.

Sign-in state for universal apps. `Auth` is one value that server and client
code can both read. `AuthSession` keeps a signed-in user in a cookie session on a
Dream server, and `AuthClient` signs in and out from the browser.

| Library | Use it from | Modules |
| --- | --- | --- |
| `resync.universal_reason_react_auth_native` | server code, including server rendering | `Auth`, `AuthClient` |
| `resync.universal_reason_react_auth_js` | client code compiled by Melange | `Auth`, `AuthClient` |
| `resync.universal_reason_react_auth_dream` | the Dream server | `AuthSession` |

## Add sign-in to a server

Three additions to `server.ml`: turn sessions on, mount the routes, and say who
a sign-in request is.

```ocaml
open Lwt.Syntax

(* Your own check: a password, a token, an OAuth callback. *)
let sign_in request =
  let* body = Dream.body request in
  match Accounts.find body with
  | Some account -> Lwt.return (Ok { Auth.id = account.id; role = account.role })
  | None -> Lwt.return (Error "Wrong email or password")

let () =
  Server_builder.make ~doc_root_var:"APP_DOC_ROOT" ()
  |> AuthSession.with_sessions ~secret:(Sys.getenv "APP_SESSION_SECRET")
  |> Server_builder.with_routes
       (AuthSession.routes ~sign_in ()
        @ [ Dream.get "/**" (UniversalRouterDream.handler ~app:EntryServer.app) ])
  |> Server_builder.run
```

`AuthSession.with_sessions` can come before or after `with_routes`. Either way
it covers the realtime endpoint and every route you add.

This keeps sessions in the server's memory, which suits development. Read
[Where sessions are kept](#where-sessions-are-kept) before you deploy.

## The routes

`AuthSession.routes ~sign_in ()` answers JSON under `/auth`. Pass `~path` to move
them.

| Request | Answer |
| --- | --- |
| `GET /auth/session` | 200 and the current state |
| `POST /auth/sign-in` | 200 and the new state, or 401 and `{"error": "..."}` when `sign_in` returns `Error` |
| `POST /auth/sign-out` | 200 and the anonymous state |

A state is the JSON of `Auth.auth_state_to_json`: `["Anonymous"]` or
`["Authenticated",{"id":"u1","role":"admin"}]`.

Both POST routes answer 400 to a request from another site. They take the
browser's word where it sends `Sec-Fetch-Site`, and otherwise compare the
`Origin` or `Referer` header with `Host`. A port left out counts as the
default one. That works behind a proxy that ends TLS, as long as the proxy
passes `Host` through. Once the proxy says the browser used https, with
`X-Forwarded-Proto: https`, a request from an http page of the same host is
refused as well. A client that is not a browser, such as `curl`, has to send
an `Origin` header.

Every answer carries `Cache-Control: no-store`, so no cache between the server
and the browser keeps who is signed in.

## Know who is asking

```ocaml
(* Any handler, subscription check or mutation that receives the request. *)
let resolve_subscription request channel =
  match AuthSession.user request with
  | Some user when may_read user channel -> Lwt.return_some channel
  | _ -> Lwt.return_none

let pages =
  [ (* Needs a user. An anonymous visitor is sent to the sign-in page. *)
    Dream.get "/account"
      (AuthSession.require ~redirect_to:"/sign-in" (fun user request ->
           account_page user request));
    (* Needs a role. Other signed-in users get 403. *)
    Dream.get "/admin"
      (AuthSession.require_role ~role:"admin" (fun _user request -> admin_page request)) ]
```

Without `~redirect_to` an anonymous request gets 401 with an empty body, which
suits JSON endpoints.

To sign somebody in from your own handler, for example after an OAuth
callback, call `AuthSession.sign_in request user`. `AuthSession.sign_out request` ends
the session. What that means depends on [where sessions are kept](#where-sessions-are-kept).

Put `AuthSession.same_origin` on your own routes that change something for the
signed-in user. It answers 400 to a POST, PUT, PATCH or DELETE that another
site sent, with the same check as the sign-in route:

```ocaml
Dream.post "/account/email"
  (AuthSession.same_origin
     (AuthSession.require (fun user request -> change_email user request)))
```

## Render and hydrate

`Auth.user` and `Auth.auth_state` have the codecs that `[@deriving json]` looks
for. Put one in the state of your app and it travels to the browser with the
rest:

```reason
/* Model.re, shared by server and client */
open Melange_json.Primitives;

[@deriving json]
type t = {
  todos: array(Todo.t),
  auth: Auth.auth_state,
};
```

On the server, fill the field from the session:

```reason
let getServerState = (context: UniversalRouterDream.serverContext(Model.t)) => {
  let auth = AuthSession.state(context.request);
  let* todos = loadTodos(context.request);
  Lwt.return(UniversalRouterDream.State({Model.todos, auth}));
};
```

The store writes the state into the page and reads it back in the browser like
any other field, so the first client render matches the server's.

The server and the browser write the same JSON. The decoders ignore fields
they do not know in a user and raise `Melange_json.Of_json_error` for anything
else.

## Sign in from the browser

`AuthClient` calls the routes above and puts the server's answer into an
`Auth.t`, the holder that the rest of the page reads:

```reason
/* One holder for the page, started from the state the server rendered. */
let auth = Auth.make(~initial=state.auth, ());

let submit = credentials =>
  AuthClient.sign_in(~body=credentials, auth)
  |> Js.Promise.then_(answer => {
       switch (answer) {
       | Ok(_) => closeForm()
       | Error(message) => showError(message)
       };
       Js.Promise.resolve();
     });

let leave = () => AuthClient.sign_out(auth);
```

`~body` is whatever your `sign_in` function on the server reads. The promises
never reject. A refused sign-in is `Error` with the server's message and
leaves the holder as it was. Any other failure is `Error` too: `"HTTP 400"`
for a status, or the browser's words for a network failure.
`AuthClient.refresh(auth)` asks the server again who is signed in.

Calls on one holder run one after another, in the order you make them. A
refresh that is still out when the user signs out cannot put the old user back
when its answer arrives late.

Read the holder with `Auth.user`, `Auth.is_authenticated` and `Auth.has_role`.
In a component, call `Tilia.React.useTilia()` first, as elsewhere in Resync.
The component then renders again when somebody signs in or out:

```reason
[@react.component]
let make = (~auth) => {
  Tilia.React.useTilia();
  switch (Auth.user(auth)) {
  | Some(user) => <span> {React.string(user.id)} </span>
  | None => <a href="/sign-in"> {React.string("Sign in")} </a>
  };
};
```

Shared code can name `AuthClient` on the server as well; there it only
answers with an error.

## Where sessions are kept

| Store | Kept in | Notes |
| --- | --- | --- |
| `AuthSession.Memory` (default) | the server process | lost on restart; one server only; for development and small servers |
| `AuthSession.Cookie` | the browser, encrypted | give `~secret`; works across servers; cannot take a cookie back |
| `AuthSession.Sql` | the `dream_session` table | needs the database pool from `Server_builder.make ~db_url_var`; delete expired rows yourself |

```ocaml
AuthSession.with_sessions ~store:AuthSession.Cookie ~secret ~lifetime:(60. *. 60. *. 24.) builder
```

If you place `AuthSession.middleware ()` yourself and do not use
`with_sessions`, make it once and use that one value everywhere. With the
memory store each call keeps its own sessions, so a sign-in under one would be
invisible under another.

`~lifetime` is in seconds and defaults to two weeks. Without `~secret` Dream
picks a random key when the server starts, so cookie sessions end at a
restart.

The stores are Dream's, and each has a limit to plan for:

- **Memory keeps an entry for every visitor**, signed in or not, and drops an
  expired one only when its cookie comes back. A visitor who never returns
  leaves an entry until the restart. Use it for development and for a small
  server, not for a site that anyone can send requests to.
- **Cookie keeps nothing on the server, so it cannot take a cookie back.**
  Signing out replaces the cookie in the browser, but a copy of the old one
  still signs in until it expires. Keep `~lifetime` short with this store, or
  use `Memory` or `Sql` where signing out has to hold for every copy.
- **Sql removes a session at sign-out, and an expired one when its cookie
  comes back.** Rows of visitors who never return stay, so delete them now
  and then:

  ```sql
  DELETE FROM dream_session WHERE expires_at < extract(epoch from now());
  ```

`AuthSession.Sql` uses Dream's table:

```sql
CREATE TABLE dream_session (
  id TEXT PRIMARY KEY,
  label TEXT NOT NULL,
  expires_at DOUBLE PRECISION NOT NULL,
  payload TEXT NOT NULL
);
```

Dream's documentation shows `REAL` for `expires_at`. In PostgreSQL that is a
4-byte number, which keeps today's dates in steps of 128 seconds, so a session
would end up to a minute early or late.

## What it does for you

- Signing in replaces the session, so a session id handed out before sign-in
  is useless afterwards.
- Signing out removes the session from the memory and SQL stores. The cookie
  store [cannot](#where-sessions-are-kept).
- The sign-in and sign-out routes only accept requests from your own site,
  and `AuthSession.same_origin` does the same for your routes.
- No cache keeps the answers of the three routes.
- A failed sign-in leaves the current session alone.
- A session whose stored state cannot be read counts as anonymous.

It does not check passwords, store accounts or talk to an identity provider.
That is the `sign_in` function you pass in.

The session cookie is `HttpOnly` and `SameSite=Lax`. It is also `Secure` when
Dream serves TLS itself, and behind a proxy that ends TLS when the proxy sends
`X-Forwarded-Proto: https`. If yours does not, add that header at the proxy.

## Test a server in process

`Server_builder.handler` gives the whole server as one function, without a
socket or a database pool:

```reason
let app =
  Server_builder.make(~doc_root=".", ())
  |> AuthSession.with_sessions
  |> Server_builder.with_routes(AuthSession.routes(~sign_in, ()))
  |> Server_builder.handler;

let response = Lwt_main.run(app(Dream.request(~target="/auth/session", "")));
```

`packages/universal-reason-react/auth/test/session_test.re` drives a server
this way, like a browser that keeps its cookies: sign-in, guards, cross-site
requests and the cookie store. The tests in `test-node` run the browser build
in Node: `AuthCodecTest.re` checks that it reads and writes the same JSON as
the server, and `AuthClientTest.re` starts a real server and signs in and out
over HTTP. Run them all with `dune test packages/universal-reason-react/auth`;
the Node tests need the packages from `pnpm install`.

The SQL store has a test of its own that no alias runs, because it needs a
database. It creates `dream_session` if it is missing, checks the type of its
expiry column and removes the rows it made:

```sh
AUTH_TEST_DB_URL=postgresql://user:password@localhost:5432/db \
  dune exec packages/universal-reason-react/auth/test-sql/sql_session_test.exe
```

## Other Dream middleware

`Server_builder.with_dream_middleware` wraps the realtime endpoint and your
routes in any Dream middleware. The first one added is the outermost. The
readiness probe `/readyz` stays outside, so a middleware that refuses requests
cannot fail a health check. `AuthSession.with_sessions` is built on it, so a
middleware of your own that reads the session has to be added after
`with_sessions`.
