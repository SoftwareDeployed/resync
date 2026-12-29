type store =
  | Memory
  | Cookie
  | Sql;

let two_weeks = 14.0 *. 24.0 *. 60.0 *. 60.0;

/* One session field holds the state, as the JSON [Auth] derives. */
let field = "resync.auth";

let encode = state => Melange_json.to_string(Auth.auth_state_to_json(state));

/* Text that is not a state, such as a field written by an older release,
   means nobody is signed in. */
let decode = text =>
  switch (Auth.auth_state_of_json(Melange_json.of_string(text))) {
  | state => state
  | exception (Melange_json.Of_json_error(_)) => Auth.Anonymous
  | exception (Melange_json.Of_string_error(_)) => Auth.Anonymous
  };

/* Dream marks the session cookie Secure only when it serves TLS itself.
   Behind a proxy that ends TLS it sees plain HTTP, and the proxy says what the
   browser used in X-Forwarded-Proto. A client can send that header too, but
   Secure only ever restricts where the cookie goes. */
let behind_tls = request =>
  !Dream.tls(request)
  && (
    switch (Dream.header(request, "X-Forwarded-Proto")) {
    | None => false
    | Some(value) =>
      switch (String.split_on_char(',', value)) {
      | [first, ..._] => String.lowercase_ascii(String.trim(first)) == "https"
      | [] => false
      }
    }
  );

let secure = cookie => {
  let attributes = List.map(String.trim, String.split_on_char(';', cookie));
  List.exists(attribute => String.lowercase_ascii(attribute) == "secure", attributes)
    ? cookie : cookie ++ "; Secure";
};

/* Only the session cookie is touched, whatever name prefix Dream gave it. */
let is_session = cookie =>
  switch (String.index_opt(cookie, '=')) {
  | None => false
  | Some(at) => String.ends_with(~suffix="dream.session", String.sub(cookie, 0, at))
  };

let secure_session_cookie = (inner, request) =>
  if (behind_tls(request)) {
    Lwt.map(
      response => {
        let cookies = Dream.headers(response, "Set-Cookie");
        if (List.exists(is_session, cookies)) {
          Dream.drop_header(response, "Set-Cookie");
          List.iter(
            cookie =>
              Dream.add_header(response, "Set-Cookie", is_session(cookie) ? secure(cookie) : cookie),
            cookies,
          );
        };
        response;
      },
      inner(request),
    );
  } else {
    inner(request);
  };

let middleware = (~store=Memory, ~lifetime=two_weeks, ()) => {
  let sessions =
    switch (store) {
    | Memory => Dream.memory_sessions(~lifetime, ())
    | Cookie => Dream.cookie_sessions(~lifetime)
    | Sql => Dream.sql_sessions(~lifetime)
    };
  inner => secure_session_cookie(sessions(inner));
};

let state = request =>
  switch (Dream.session_field(request, field)) {
  | None => Auth.Anonymous
  | Some(text) => decode(text)
  };

let user = request =>
  switch (state(request)) {
  | Auth.Anonymous => None
  | Auth.Authenticated(user) => Some(user)
  };

let sign_in = (request, user) =>
  Lwt.bind(Dream.invalidate_session(request), () =>
    Dream.set_session_field(request, field, encode(Auth.Authenticated(user)))
  );

let sign_out = request => Dream.invalidate_session(request);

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

/* The host and port of a URL or of a Host header. */
let authority = text => {
  let uri = Uri.of_string(text);
  Option.map(host => (String.lowercase_ascii(host), Uri.port(uri)), Uri.host(uri));
};

/* Did this site send the request? The browser's own verdict is exact where it
   is sent. Without it, compare the page the request came from with the Host
   it was sent to. Schemes are compared only when this server ends TLS itself:
   behind a proxy that ends TLS it sees plain HTTP for an https page, which is
   why Dream.origin_referrer_check cannot be used here. */
let from_this_site = request =>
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
    switch (source, Dream.header(request, "Host")) {
    | (Some(source), Some(host)) =>
      switch (authority(source), authority("//" ++ host)) {
      | (Some(page), Some(server)) =>
        let downgraded =
          Dream.tls(request) && Uri.scheme(Uri.of_string(source)) == Some("http");
        page == server && !downgraded;
      | _ => false
      }
    | _ => false
    };
  };

let same_origin = (inner, request) =>
  switch (Dream.method(request)) {
  | `GET
  | `HEAD
  | `OPTIONS => inner(request)
  | _ => from_this_site(request) ? inner(request) : Dream.respond(~status=`Bad_Request, "")
  };

let respond = state => Dream.json(encode(state));

let routes = (~path="/auth", ~sign_in as identify, ()) => [
  Dream.get(path ++ "/session", request => respond(state(request))),
  Dream.scope(
    path,
    [same_origin],
    [
      Dream.post("/sign-in", request =>
        Lwt.bind(identify(request), result =>
          switch (result) {
          | Ok(user) =>
            Lwt.bind(sign_in(request, user), () => respond(Auth.Authenticated(user)))
          | Error(message) =>
            Dream.json(
              ~status=`Unauthorized,
              Melange_json.to_string(`Assoc([("error", `String(message))])),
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

let with_sessions = (~store=?, ~lifetime=?, ~secret=?, builder) => {
  /* The secret has to be set outside the session middleware that uses it. */
  let builder =
    switch (secret) {
    | Some(secret) => Server_builder.with_dream_middleware(Dream.set_secret(secret), builder)
    | None => builder
    };
  Server_builder.with_dream_middleware(middleware(~store?, ~lifetime?, ()), builder);
};
