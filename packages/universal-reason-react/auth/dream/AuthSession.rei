/** Sign-in sessions for a Dream server. The browser keeps a random token in a
    cookie; who it belongs to is kept on the server. */;

/** Where sessions live.

    [Memory] is this process. A restart signs everybody out, and another
    server does not know the sessions of this one.

    [Sql] is the tables of [auth/sql/sessions.sql], reached through
    [Dream.sql_pool]. It survives restarts and serves several servers.

    Both keep a hash of the token, so a copy of the store signs nobody in.
    Both add a session only when somebody signs in and drop it when it has
    expired. What stays is one number for each user who has signed in or whose
    sessions were ended. */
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

    Realtime sockets opened under this middleware close with code 4401 when
    their session ends. A sign-out on this server closes them at once, and the
    end of the lifetime closes them on time. Other servers ask the store about
    each of their sockets every [recheck] seconds, 30 by default. They close
    it when the answer says that the session has ended, or when there is no
    answer after another [recheck] seconds. A socket opened by a page of
    another site or of a sibling subdomain that carries the cookie gets 403.
    One opened by the very request that signs in closes at once, and the
    client connects again with the new cookie. */
let middleware:
  (
    ~store: store=?,
    ~lifetime: float=?,
    ~cookie: string=?,
    ~secure: bool=?,
    ~recheck: float=?,
    unit
  ) =>
  Dream.middleware;

/** Who is signed in on this request, as an [Auth.auth_state]. Use it to seed
    server rendering. Raises [Failure] if [middleware] is not installed. */
let state: Dream.request => Auth.auth_state;

/** The signed-in user of this request, or [None]. The role is the one given
    at sign-in. Raises [Failure] if [middleware] is not installed. */
let user: Dream.request => option(Auth.user);

/** [sign_in(request, check)] signs in the user that [check(request)] accepts,
    with a new session, and answers what the check answered. The earlier
    session of this browser ends. [state] and [user] see the new user at once,
    in the same request. An [Error] leaves the session as it was. Raises
    [Failure] if [middleware] is not installed.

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
    realtime sockets close. Raises [Failure] if [middleware] is not
    installed. */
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
    An anonymous request gets 401 with an empty body, or a 303 redirect to
    [redirect_to] when that is given. Raises [Failure] if [middleware] is not
    installed. */
let require:
  (~redirect_to: string=?, (Auth.user, Dream.request) => Lwt.t(Dream.response)) =>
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
      [Auth.auth_state_to_json]: [["Anonymous"]] or
      [["Authenticated",{"id":"u1","role":"admin"}]].
    - [POST path/sign-in] signs in with [sign_in] as the check: it decides who
      the request is. [Ok(user)] signs that user in and answers 200 with the
      new state. [Error(message)] answers 401 with [{"error": message}] and
      leaves the session alone.
    - [POST path/sign-out] signs out and answers 200 with the anonymous state.

    Both POST routes sit behind [same_origin], so a request from another site
    gets 400. All of these answers are [application/json] and carry
    [Cache-Control: no-store]. */
let routes:
  (
    ~path: string=?,
    ~sign_in: Dream.request => Lwt.t(result(Auth.user, string)),
    unit
  ) =>
  list(Dream.route);
