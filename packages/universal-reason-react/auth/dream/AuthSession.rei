/** Sign-in sessions for a Dream server. A session holds one [Auth.user] and
    travels in a cookie. */;

/** Where sessions live. These are Dream's stores, with their limits.

    [Memory] is lost when the server restarts. It keeps an entry for every
    visitor and drops an expired one only when its cookie comes back.

    [Cookie] keeps the encrypted session in the browser and nothing on the
    server. It cannot take a cookie back: after [sign_out] a copy of the old
    cookie still signs in until it expires.

    [Sql] keeps it in the [dream_session] table through [Dream.sql_pool].
    Expired rows of visitors who never return stay until they are deleted. */
type store =
  | Memory
  | Cookie
  | Sql;

/** Middleware that loads the session of each request. [store] defaults to
    [Memory]. [lifetime] is in seconds and defaults to two weeks. Every other
    function here needs this middleware around the handler that calls it.
    Make it once and use that value wherever it is needed: with [Memory], each
    call keeps its own sessions.

    The session cookie is marked [Secure] when Dream serves TLS itself, and
    also when a proxy that ends TLS says so with [X-Forwarded-Proto: https]. */
let middleware: (~store: store=?, ~lifetime: float=?, unit) => Dream.middleware;

/** Who is signed in on this request, as an [Auth.auth_state]. Use it to seed
    server rendering. Raises [Failure] if [middleware] is not installed. */
let state: Dream.request => Auth.auth_state;

/** The signed-in user of this request, or [None]. Raises [Failure] if
    [middleware] is not installed. */
let user: Dream.request => option(Auth.user);

/** Sign in as the given user. The earlier session is invalidated first, so
    the session id changes. [state] and [user] see the new user at once, in
    the same request. Raises [Failure] if [middleware] is not installed. */
let sign_in: (Dream.request, Auth.user) => Lwt.t(unit);

/** Sign out. The session is invalidated and later requests from this
    browser are anonymous. [Memory] and [Sql] forget the session; with
    [Cookie] a copy of the old cookie still signs in until it expires. Raises
    [Failure] if [middleware] is not installed. */
let sign_out: Dream.request => Lwt.t(unit);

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
    unless the browser marks it [Sec-Fetch-Site: same-origin], or, where that
    header is absent, its [Origin] (or else [Referer]) is an http or https
    page on the host and port of its [Host] header. A port left out is the
    default one of the page's scheme. A request with none of these headers
    gets 400.

    Unlike [Dream.origin_referrer_check] it works behind a proxy that ends
    TLS, where the page is https and the server sees plain HTTP. The proxy has
    to pass [Host] through. A request from an http page is refused when Dream
    serves TLS itself or the proxy sends [X-Forwarded-Proto: https]. Put it on your own routes that change state for the
    signed-in user. It does not need [middleware]. */
let same_origin: Dream.middleware;

/** JSON routes under [path], which defaults to ["/auth"]:

    - [GET path/session] answers 200 with the current state, as the JSON of
      [Auth.auth_state_to_json]: [["Anonymous"]] or
      [["Authenticated",{"id":"u1","role":"admin"}]].
    - [POST path/sign-in] calls [sign_in(request)], which decides who the
      request is. [Ok(user)] signs that user in and answers 200 with the new
      state. [Error(message)] answers 401 with [{"error": message}] and leaves
      the session alone.
    - [POST path/sign-out] signs out and answers 200 with the anonymous state.

    Both POST routes sit behind [same_origin], so a request from another site,
    or with neither an Origin nor a Referer header, gets 400. All responses
    are [application/json] and carry [Cache-Control: no-store]. */
let routes:
  (
    ~path: string=?,
    ~sign_in: Dream.request => Lwt.t(result(Auth.user, string)),
    unit
  ) =>
  list(Dream.route);

/** Add [middleware] to a [Server_builder] server, with the same [store] and
    [lifetime]. Give [secret] to keep cookies readable across restarts and
    across several servers; without it Dream picks a random key at start. */
let with_sessions:
  (~store: store=?, ~lifetime: float=?, ~secret: string=?, Server_builder.t) =>
  Server_builder.t;
