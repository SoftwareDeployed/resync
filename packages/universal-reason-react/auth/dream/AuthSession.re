open Lwt.Syntax;

type store =
  | Memory
  | Sql;

let two_weeks = 14.0 *. 24.0 *. 60.0 *. 60.0;

let encode = state => Melange_json.to_string(Auth.auth_state_to_json(state));

/* Did the browser use https, as far as this request can tell? Dream knows
   when it serves TLS itself. A proxy that ends TLS says so in
   X-Forwarded-Proto. */
let seen_https = request =>
  Dream.tls(request)
  || (
    switch (Dream.header(request, "X-Forwarded-Proto")) {
    | None => false
    | Some(value) =>
      let first = List.hd(String.split_on_char(',', value));
      String.lowercase_ascii(String.trim(first)) == "https";
    }
  );

/* The scheme and the host and port of an http or https page. They are cut out
   as text. A URL parser may take "1.2.3.4.evil.test" for the host 1.2.3.4
   with something behind it. */
let page_of = url => {
  let url = String.lowercase_ascii(url);
  let after = scheme => {
    let prefix = scheme ++ "://";
    let start = String.length(prefix);
    String.starts_with(~prefix, url)
      ? Some((
          scheme,
          List.hd(String.split_on_char('/', String.sub(url, start, String.length(url) - start))),
        ))
      : None;
  };
  switch (after("https")) {
  | None => after("http")
  | page => page
  };
};

let without = (suffix, text) =>
  String.ends_with(~suffix, text)
    ? String.sub(text, 0, String.length(text) - String.length(suffix)) : text;

/* Did this site send the request? The browser's own verdict is exact where it
   is sent. Without it, compare the page the request came from with the Host
   it was sent to. A port left out is the default one of the page's scheme on
   both sides, since the browser used that scheme to reach this host.

   This server's own scheme says nothing: behind a proxy that ends TLS it
   sees plain HTTP for an https page, which is why Dream.origin_referrer_check
   cannot be used here. An http page is refused only when the browser is
   known to have used https. */
let from_this_site = (~https, request) =>
  switch (Dream.header(request, "Sec-Fetch-Site")) {
  | Some("same-origin" | "none") => true
  | Some(_) => false
  | None =>
    let source =
      switch (Dream.header(request, "Origin")) {
      | Some("null")
      | None => Dream.header(request, "Referer")
      | origin => origin
      };
    switch (Option.bind(source, page_of), Dream.header(request, "Host")) {
    | (Some((scheme, page)), Some(host)) =>
      let default_port = scheme == "https" ? ":443" : ":80";
      page != ""
      && without(default_port, page) == without(default_port, String.lowercase_ascii(host))
      && (scheme == "https" || !https);
    | _ => false
    };
  };

/* What [middleware] was made with. */
type config = {
  store: SessionStore.t,
  sockets: SessionSockets.t,
  lifetime: float,
  cookie: string,
};

/* The session of one request. [name] is the hash of the token it brought,
   also when the store knew no session by it: signing out removes whatever
   there may be. */
type session = {
  config,
  https: bool,
  mutable name: option(string),
  mutable state: Auth.auth_state,
  mutable answer: cookie_change,
}
and cookie_change =
  | Keep
  | Set(string)
  | Drop;

let current: Dream.field(session) = Dream.new_field(~name="resync.auth", ());

let session = request =>
  switch (Dream.field(request, current)) {
  | Some(session) => session
  | None => failwith("AuthSession.middleware is not around this handler")
  };

/* The cookie's name is part of it. Applications that share a table then do
   not take each other's tokens. */
let hash = (cookie, token) => Digestif.SHA256.(to_hex(digest_string(cookie ++ "=" ++ token)));
/* 32 random bytes, in base64url without padding. */
let token_length = 43;

/* [__Host-] makes the browser refuse this cookie from a sibling subdomain
   and over plain HTTP. It is only possible where the cookie is Secure. */
let prefix = (~https) => https ? Some(`Host) : None;

let read_cookie = (~https, cookie, request) =>
  switch (
    Dream.cookie(
      ~prefix=prefix(~https), ~decrypt=false, ~path=Some("/"), ~secure=https, request, cookie,
    )
  ) {
  | Some(token) when String.length(token) == token_length => Some(token)
  | _ => None
  };

let write_cookie = (session, ~max_age, response, request, token) =>
  Dream.set_cookie(
    ~prefix=prefix(~https=session.https), ~encrypt=false, ~max_age, ~path=Some("/"),
    ~secure=session.https, ~http_only=true, ~same_site=Some(`Lax),
    response, request, session.config.cookie, token,
  );

/* A request without a live session is anonymous, and its answer never
   touches the cookie: only a sign-in or a sign-out writes one. An answer
   that is still on its way when the user signs in cannot undo it. */
