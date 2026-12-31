/* The realtime sockets of each session on this server. A socket keeps the
   user or guest it was opened with, so it has to end when the session does. */
open Lwt.Syntax;

let monotonic = SessionStore.monotonic;

/* A request with a session, from before the session is looked up until the
   request is answered or, when it opens a socket, until that has ended. */
type socket = {
  id: int,
  session: string,
  request: Dream.request,
  /* Resolved by [leave]. */
  over: Lwt.t(unit),
  resolve_over: Lwt.u(unit),
  /* [None] until the socket is open. */
  mutable close: option(int => unit),
};

type t('who) = {
  store: SessionStore.t('who),
  recheck: float,
  /* Whether a session can come to last longer while its sockets are open. */
  renewable: bool,
  sessions: Hashtbl.t(string, Hashtbl.t(int, socket)),
  mutable last_id: int,
};

/* An application code: the session of this socket has ended. The client
   connects again, as whoever its cookie then says. */
let session_ended = 4401;

let create = (~store, ~recheck, ~renewable) => {
  store,
  recheck,
  renewable,
  sessions: Hashtbl.create(64),
  last_id: 0,
};

/* Comes before the lookup. A sign-out on this server has then either removed
   the session already, or finds the request here. */
let enter = (t, request, session) => {
  let (over, resolve_over) = Lwt.wait();
  t.last_id = t.last_id + 1;
  let socket = {id: t.last_id, session, request, over, resolve_over, close: None};
  let sockets =
    switch (Hashtbl.find_opt(t.sessions, session)) {
    | Some(sockets) => sockets
    | None =>
      let sockets = Hashtbl.create(1);
      Hashtbl.replace(t.sessions, session, sockets);
      sockets;
    };
  Hashtbl.replace(sockets, socket.id, socket);
  socket;
};

let is_over = socket => !Lwt.is_sleeping(socket.over);

let leave = (t, socket) =>
  if (!is_over(socket)) {
    Lwt.wakeup_later(socket.resolve_over, ());
    switch (Hashtbl.find_opt(t.sessions, socket.session)) {
    | None => ()
    | Some(sockets) =>
      Hashtbl.remove(sockets, socket.id);
      if (Hashtbl.length(sockets) == 0) {
        Hashtbl.remove(t.sessions, socket.session);
      };
    };
  };

/* The request has its answer. Unless that is a socket, it is done. */
let answered = (t, socket) =>
  if (Option.is_none(socket.close)) {
    leave(t, socket);
  };

let finish = (t, socket) =>
  if (!is_over(socket)) {
    leave(t, socket);
    Option.iter(close => close(session_ended), socket.close);
  };

let close = (t, session) =>
  switch (Hashtbl.find_opt(t.sessions, session)) {
  | None => ()
  | Some(sockets) =>
    Hashtbl.fold((_, socket, all) => [socket, ...all], sockets, []) |> List.iter(finish(t))
  };

/* For how long an answer of the store counts: [recheck] seconds from when it
   was asked, and never past the end of the session. */
let good_until = (t, {SessionStore.asked, ends, _}) => Float.min(ends, asked +. t.recheck);

/* A sign-out on another server shows up only when the store is asked. Without
   an answer nobody can say that the session still exists, so the socket ends
   then too. */
let rec keep_checking = (t, socket, {SessionStore.ends, _} as entry) => {
  /* Only the store knows whether a renewable session has ended. */
  let ends = t.renewable ? infinity : ends;
  let until = time => Lwt_unix.sleep(Float.max(0., time -. monotonic()));
  let* () = Lwt.pick([until(good_until(t, entry)), socket.over]);
  if (is_over(socket)) {
    Lwt.return_unit;
  } else if (monotonic() >= ends) {
    finish(t, socket);
    Lwt.return_unit;
  } else {
    let answer =
      Lwt.catch(
        () => t.store.find(socket.request, socket.session),
        error => {
          Dream.warning(log => log("session check failed: %s", Printexc.to_string(error)));
          Lwt.return_none;
        },
      );
    /* A query that is given up is left to finish: cancelling it would harm
       the pooled connection. */
    let give_up = until(Float.min(ends, monotonic() +. t.recheck));
    let* () = Lwt.pick([give_up, socket.over, Lwt.map(ignore, Lwt.protected(answer))]);
    switch (Lwt.state(answer)) {
    | Lwt.Return(Some(entry)) => keep_checking(t, socket, entry)
    | _ =>
      finish(t, socket);
      Lwt.return_unit;
    };
  };
};

/* Closes a socket that no session could end. The client connects again. */
let refuse = close => {
  close(session_ended);
  () => ();
};

/* The request opened a socket. Answers with what to call when it has ended.
   One that took too long to open is closed before anything is read from it,
   and the client connects again. */
let watch = (t, socket, entry, close) =>
  if (is_over(socket) || monotonic() >= good_until(t, entry)) {
    refuse(close);
  } else {
    socket.close = Some(close);
    Lwt.async(() => keep_checking(t, socket, entry));
    () => leave(t, socket);
  };
