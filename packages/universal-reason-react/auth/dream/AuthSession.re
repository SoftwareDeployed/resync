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

let middleware = (~store=Memory, ~lifetime=two_weeks, ()) =>
  switch (store) {
  | Memory => Dream.memory_sessions(~lifetime, ())
  | Cookie => Dream.cookie_sessions(~lifetime)
  | Sql => Dream.sql_sessions(~lifetime)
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

let respond = state => Dream.json(encode(state));

let routes = (~path="/auth", ~sign_in as identify, ()) => [
  Dream.get(path ++ "/session", request => respond(state(request))),
  Dream.scope(
    path,
    [Dream.origin_referrer_check],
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
