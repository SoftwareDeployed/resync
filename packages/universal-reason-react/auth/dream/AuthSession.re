open Lwt.Syntax;

type store =
  | Memory
  | Sql;

let day = 24.0 *. 60.0 *. 60.0;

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

/* The cookie's name is part of it. Applications that share a table then do
   not take each other's tokens. */
let hash = (cookie, token) => Digestif.SHA256.(to_hex(digest_string(cookie ++ "=" ++ token)));
/* 32 random bytes, in base64url without padding. */
let token_length = 43;

/* One kind of session: the users' or the guests'. Each has a cookie, a
   lifetime and sockets of its own. */
type kind('who) = {
  store: SessionStore.t('who),
  sockets: SessionSockets.t('who),
  lifetime: float,
  cookie: string,
};

let kind = (~recheck, ~renewable, ~lifetime, ~cookie, store) => {
  store,
  sockets: SessionSockets.create(~store, ~recheck, ~renewable),
  lifetime,
  cookie,
};

/* What a cookie holds, and the name of its session in the store. */
type ticket = {
  token: string,
  name: string,
};
let ticket = (kind, token) => {token, name: hash(kind.cookie, token)};
let new_ticket = kind => ticket(kind, Dream.to_base64url(Dream.random(32)));

type cookie_change =
  | Keep
  | Set(string)
  | Drop;

/* What one request has to do with one kind of session. The ticket is the one
   it brought, also when the store knew no session by it: signing out removes
   whatever there may be. */
type hold('who) = {
  kind: kind('who),
  mutable ticket: option(ticket),
  mutable answer: cookie_change,
};

type guests = {
  visitors: SessionStore.guests,
  move: (Dream.request, Auth.guest, Auth.user) => Lwt.t(unit),
};

/* The session of one request. */
type session = {
  https: bool,
  accounts: SessionStore.users,
  user: hold(Auth.user),
  /* [None] when the application has no guests. */
  guest: option((guests, hold(Auth.guest))),
  mutable state: Auth.auth_state,
};

let current: Dream.field(session) = Dream.new_field(~name="resync.auth", ());

let session = request =>
  switch (Dream.field(request, current)) {
  | Some(session) => session
  | None => failwith("AuthSession.middleware is not around this handler")
  };

/* [__Host-] makes the browser refuse this cookie from a sibling subdomain
   and over plain HTTP. It is only possible where the cookie is Secure. */
let prefix = (~https) => https ? Some(`Host) : None;

let hold = (~https, kind, request) => {
  kind,
  ticket:
    switch (
      Dream.cookie(
        ~prefix=prefix(~https), ~decrypt=false, ~path=Some("/"), ~secure=https,
        request, kind.cookie,
      )
    ) {
    | Some(token) when String.length(token) == token_length => Some(ticket(kind, token))
    | _ => None
    },
  answer: Keep,
};

let write_cookie = (~https, hold, response, request) => {
  let write = (~max_age, token) =>
    Dream.set_cookie(
      ~prefix=prefix(~https), ~encrypt=false, ~max_age, ~path=Some("/"),
      ~secure=https, ~http_only=true, ~same_site=Some(`Lax),
      response, request, hold.kind.cookie, token,
    );
  switch (hold.answer) {
  | Keep => ()
  | Set(token) => write(~max_age=hold.kind.lifetime, token)
  | Drop => write(~max_age=0., "")
  };
};

let enter = (hold, request) =>
  Option.map(({name, _}) => SessionSockets.enter(hold.kind.sockets, request, name), hold.ticket);
let answered = (hold, socket) => Option.iter(SessionSockets.answered(hold.kind.sockets), socket);

let find = (hold, request) =>
  switch (hold.ticket) {
  | None => Lwt.return_none
  | Some({name, _}) => hold.kind.store.find(request, name)
  };

/* Ties a socket that the request opens to the session that was found. */
let watch = (hold, socket, entry, request) =>
  Option.iter(
    socket =>
      Dream.set_field(
        request, Realtime_connection.watcher,
        SessionSockets.watch(hold.kind.sockets, socket, entry),
      ),
    socket,
  );

/* A request without a live session is anonymous, and its answer never
   touches a cookie: only a sign-in, a sign-out and [continue_as_guest] write
   one. An answer that is still on its way when the user signs in cannot undo
   it. That holds for the start of a guest too, since guests have a cookie of
   their own. */
let middleware =
    (
      ~store=Memory, ~lifetime=14. *. day, ~cookie="resync.session", ~secure=?, ~recheck=30.,
      ~guests=?, ~guest_lifetime=90. *. day, (),
    ) => {
  if (!(lifetime > 0.)) {invalid_arg("AuthSession: lifetime must be positive")};
  if (!(guest_lifetime > 0.)) {invalid_arg("AuthSession: guest_lifetime must be positive")};
  if (!(recheck > 0.)) {invalid_arg("AuthSession: recheck must be positive")};
  let accounts =
    switch (store) {
    | Memory => SessionStore.memory_users(~lifetime)
    | Sql => SessionStore.sql_users(~lifetime)
    };
  let users = kind(~recheck, ~renewable=false, ~lifetime, ~cookie, accounts.users);
  let guests =
    Option.map(
      move => {
        let visitors =
          switch (store) {
          | Memory => SessionStore.memory_guests(~lifetime=guest_lifetime)
          | Sql => SessionStore.sql_guests(~lifetime=guest_lifetime)
          };
        (
          {visitors, move},
          kind(
            ~recheck, ~renewable=true, ~lifetime=guest_lifetime, ~cookie=cookie ++ ".guest",
            visitors.guests,
          ),
        );
      },
      guests,
    );
  (inner, request) => {
    let https = Option.value(secure, ~default=seen_https(request));
    let user = hold(~https, users, request);
    let guest = Option.map(((guests, kind)) => (guests, hold(~https, kind, request)), guests);
    let brought =
      user.ticket != None
      || Option.fold(~none=false, ~some=((_, guest)) => guest.ticket != None, guest);
    /* A page of another site can open a WebSocket here, and a page of a
       sibling subdomain even sends the cookies along. */
    if (brought && Dream.has_header(request, "Upgrade") && !from_this_site(~https, request)) {
      Dream.warning(log => log(~request, "refused a WebSocket opened by another site"));
      Dream.respond(~status=`Forbidden, "");
    } else {
      let user_socket = enter(user, request);
      let guest_socket = Option.bind(guest, ((_, guest)) => enter(guest, request));
      let serve = () => {
        let* found = find(user, request);
        let* state =
          switch (found, guest) {
          | (Some(entry), _) =>
            watch(user, user_socket, entry, request);
            Lwt.return(Auth.Authenticated(entry.who));
          | (None, None) => Lwt.return(Auth.Anonymous)
          | (None, Some((_, guest))) =>
            let* found = find(guest, request);
            switch (found) {
            | None => Lwt.return(Auth.Anonymous)
            | Some(entry) =>
              watch(guest, guest_socket, entry, request);
              Lwt.return(Auth.Guest(entry.who));
            };
          };
        Dream.set_field(request, current, {https, accounts, user, guest, state});
        let* response = inner(request);
        write_cookie(~https, user, response, request);
        Option.iter(((_, guest)) => write_cookie(~https, guest, response, request), guest);
        Lwt.return(response);
      };
      Lwt.finalize(serve, () => {
        answered(user, user_socket);
        Option.iter(((_, guest)) => answered(guest, guest_socket), guest);
        Lwt.return_unit;
      });
    };
  };
};

let state = request => session(request).state;

let user = request =>
  switch (state(request)) {
  | Auth.Authenticated(user) => Some(user)
  | Auth.Anonymous
  | Auth.Guest(_) => None
  };

let guest = request =>
  switch (state(request)) {
  | Auth.Guest(guest) => Some(guest)
  | Auth.Anonymous
  | Auth.Authenticated(_) => None
  };

/* The store comes first. A request that arrives in between finds nothing
   there, and one that arrived before is among the sockets. */
let finish = (hold, request) =>
  switch (hold.ticket) {
  | None => Lwt.return_unit
  | Some({name, _}) =>
    let* () = hold.kind.store.remove(request, name);
    hold.ticket = None;
    hold.answer = Drop;
    SessionSockets.close(hold.kind.sockets, name);
    Lwt.return_unit;
  };
let finish_guest = (session, request) =>
  switch (session.guest) {
  | None => Lwt.return_unit
  | Some((_, guest)) => finish(guest, request)
  };

/* Gives the browser a new session. This request is not among its sockets. If
   it goes on to open one, the client has to come back with the cookie. */
let give = (session, hold, ticket, state, request) => {
  hold.ticket = Some(ticket);
  hold.answer = Set(ticket.token);
  session.state = state;
  Dream.set_field(request, Realtime_connection.watcher, SessionSockets.refuse);
};

/* No user's id may have the shape of a guest's. An application can then keep
   the things of both under one key. */
let guest_prefix = "guest-";
let new_guest = (): Auth.guest => {
  let digits = List.map(c => Printf.sprintf("%02x", Char.code(c)), List.of_seq(String.to_seq(Dream.random(16))));
  {id: guest_prefix ++ String.concat("", digits)};
};
let is_guest_id = id => {
  let start = String.length(guest_prefix);
  String.length(id) == start + 32
  && String.starts_with(~prefix=guest_prefix, id)
  && String.for_all(
       fun
       | '0' .. '9'
       | 'a' .. 'f' => true
       | _ => false,
       String.sub(id, start, 32),
     );
};

let continue_as_guest = request => {
  let session = session(request);
  switch (session.guest) {
  | None => Lwt.fail_with("AuthSession.continue_as_guest: the middleware was made without ~guests")
  | Some(({visitors, _}, hold)) =>
    let start = () => {
      let ticket = new_ticket(hold.kind);
      let guest = new_guest();
      let* () = visitors.start(request, ticket.name, guest);
      give(session, hold, ticket, Auth.Guest(guest), request);
      Lwt.return(guest.id);
    };
    switch (session.state, hold.ticket) {
    | (Auth.Authenticated(user), _) => Lwt.return(user.id)
    | (Auth.Guest(guest), Some({token, name})) =>
      let* still = visitors.renew(request, name);
      if (still) {
        hold.answer = Set(token);
        Lwt.return(guest.id);
      } else {
        /* It has ended since this request came in. */
        start();
      };
    | _ => start()
    };
  };
};

/* The check may have read the account just before a password or a role
   changed. The store then refuses the session, and the check has to look at
   the account again. */
let sign_in = (request, check) => {
  let session = session(request);
  let {accounts, user: hold, _} = session;
  /* The guest's things come first. If that fails, nobody has signed in and
     the guest is still there. */
  let hand_over = user => {
    let* () =
      switch (session.guest, session.state) {
      | (Some(({move, _}, _)), Auth.Guest(guest)) => move(request, guest, user)
      | _ => Lwt.return_unit
      };
    finish_guest(session, request);
  };
  let rec attempt = more => {
    let* mark = accounts.mark(request);
    let* checked = check(request);
    switch (checked) {
    | Error(_) => Lwt.return(checked)
    | Ok(user) when Option.is_some(session.guest) && is_guest_id(user.Auth.id) =>
      Lwt.fail_with("AuthSession.sign_in: the id of this user has the shape of a guest's id")
    | Ok(user) =>
      let ticket = new_ticket(hold.kind);
      let* added = accounts.add(request, ticket.name, user, ~mark);
      if (added) {
        let* () =
          Lwt.catch(
            () => hand_over(user),
            error => {
              /* Nobody has this token. Its row would only wait for the end. */
              let* () =
                Lwt.catch(
                  () => hold.kind.store.remove(request, ticket.name),
                  _ => Lwt.return_unit,
                );
              Lwt.reraise(error);
            },
          );
        let* () = finish(hold, request);
        give(session, hold, ticket, Auth.Authenticated(user), request);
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
  let* () = finish(session.user, request);
  let* () = finish_guest(session, request);
  session.state = Auth.Anonymous;
  session.user.answer = Drop;
  Lwt.return_unit;
};

let sign_out_everywhere = (request, ~user_id) => {
  let session = session(request);
  let hold = session.user;
  let* names = session.accounts.remove_user(request, user_id);
  List.iter(SessionSockets.close(hold.kind.sockets), names);
  switch (hold.ticket) {
  | Some({name, _}) when List.mem(name, names) =>
    hold.ticket = None;
    hold.answer = Drop;
    session.state = Auth.Anonymous;
  | _ => ()
  };
  Lwt.return_unit;
};

/* Calls the handler with whoever it is, if it is anybody. */
let admit = (~redirect_to, who, handler, request) =>
  switch (who, redirect_to) {
  | (Some(who), _) => handler(who, request)
  | (None, Some(location)) => Dream.redirect(request, location)
  | (None, None) => Dream.respond(~status=`Unauthorized, "")
  };

let require = (~redirect_to=?, handler, request) =>
  admit(~redirect_to, user(request), handler, request);

let require_guest_or_user = (~redirect_to=?, handler, request) =>
  admit(~redirect_to, Auth.id_of(state(request)), handler, request);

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
   way may keep an answer and hand it to somebody else, or to the same
   browser after it has signed out. */
let not_stored = (inner, request) =>
  Lwt.map(
    response => {
      Dream.set_header(response, "Cache-Control", "no-store");
      response;
    },
    inner(request),
  );

let respond = state => Dream.json(encode(state));

let answer_state = request => respond(state(request));

/* An application without accounts has nobody to sign in, and one without
   guests has none to start. */
let answer_sign_in = (check, request) =>
  switch (check) {
  | None => Dream.respond(~status=`Not_Found, "")
  | Some(check) =>
    Lwt.bind(sign_in(request, check), result =>
      switch (result) {
      | Ok(user) => respond(Auth.Authenticated(user))
      | Error(message) =>
        Dream.json(
          ~status=`Unauthorized,
          Melange_json.to_string(`Assoc([("error", `String(message))])),
        )
      }
    )
  };

let answer_sign_out = request => Lwt.bind(sign_out(request), () => respond(Auth.Anonymous));

let answer_guest = request =>
  switch (session(request).guest) {
  | None => Dream.respond(~status=`Not_Found, "")
  | Some(_) => Lwt.bind(continue_as_guest(request), _ => respond(state(request)))
  };

let routes = (~path="/auth", ~sign_in=?, ()) => [
  Dream.scope(
    path,
    [not_stored, same_origin],
    [
      Dream.get("/session", answer_state),
      Dream.post("/sign-in", answer_sign_in(sign_in)),
      Dream.post("/sign-out", answer_sign_out),
      Dream.post("/guest", answer_guest),
    ],
  ),
];

let bindings = (~sign_in=?, ()) => {
  module Endpoints = UniversalRouter.Session;
  [
    (Endpoints.state, answer_state),
    (Endpoints.signIn, answer_sign_in(sign_in)),
    (Endpoints.signOut, answer_sign_out),
    (Endpoints.guest, answer_guest),
  ]
  |> List.map(((endpoint, answer)) => (endpoint, not_stored(same_origin(answer))));
};