let middleware =
    (
      ~store=Memory, ~lifetime=two_weeks, ~cookie="resync.session", ~secure=?, ~recheck=30., (),
    ) => {
  if (!(lifetime > 0.)) {invalid_arg("AuthSession: lifetime must be positive")};
  if (!(recheck > 0.)) {invalid_arg("AuthSession: recheck must be positive")};
  let store =
    switch (store) {
    | Memory => SessionStore.memory(~lifetime)
    | Sql => SessionStore.sql(~lifetime)
    };
  let sockets = SessionSockets.create(~store, ~recheck);
  let config = {store, sockets, lifetime, cookie};
  (inner, request) => {
    let https = Option.value(secure, ~default=seen_https(request));
    let token = read_cookie(~https, cookie, request);
    /* A page of another site can open a WebSocket here, and a page of a
       sibling subdomain even sends the cookie along. */
    if (token != None && Dream.has_header(request, "Upgrade") && !from_this_site(~https, request)) {
      Dream.warning(log => log(~request, "refused a WebSocket opened by another site"));
      Dream.respond(~status=`Forbidden, "");
    } else {
      let name = Option.map(hash(cookie), token);
      let socket = Option.map(SessionSockets.enter(sockets, request), name);
      let serve = () => {
        let* found =
          switch (name) {
          | None => Lwt.return_none
          | Some(name) => store.find(request, name)
          };
        let session = {
          config, https, name, answer: Keep,
          state:
            switch (found) {
            | Some({user, _}) => Auth.Authenticated(user)
            | None => Auth.Anonymous
            },
        };
        Dream.set_field(request, current, session);
        switch (socket, found) {
        | (Some(socket), Some(entry)) =>
          Dream.set_field(
            request, Realtime_connection.watcher, SessionSockets.watch(sockets, socket, entry),
          )
        | _ => ()
        };
        let* response = inner(request);
        switch (session.answer) {
        | Keep => ()
        | Set(token) => write_cookie(session, ~max_age=lifetime, response, request, token)
        | Drop => write_cookie(session, ~max_age=0., response, request, "")
        };
        Lwt.return(response);
      };
      Lwt.finalize(serve, () => {
        Option.iter(SessionSockets.answered(sockets), socket);
        Lwt.return_unit;
      });
    };
  };
};

let state = request => session(request).state;

let user = request =>
  switch (state(request)) {
  | Auth.Anonymous => None
  | Auth.Authenticated(user) => Some(user)
  };

/* The store comes first. A request that arrives in between finds nothing
   there, and one that arrived before is among the sockets. */
let finish = (session, request) =>
  switch (session.name) {
  | None => Lwt.return_unit
  | Some(name) =>
    let* () = session.config.store.remove(request, name);
    session.name = None;
    session.state = Auth.Anonymous;
    SessionSockets.close(session.config.sockets, name);
    Lwt.return_unit;
  };

/* The check may have read the account just before a password or a role
   changed. The store then refuses the session, and the check has to look at
   the account again. */
let sign_in = (request, check) => {
  let session = session(request);
  let {store, cookie, _} = session.config;
  let rec attempt = more => {
    let* mark = store.mark(request);
    let* checked = check(request);
    switch (checked) {
    | Error(_) => Lwt.return(checked)
    | Ok(user) =>
      let token = Dream.to_base64url(Dream.random(32));
      let name = hash(cookie, token);
      let* added = store.add(request, name, user, ~mark);
      if (added) {
        let* () = finish(session, request);
        session.name = Some(name);
        session.state = Auth.Authenticated(user);
        session.answer = Set(token);
        /* This request is not among the sockets of the new session. If it goes
           on to open one, the client has to come back with the cookie. */
        Dream.set_field(request, Realtime_connection.watcher, SessionSockets.refuse);
        Lwt.return(checked);
      } else if (more > 0) {
        attempt(more - 1);
      } else {
        Lwt.fail_with(
          "AuthSession.sign_in: the user's sessions were ended during every check. "
          ++ "Call sign_out_everywhere before sign_in, not in its check.",
        );
      };
    };
  };
  attempt(2);
};

let sign_out = request => {
  let session = session(request);
  let* () = finish(session, request);
  session.answer = Drop;
  Lwt.return_unit;
};

let sign_out_everywhere = (request, ~user_id) => {
  let session = session(request);
  let {store, sockets, _} = session.config;
  let* names = store.remove_user(request, user_id);
  List.iter(SessionSockets.close(sockets), names);
  switch (session.name) {
  | Some(name) when List.mem(name, names) =>
    session.name = None;
    session.state = Auth.Anonymous;
    session.answer = Drop;
  | _ => ()
  };
  Lwt.return_unit;
};

let require = (~redirect_to=?, handler, request) =>
  switch (user(request), redirect_to) {
  | (Some(user), _) => handler(user, request)
  | (None, Some(location)) => Dream.redirect(request, location)
  | (None, None) => Dream.respond(~status=`Unauthorized, "")
  };

let require_role = (~role, ~redirect_to=?, handler) =>
  require(~redirect_to?, (user: Auth.user, request) =>
    if (String.equal(user.role, role)) {
      handler(user, request);
    } else {
      Dream.respond(~status=`Forbidden, "");
    }
  );

let same_origin = (inner, request) =>
  switch (Dream.method(request)) {
  | `GET
  | `HEAD
  | `OPTIONS => inner(request)
  | _ =>
    let https =
      switch (Dream.field(request, current)) {
      | Some(session) => session.https
      | None => seen_https(request)
      };
    from_this_site(~https, request) ? inner(request) : Dream.respond(~status=`Bad_Request, "");
  };

/* Who is signed in is between this server and one browser. No cache on the
   way may keep the answer and hand it to somebody else, or to the same
   browser after it has signed out. */
let not_stored = response => {
  Dream.set_header(response, "Cache-Control", "no-store");
  response;
};

let respond = state => Lwt.map(not_stored, Dream.json(encode(state)));

let routes = (~path="/auth", ~sign_in as check, ()) => [
  Dream.get(path ++ "/session", request => respond(state(request))),
  Dream.scope(
    path,
    [same_origin],
    [
      Dream.post("/sign-in", request =>
        Lwt.bind(sign_in(request, check), result =>
          switch (result) {
          | Ok(user) => respond(Auth.Authenticated(user))
          | Error(message) =>
            Lwt.map(
              not_stored,
              Dream.json(
                ~status=`Unauthorized,
                Melange_json.to_string(`Assoc([("error", `String(message))])),
              ),
            )
          }
        )
      ),
      Dream.post("/sign-out", request =>
        Lwt.bind(sign_out(request), () => respond(Auth.Anonymous))
      ),
    ],
  ),
];
