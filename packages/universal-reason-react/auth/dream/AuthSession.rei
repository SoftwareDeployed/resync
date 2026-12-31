/** Sessions for a Dream server: who is signed in, and which visitors without an
    account are remembered as guests. The browser keeps a random token in a
    cookie; who it belongs to is kept on the server. */;

/** Where sessions live.

    [Memory] is this process. A restart signs everybody out, and another
    server does not know the sessions of this one.

    [Sql] is the tables of [auth/sql/sessions.sql], reached through
    [Dream.sql_pool]. It survives restarts and serves several servers.

    Both keep a hash of the token, so a copy of the store signs nobody in.
    Both add a session only when somebody signs in or continues as a guest, and
    drop it when it has expired. What stays is one number for each user who has
    signed in or whose sessions were ended. Guests leave nothing. */
type store =
  | Memory
  | Sql;

/** Middleware that finds the session of each request. Every other function
    here needs it around the handler that calls it, except [same_origin].
    Make it once and use that value wherever it is needed: with [Memory], each
    call keeps its own sessions.

    A session ends [lifetime] seconds after the sign-in, two weeks by default,
    however much it is used.

    Pass [~secure:true] when browsers reach the server over https. The cookie
    is then [Secure] and its name starts with [__Host-], and http pages count
    as another site. When [secure] is left out, each request decides: it does
    the same where Dream serves TLS itself or a proxy sends
    [X-Forwarded-Proto: https], which that proxy then has to do on every
    request.

    [cookie] is the cookie's name. Give applications that share one origin
    different names. The cookie is [HttpOnly] and [SameSite=Lax].

    [guests] lets the application have guests, whom [continue_as_guest]
    starts. When a guest signs in, [guests(request, guest, user)] moves the
    guest's things to the user. It runs before anybody is signed in: if it
    fails, the sign-in fails and the guest stays. It can run more than once for
    a guest, after a failure or when somebody signs in twice at the same
    moment, and that has to be harmless. When those are two different users, it
    is up to this function who gets the things. Without [guests] nobody is ever
    a guest. When there is nothing to move, pass
    [(_, _, _) => Lwt.return_unit].

    A guest session lasts [guest_lifetime] seconds, 90 days by default, from the
    last [continue_as_guest]. It has a cookie of its own, with [.guest] after
    the name, and ends when this browser signs in or out.

    Realtime sockets opened under this middleware close with code 4401 when
    their session ends. A sign-out on this server closes them at once, and the
    end of a user's session closes them on time. A guest may have continued
    meanwhile, so at the end of a guest's session the store is asked first.
    Other servers ask the store about each of their sockets every [recheck]
    seconds, 30 by default. They close it when the answer says that the session
    has ended, or when there is no answer after another [recheck] seconds. A
    socket opened by a page of another site or of a sibling subdomain that
    carries the cookie gets 403. One opened by the very request that signs in
    closes at once, and the client connects again with the new cookie. */
let middleware:
  (
    ~store: store=?,
    ~lifetime: float=?,
    ~cookie: string=?,
    ~secure: bool=?,
    ~recheck: float=?,
    ~guests: (Dream.request, Auth.guest, Auth.user) => Lwt.t(unit)=?,
    ~guest_lifetime: float=?,
    unit
  ) =>
  Dream.middleware;

/** Who is asking, as an [Auth.auth_state]. Use it to seed server rendering.
    Raises [Failure] if [middleware] is not installed. */
let state: Dream.request => Auth.auth_state;

/** The signed-in user of this request, or [None], also for a guest. The role
    is the one given at sign-in. Raises [Failure] if [middleware] is not
    installed. */
let user: Dream.request => option(Auth.user);

/** The guest of this request, or [None], also for a signed-in user. Raises
    [Failure] if [middleware] is not installed. */
let guest: Dream.request => option(Auth.guest);

/** Remember this visitor, and answer the id to keep their things under. An
    unknown visitor becomes a guest. A guest stays the same one, for another
    [guest_lifetime]. A signed-in user stays signed in, and the id is theirs.

    Call it when there is something to remember, such as the first thing in a
    cart, on a route behind [same_origin]. A guest for every page view would
    let anybody fill the store. [state] and [guest] see the guest at once.
    Raises [Failure] if [middleware] is not installed or has no [guests]. */
let continue_as_guest: Dream.request => Lwt.t(string);

/** [sign_in(request, check)] signs in the user that [check(request)] accepts,
    with a new session, and answers what the check answered. The earlier
    session of this browser ends. [state] and [user] see the new user at once,
    in the same request. An [Error] leaves the session as it was. Raises
    [Failure] if [middleware] is not installed.

    When a guest signs in, the [guests] function of [middleware] moves the
    guest's things first, and the guest session ends. In an application with
    [guests] a user's id must not look like a guest's, which is [guest-] and 32
    hexadecimal digits: [sign_in] raises [Failure] for one.

    Read the account inside the check, and verify a credential there: that the
    account exists says nothing about who is asking. When
    [sign_out_everywhere] ends the user's sessions while the check is running,
    a user that it accepts is checked again, since it may have seen the old
    password or the old role. If that happens three times, [sign_in] raises
    [Failure]. */
