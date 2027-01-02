# universal-reason-react/auth

> ⚠️ **API Stability**: APIs are **not stable** and are **subject to change**.

Who is using a universal app: a stranger, a guest or a signed-in user. `Auth` is
one value that server and client code can both read. `AuthSession` keeps the
sessions on a Dream server, and `AuthClient` signs in and out from the browser.

It covers what happens once you know who somebody is: the session, its cookie,
the guards, and the realtime sockets that go with it. Checking a password or an
OAuth callback is [yours](#what-it-leaves-to-you).

| Library | Use it from | Modules |
| --- | --- | --- |
| `resync.universal_reason_react_auth_native` | server code, including server rendering | `Auth`, `AuthClient` |
| `resync.universal_reason_react_auth_js` | client code compiled by Melange | `Auth`, `AuthClient` |
| `resync.universal_reason_react_auth_dream` | the Dream server | `AuthSession` |

## Add sign-in to a server

Make the session middleware once, name it in the route tree, and mount the
session's own routes inside it:

```reason
/* Routes.re */
module App = UniversalRouter.Make({
  type state = Store.t;

  let router =
    UniversalRouter.(
      create([
        mount(Health.routes()),
        mount(Assets.routes()),
        group(~middleware=["session"], [
          mount(Session.routes()),
          mount(Realtime.routes()),
          index(~id="home", ~page=(module HomePage), ()),
          route(~id="account", ~path="account", ~page=(module AccountPage), [], ()),
        ], ()),
      ])
    );
});
```

```ocaml
(* server.ml *)
open Lwt.Syntax

(* Your own check: a password, a token, an OAuth callback. *)
let sign_in request =
  let* body = Dream.body request in
  let* account = Accounts.check request body in
  match account with
  | Some account -> Lwt.return (Ok { Auth.id = account.id; role = account.role })
  | None -> Lwt.return (Error "Wrong email or password")

let () =
  let session = AuthSession.middleware ~store:AuthSession.Sql ~secure:true () in
  Server_builder.make ~doc_root ~db_url_var:"DB_URL" ()
  |> Server_builder.with_providers ~router:Routes.App.router
       ~page:(UniversalRouterDream.handler ~app:EntryServer.app)
       ~middleware:[ "session", session ]
       (Server_builder.health_binding
        :: Server_builder.realtime_binding realtime
        :: Server_builder.asset_bindings ~doc_root
        @ AuthSession.bindings ~sign_in ())
  |> Server_builder.run
```

`realtime` is the value of your `Middleware.create`.

Everything that asks who is signed in has to be inside the middleware. That
includes the realtime endpoint, because `resolve_subscription` and your
mutation handlers read the user from the request that opened the socket. So
bind it in the route tree as above: the endpoint that
`Server_builder.with_middleware` adds is outside. There `AuthSession.user`
raises `Failure`, and the subscription or the write is refused. Health and
assets do not need the session and stay out.

An application that generates its tree writes `provider(Session)` in its
`RouteManifest.re`, inside the same group. `routes.json` then lists the routes,
and a proxy that goes by that file lets them through.

## The routes

`AuthSession.bindings ~sign_in ()` answers the endpoints of
`UniversalRouter.Session` in JSON. A server without a route tree has the same
answers as a list of Dream routes, which `~path` moves away from `/auth`:

```ocaml
let session_routes session =
  Dream.scope "/" [ session ] (AuthSession.routes ~path:"/api/auth" ~sign_in ())
```

| Request | Answer |
| --- | --- |
| `GET /auth/session` | 200 and the current state |
| `POST /auth/sign-in` | 200 and the new state, or 401 and `{"error": "..."}` when `sign_in` returns `Error`. 404 without `~sign_in`, for an app that only has guests |
| `POST /auth/sign-out` | 200 and the anonymous state |
| `POST /auth/guest` | 200 and the new state, or 404 in an app without [guests](#guests) |

A state is the JSON of `Auth.auth_state_to_json`: `["Anonymous"]`,
`["Guest",{"id":"guest-..."}]` or `["Authenticated",{"id":"u1","role":"admin"}]`.

A refused sign-in leaves the current session alone. The POST routes answer 400
to a request from another site. They take the browser's word where it sends
`Sec-Fetch-Site`, and otherwise compare the
`Origin` or `Referer` header with `Host`. A port left out counts as the
default one. That works behind a proxy that ends TLS, as long as the proxy
passes `Host` through. Where browsers reach the server over https, a request
from an http page of the same host is [refused as well](#the-cookie). A client
that is not a browser, such as `curl`, has to send an `Origin` header.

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
  [ (* Needs a user. Anybody else is sent to the sign-in page, a guest too. *)
    Dream.get "/account"
      (AuthSession.require ~redirect_to:"/sign-in" (fun user request ->
           account_page user request));
    (* Needs a role. Other signed-in users get 403. *)
    Dream.get "/admin"
      (AuthSession.require_role ~role:"admin" (fun _user request -> admin_page request)) ]
```

Without `~redirect_to` anybody else gets 401 with an empty body, which suits
JSON endpoints.

To sign somebody in from your own handler, for example after an OAuth
callback, call `AuthSession.sign_in request check`. The check is a function like
the one for the route: it reads the account and answers `Ok user` or `Error`.

`AuthSession.sign_out request` ends the session.
`AuthSession.sign_out_everywhere request ~user_id` ends every session of a user,
on every device. A session keeps the role it was signed in with, so call it when
a role or a password has changed and when an account is closed:

```ocaml
let* () = Accounts.save_password request user.id new_password in
let* () = AuthSession.sign_out_everywhere request ~user_id:user.id in
(* Keep this browser signed in, if the new password is still the right one. *)
let* _ =
  AuthSession.sign_in request (fun request ->
      Accounts.verify request user.id new_password)
in
```

Save the change first. If a check is still running at that moment, it may have
read the old password or the old role. A user that it accepts is therefore
checked again before anybody is signed in. Three rules follow for a check:

- Read the account inside it, not before.
- Verify a credential, as the example does. Finding the account is not enough:
  somebody may have reset its password a moment ago.
- Expect it to run more than once.

If the database fails during `sign_out_everywhere`, the call raises and the
sessions may still be there. Let the request fail and end them again.

Put `AuthSession.same_origin` on your own routes that change something for the
signed-in user. It answers 400 to a POST, PUT, PATCH or DELETE that another
site sent, with the same check as the sign-in route:

```ocaml
Dream.post "/account/email"
  (AuthSession.same_origin
     (AuthSession.require (fun user request -> change_email user request)))
```

## Guests

A guest is a visitor without an account whom the server remembers. A stranger
is new on every request, so nothing can be kept for them. A guest has a random
id that stays the same until this browser signs in or out. A cart, a draft or a
private channel can belong to it.

A guest is not signed in. `require`, `require_role`, `Auth.user` and
`Auth.is_authenticated` treat a guest like a stranger, so a page for accounts
cannot let one in by mistake.

Pass `~guests` to have them. It is the function that moves the things of a guest
to the account when the guest signs in:

```ocaml
(* carts.ml *)
open Lwt.Syntax

let put =
  Caqti_request.Infix.(Caqti_type.(t2 string string) ->. Caqti_type.unit)
    "INSERT INTO cart_items (owner, item) VALUES ($1, $2)"
let change_owner =
  Caqti_request.Infix.(Caqti_type.(t2 string string) ->. Caqti_type.unit)
    "UPDATE cart_items SET owner = $2 WHERE owner = $1"

let run request query values =
  Dream.sql request (fun (module Db : Caqti_lwt.CONNECTION) ->
      let* result = Db.exec query values in
      Caqti_lwt.or_fail result)

let add request owner item = run request put (owner, item)

(* The guest's things become the user's. *)
let move request (guest : Auth.guest) (user : Auth.user) =
  run request change_owner (guest.id, user.id)
```

```ocaml
let session =
  AuthSession.middleware ~store:AuthSession.Sql ~secure:true ~guests:Carts.move ()

(* The first thing in the cart is what makes a visitor a guest. *)
let add_to_cart request =
  let* item = Dream.body request in
  let* id = AuthSession.continue_as_guest request in
  let* () = Carts.add request id item in
  Dream.redirect request "/cart"

let cart_routes =
  [ Dream.post "/cart" (AuthSession.same_origin add_to_cart);
    (* Guests and users. A stranger has no cart yet. *)
    Dream.get "/cart"
      (AuthSession.require_guest_or_user ~redirect_to:"/" cart_page) ]
```

Nobody becomes a guest by looking around. Your code says when there is something
to remember: on the server with `AuthSession.continue_as_guest`, as above, or in
the browser with `AuthClient.continue_as_guest(auth)`, which posts to
`/auth/guest`. A guest who continues again stays the same one, and a signed-in
user stays signed in.

`require_guest_or_user` lets both in and hands over their id. `Auth.id_of` reads
the same id from a state. A guest's id is `guest-` and 32 hexadecimal digits, and
`sign_in` refuses a user with such an id, so one column can hold owners of both
kinds.

What to expect:

- **Signing in** calls `~guests` before anybody is signed in. If it fails, the
  sign-in fails and the guest keeps everything. It can run again for the same
  guest, so a second run has to be harmless. When somebody signs in as two
  different users at the same moment, your function decides who gets the things:
  with the `UPDATE` above, the one whose move runs first. A request of the guest
  that is still running can write after the move, under the old id.
- **Signing out** ends the guest session too, and what was kept under its id is
  out of reach. Say so before a guest signs out.
- **Time.** A guest session lasts 90 days from the last `continue_as_guest`, or
  `~guest_lifetime` seconds. Your own rows stay when it is over. Delete those
  whose guest is gone:

  ```sql
  DELETE FROM cart_items c WHERE owner ~ '^guest-[0-9a-f]{32}$'
    AND NOT EXISTS (SELECT FROM resync_guest g WHERE g.guest_id = c.owner);
  ```

- **Two first requests at once** make two guests, and the browser keeps one. Let
  the first one finish before you send more. `AuthClient` does that for the calls
  on one holder.
- **Anybody can become a guest, again and again.** Limit that at the proxy, as
  you limit sign-in attempts.

## Render and hydrate

`Auth.guest`, `Auth.user` and `Auth.auth_state` have the codecs that
`[@deriving json]` looks for. Put one in the state of your app and it travels to
the browser with the rest:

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

Start the `Auth.t` of the [next section](#sign-in-from-the-browser) from that
field, and read who is asking from there. A store also keeps its last state in
the browser and brings it back on the next visit, with whoever was signed in
then.

The server and the browser write the same JSON. The decoders ignore fields
they do not know in a guest or a user and raise `Melange_json.Of_json_error`
for anything else.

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

The calls go to `/auth`. Behind a proxy that serves the application under a path
of its own (`RESYNC_BASE_PATH`), the page has to add that path:

```reason
let leave = () => AuthClient.sign_out(~path=UniversalRouter.publicPath("/auth"), auth);
```

Calls on one holder run one after another, in the order you make them. A
refresh that is still out when the user signs out cannot put the old user back
when its answer arrives late. A call without an answer ends with an `Error`
after 30 seconds, or after `~timeout` milliseconds, and the next one goes out.

Read the holder with `Auth.user`, `Auth.guest`, `Auth.is_authenticated` and
`Auth.has_role`.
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

## Realtime sockets

A socket keeps whoever it was opened for, a user or a guest, so it ends with the
session:

- **Sign-out and `sign_out_everywhere`** close the session's sockets with code
  4401. On the server that handled the request this happens at once. Other
  servers ask the database about each socket every `~recheck` seconds, 30 by
  default. The end of a user's session closes them on time. A guest may have
  continued meanwhile, so there the server asks the store first.
- **A database that does not answer** that question within another `~recheck`
  seconds ends the socket too, because nobody can say whether the session still
  exists. The page connects again when the server is back.
- **Signing in**, as another user or as a guest who gets an account, closes the
  sockets of the earlier session.
- **After a call from the browser** that signs in or out or starts a guest,
  `AuthClient` connects the sockets of the page again, those of synced stores
  included. Until then they are still whoever they were, and a subscription
  refused before would not be asked for again. If you sign in some other way,
  for example with a form or an OAuth redirect, the page loads anew, which does
  the same.
- **A store with the user's id in its scope key** belongs to that user and
  ignores what the server sends for anybody else. Load the page again after
  signing in or out.
- **A page of another site or of a sibling subdomain** gets 403 when it opens a
  socket that carries the session cookie. So does a client that sends the cookie
  without an `Origin` header, as one that is not a browser may do.

This covers the realtime endpoint of the framework. A `Dream.websocket` handler
of your own keeps its user until it closes. A store with the `PrivateOnline`
policy does not come back by itself, so `AuthClient` leaves its connection alone,
with everything that shares it. Load the page again there.

## Where sessions are kept

| Store | Kept in | Use it for |
| --- | --- | --- |
| `AuthSession.Memory` (default) | the server process | development, and one server whose restart may sign everybody out |
| `AuthSession.Sql` | the `resync_session` tables | everything else |

For `Sql`, apply
[`sessions.sql`](../packages/universal-reason-react/auth/sql/sessions.sql) and
give the server a database with `Server_builder.make ~db_url_var`. Apply the file
again after an update of Resync: it adds what is missing and leaves the rest. If
the server's role does not own the tables, it needs `SELECT`, `INSERT`, `UPDATE`
and `DELETE` on all of them and `USAGE` on the sequence. A request costs one
lookup by primary key for each cookie it brings, and none without. When the
lookup fails the request fails: nobody becomes anonymous or signed in because
the database is away. Set a `statement_timeout` for the role, so that a query
that hangs gives its connection back.

Give each application tables of its own, in a schema of its own if they share a
database. The tables know users by the id you pass, so
`sign_out_everywhere` reaches every application that uses them.

Both stores add a session only when somebody signs in or continues as a guest,
and drop expired ones when somebody else does. A stranger leaves nothing behind,
and nothing stays of a guest. One number stays for each user who has signed in
or whose sessions were ended. It says when all their sessions were last ended.

`~lifetime` is in seconds and defaults to two weeks. It counts from the
sign-in and is not extended by use, so a stolen cookie has an end too.

Make one middleware value and use it everywhere. With `Memory` each value
keeps its own sessions, so a sign-in under one is invisible under another.

There is no store that keeps the session in the cookie itself. Such a session
cannot be ended: a copy of the cookie would outlive the sign-out.

## The cookie

The cookie holds 32 random bytes and nothing about the user. The server keeps
only their SHA-256, so a leaked table or backup signs nobody in.

It is `HttpOnly`, `SameSite=Lax` and valid for the whole site. **In production
pass `~secure:true`.** The cookie is then also `Secure` and named
`__Host-resync.session`, which keeps sibling subdomains from planting one, and a
request from an http page counts as another site.

Without `~secure` each request decides. It gets the same treatment when Dream
serves TLS itself or when a proxy sends `X-Forwarded-Proto: https`. That suits
one setup that runs on http during development, but it relies on the proxy: one
that leaves the header out on some requests makes them look for another cookie.

Guests have a cookie of their own, with `.guest` after the name. Only a sign-in,
a sign-out and the start of a guest write a cookie. An answer that was already
on its way when somebody signed in cannot undo it, not even one that starts a
guest.

Applications that share one origin, such as several mounted under paths of one
host, need different names: `AuthSession.middleware ~cookie:"shop.session" ()`.

## What it leaves to you

- **Who somebody is.** Passwords, their hashing, accounts and identity
  providers belong to the `sign_in` function you pass in.
- **Attempts.** Nothing here counts failed sign-ins or new guests, or limits the
  size of a request body. Do that in `sign_in` or at the proxy.
- **Caches.** The routes answer `Cache-Control: no-store`. Set it on
  your own pages and endpoints that show something private.
- **Your other routes.** `SameSite=Lax` keeps other sites from sending the
  cookie with a POST, but not a sibling subdomain. Use
  `AuthSession.same_origin` as shown above.
- **Other tabs.** After a sign-out in one tab, the sockets of the others connect
  again as whoever the cookie names at that moment. They do not notice a sign-in
  that follows, and neither does their `Auth.t`. Call `AuthClient.refresh` when a
  page becomes visible: it updates the holder and connects the sockets again
  where needed.
- **Data in the browser.** Stores keep snapshots and unsent actions in
  IndexedDB by scope key. Put the id of the user or guest in the scope key of a
  store that holds private data, and load the page again after signing in or
  out. Otherwise the next user of the browser sees the last one's data, and
  unsent actions run as them. Use the same id for `~identityOfState` if a store
  should [send unsent actions from any of its scopes](universal-reason-react.store.md#unsent-actions-of-other-scopes).
- **The Cloudflare edge transport** (`RESYNC_CLOUDFLARE`). There the Worker
  owns the sockets, so a sign-out on the server cannot close them. Sessions
  are not tested with it.

## Test a server in process

A Dream router is one function, so a test needs neither a socket nor a
database:

```reason
let session = AuthSession.middleware();
let app = Dream.router([Dream.scope("/", [session], AuthSession.routes(~sign_in, ()))]);

let response = Lwt_main.run(app(Dream.request(~target="/auth/session", "")));
```

`packages/universal-reason-react/auth/test/session_test.re` drives a server
this way, like a browser that keeps its cookies: sign-in, guests, guards, cross-site
requests, the cookie and realtime sockets. The tests in `test-node` run the
browser build in Node: `AuthCodecTest.re` checks that it reads and writes the
same JSON as the server, and `AuthClientTest.re` starts a real server and signs
in and out over HTTP. Run them all with
`dune test packages/universal-reason-react/auth`; the Node tests need the
packages from `pnpm install`.

Two more run on request. The first drives Chromium against a real server and
looks at cookies, sockets, tabs and origins, and at `AuthPage.re`, a page that
the server renders and the browser takes over, at the root and under a mount
path. The second needs a PostgreSQL on your machine and works in a schema of
its own:

```sh
dune build --build-dir _build_browser_tests @auth-browser-tests
node ./packages/universal-reason-react/auth/test-browser/generated/AuthBrowserTest.mjs

AUTH_TEST_DB_URL=postgresql://user:password@localhost:5432/db \
  dune exec packages/universal-reason-react/auth/test-sql/sql_session_test.exe
```
