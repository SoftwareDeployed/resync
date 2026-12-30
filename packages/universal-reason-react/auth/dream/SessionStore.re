/* Where sessions live. A session is named by a hash of its token, never by
   the token, so nobody can sign in with a copy of the store. */
open Lwt.Syntax;

let monotonic = Realtime_connection.Lease.monotonic;

type entry = {
  user: Auth.user,
  /* When the store was asked and when the session ends, on the clock of
     [monotonic]. */
  asked: float,
  ends: float,
};

type t = {
  find: (Dream.request, string) => Lwt.t(option(entry)),
  /* A number greater than every one before it. A sign-in takes one before
     its check looks at the account. */
  mark: Dream.request => Lwt.t(int),
  /* Adds a session, unless the user's sessions were ended after [mark], and
     answers whether it did. */
  add: (Dream.request, string, Auth.user, ~mark: int) => Lwt.t(bool),
  remove: (Dream.request, string) => Lwt.t(unit),
  /* Ends every session of a user and names them. For one user, [add] and
     [remove_user] happen one after the other: a session is either among
     those that are ended or is not added. */
  remove_user: (Dream.request, string) => Lwt.t(list(string)),
};

/* Runs a task unless one ran within the last minute. */
let every_minute = () => {
  let last = ref(neg_infinity);
  task => {
    let now = monotonic();
    if (now -. last^ >= 60.) {
      last := now;
      task();
    } else {
      Lwt.return_unit;
    };
  };
};

/* Only a sign-in adds a session, and each sign-in may drop the expired ones,
   so the table is bounded by the sign-ins of one lifetime. */
let memory = (~lifetime) => {
  let sessions: Hashtbl.t(string, (Auth.user, float)) = Hashtbl.create(64);
  /* The mark at which a user's sessions were last ended. */
  let ended: Hashtbl.t(string, int) = Hashtbl.create(8);
  let last = ref(0);
  let mark = () => {
    incr(last);
    last^;
  };
  let sweep = every_minute();
  {
    find: (_request, name) => {
      let asked = monotonic();
      Lwt.return(
        switch (Hashtbl.find_opt(sessions, name)) {
        | Some((user, ends)) when ends > asked => Some({user, asked, ends})
        | _ => None
        },
      );
    },
    mark: _request => Lwt.return(mark()),
    add: (_request, name, user, ~mark) =>
      switch (Hashtbl.find_opt(ended, user.Auth.id)) {
      | Some(end_) when end_ > mark => Lwt.return_false
      | _ =>
        Hashtbl.replace(sessions, name, (user, monotonic() +. lifetime));
        let* () =
          sweep(() => {
            Hashtbl.filter_map_inplace(
              (_, (_, ends) as session) => ends > monotonic() ? Some(session) : None,
              sessions,
            );
            Lwt.return_unit;
          });
        Lwt.return_true;
      },
    remove: (_request, name) => {
      Hashtbl.remove(sessions, name);
      Lwt.return_unit;
    },
    remove_user: (_request, user_id) => {
      Hashtbl.replace(ended, user_id, mark());
      let names =
        Hashtbl.fold(
          (name, (user: Auth.user, _), names) =>
            String.equal(user.id, user_id) ? [name, ...names] : names,
          sessions,
          [],
        );
      List.iter(Hashtbl.remove(sessions), names);
      Lwt.return(names);
    },
  };
};

/* The tables of sql/sessions.sql, through the pool of [Dream.sql_pool]. The
   database's clock decides when a session ends, so servers need not agree on
   the time. No clock decides the order of events, a sequence does. */
module Sql = {
  module T = Caqti_type;
  module Q = Caqti_request.Infix;
  let find = Q.(T.string ->? T.(t3(string, string, float)))(
    {|SELECT user_id, role, EXTRACT(EPOCH FROM expires_at - now())::float8
      FROM resync_session WHERE token_hash = $1 AND expires_at > now()|},
  );
  let mark = Q.(T.unit ->! T.int)("SELECT nextval('resync_session_order')");
  /* Writing the user's row, even unchanged, waits for a running [end_user]
     and then sees what it wrote. */
  let add = Q.(T.(t5(string, string, string, float, int)) ->? T.bool)(
    {|WITH account AS (
        INSERT INTO resync_session_user AS u (user_id, ended_at) VALUES ($2, 0)
        ON CONFLICT (user_id) DO UPDATE SET ended_at = u.ended_at
        RETURNING ended_at)
      INSERT INTO resync_session (token_hash, user_id, role, expires_at)
      SELECT $1, $2, $3, now() + $4 * interval '1 second' FROM account WHERE ended_at < $5
      RETURNING true|},
  );
  let remove = Q.(T.string ->. T.unit)("DELETE FROM resync_session WHERE token_hash = $1");
  let read_committed =
    Q.(T.unit ->. T.unit)("SET TRANSACTION ISOLATION LEVEL READ COMMITTED");
  let end_user = Q.(T.string ->. T.unit)(
    {|INSERT INTO resync_session_user AS u (user_id, ended_at)
      VALUES ($1, nextval('resync_session_order'))
      ON CONFLICT (user_id) DO UPDATE SET ended_at = GREATEST(u.ended_at, excluded.ended_at)|},
  );
  let remove_user = Q.(T.string ->* T.string)(
    "DELETE FROM resync_session WHERE user_id = $1 RETURNING token_hash",
  );
  let expired = Q.(T.unit ->. T.unit)("DELETE FROM resync_session WHERE expires_at <= now()");
};

let sql = (~lifetime) => {
  let run = (request, query) => Dream.sql(request, db => Lwt.bind(query(db), Caqti_lwt.or_fail));
  let sweep = every_minute();
  {
    find: (request, name) => {
      /* The end is counted from before the question. A slow answer would
         otherwise prolong the session. */
      let asked = monotonic();
      let* found =
        run(request, ((module Db): Caqti_lwt.connection) => Db.find_opt(Sql.find, name));
      Lwt.return(
        switch (found) {
        | Some((id, role, remaining)) when asked +. remaining > monotonic() =>
          Some({user: {Auth.id: id, role}, asked, ends: asked +. remaining})
        | _ => None
        },
      );
    },
    mark: request => run(request, ((module Db): Caqti_lwt.connection) => Db.find(Sql.mark, ())),
    add: (request, name, user, ~mark) => {
      let* added =
        run(request, ((module Db): Caqti_lwt.connection) =>
          Db.find_opt(Sql.add, (name, user.Auth.id, user.role, lifetime, mark))
        );
      /* The sign-in is done. Old rows can wait for the next one. */
      let* () =
        sweep(() =>
          Lwt.catch(
            () => run(request, ((module Db): Caqti_lwt.connection) => Db.exec(Sql.expired, ())),
            _ => Lwt.return_unit,
          )
        );
      Lwt.return(added != None);
    },
    remove: (request, name) =>
      run(request, ((module Db): Caqti_lwt.connection) => Db.exec(Sql.remove, name)),
    remove_user: (request, user_id) =>
      run(request, ((module Db): Caqti_lwt.connection) =>
        /* The delete has to see a session that was being added while the
           statement before it waited. At this isolation level it does. */
        Db.with_transaction(() =>
          Lwt_result.bind(Db.exec(Sql.read_committed, ()), () =>
            Lwt_result.bind(Db.exec(Sql.end_user, user_id), () =>
              Db.collect_list(Sql.remove_user, user_id)
            )
          )
        )
      ),
  };
};