let sign_in:
  (Dream.request, Dream.request => Lwt.t(result(Auth.user, 'error))) =>
  Lwt.t(result(Auth.user, 'error));

/** Sign out. The session ends, so a copy of its cookie is useless, and its
    realtime sockets close. A guest session of this browser ends too, and what
    was kept under the guest's id is out of reach. Raises [Failure] if
    [middleware] is not installed. */
let sign_out: Dream.request => Lwt.t(unit);

/** End every session of a user, on every device. Call it when a password or a
    role has changed and when an account is closed, after saving the change. If
    a sign-in of that user is under way and its check accepts, the check runs
    once more. To stay signed in, call [sign_in] afterwards. Do not call this
    from within its check, where it would undo the sign-in it is part of. If
    the store fails, this raises and the sessions may still be there. Raises
    [Failure] if [middleware] is not installed. */
let sign_out_everywhere: (Dream.request, ~user_id: string) => Lwt.t(unit);

/** [require(handler)] calls [handler(user, request)] for a signed-in user.
    Anybody else, a guest included, gets 401 with an empty body, or a 303
    redirect to [redirect_to] when that is given. Raises [Failure] if
    [middleware] is not installed. */
let require:
  (~redirect_to: string=?, (Auth.user, Dream.request) => Lwt.t(Dream.response)) =>
  Dream.handler;

/** Like [require], but guests pass as well: [handler(id, request)] gets the id
    of the guest or of the user. Use [state] to tell them apart. */
let require_guest_or_user:
  (~redirect_to: string=?, (string, Dream.request) => Lwt.t(Dream.response)) =>
  Dream.handler;

/** Like [require], and a signed-in user whose role is not [role] gets 403
    with an empty body. Raises [Failure] if [middleware] is not installed. */
let require_role:
  (
    ~role: string,
    ~redirect_to: string=?,
    (Auth.user, Dream.request) => Lwt.t(Dream.response)
  ) =>
  Dream.handler;

/** Middleware that lets a request change state only when this site sent it.
    GET, HEAD and OPTIONS pass. Any other request gets 400 with an empty body
    unless the browser marks it [Sec-Fetch-Site: same-origin] or [none], or,
    where that header is absent, its [Origin] (or else [Referer]) is an http
    or https page on the host and port of its [Host] header. A port left out
    is the default one of the page's scheme. A request with none of these
    headers gets 400.

    Unlike [Dream.origin_referrer_check] it works behind a proxy that ends
    TLS, where the page is https and the server sees plain HTTP. The proxy has
    to pass [Host] through. A request from an http page is refused when the
    server is reached over https, as [middleware] was told or as the request
    shows. Put it on your own routes that change state for the signed-in user.
    It does not need [middleware]. */
let same_origin: Dream.middleware;

/** JSON routes under [path], which defaults to ["/auth"]. Put them inside
    [middleware].

    - [GET path/session] answers 200 with the current state, as the JSON of
      [Auth.auth_state_to_json]: [["Anonymous"]], [["Guest",{"id":"..."}]] or
      [["Authenticated",{"id":"u1","role":"admin"}]].
    - [POST path/sign-in] signs in with [sign_in] as the check: it decides who
      the request is. [Ok(user)] signs that user in and answers 200 with the
      new state. [Error(message)] answers 401 with [{"error": message}] and
      leaves the session alone. Leave [sign_in] out in an application that
      only has guests. The answer is then 404.
    - [POST path/sign-out] signs out and answers 200 with the anonymous state.
    - [POST path/guest] is [continue_as_guest] and answers 200 with the new
      state, or 404 when [middleware] has no [guests].

    The POST routes sit behind [same_origin], so a request from another site
    gets 400. States and the reason for a refused sign-in are
    [application/json], and an answer of 400 or 404 is empty. All of them
    carry [Cache-Control: no-store]. */
let routes:
  (
    ~path: string=?,
    ~sign_in: Dream.request => Lwt.t(result(Auth.user, string))=?,
    unit
  ) =>
  list(Dream.route);

/** The same answers for an application with a route tree: a handler for each
    endpoint of [UniversalRouter.Session], for [Server_builder.with_providers].
    Mount [UniversalRouter.Session.routes()] in a group that names [middleware].
    The paths are then part of the tree, and of the manifest made from it. */
let bindings:
  (~sign_in: Dream.request => Lwt.t(result(Auth.user, string))=?, unit) =>
  list((UniversalRouter.Endpoint.t, Dream.handler));
