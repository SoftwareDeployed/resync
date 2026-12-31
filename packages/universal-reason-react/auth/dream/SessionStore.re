/* Where sessions live. A session is named by a hash of its token, never by
   the token, so nobody can sign in with a copy of the store. */
open Lwt.Syntax;

let monotonic = Realtime_connection.Lease.monotonic;

type entry('who) = {
  who: 'who,
  /* When the store was asked and when the session ends, on the clock of
     [monotonic]. */
  asked: float,
  ends: float,
};

/* What the sessions of users and of guests have in common. */
type t('who) = {
  find: (Dream.request, string) => Lwt.t(option(entry('who))),
  remove: (Dream.request, string) => Lwt.t(unit),
};

type users = {
  users: t(Auth.user),
  /* A number greater than every one before it. A sign-in takes one before
     its check looks at the account. */
  mark: Dream.request => Lwt.t(int),
  /* Adds a session, unless the user's sessions were ended after [mark], and
     answers whether it did. */
  add: (Dream.request, string, Auth.user, ~mark: int) => Lwt.t(bool),
  /* Ends every session of a user and names them. For one user, [add] and
     [remove_user] happen one after the other: a session is either among
     those that are ended or is not added. */
  remove_user: (Dream.request, string) => Lwt.t(list(string)),
};

/* Nobody but its own browser ends the session of a guest, so there is nothing
   to put in order. */
type guests = {
  guests: t(Auth.guest),
  start: (Dream.request, string, Auth.guest) => Lwt.t(unit),
  /* Counts the lifetime from now again, and answers whether the session was
     still there. */
  renew: (Dream.request, string) => Lwt.t(bool),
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

/* Sessions in this process, each with its end. Adding one may drop the
   expired ones, so the table is bounded by what one lifetime brings. */
module Table = {
  type table('who) = {
    rows: Hashtbl.t(string, ('who, float)),
    lifetime: float,
    sweep: (unit => Lwt.t(unit)) => Lwt.t(unit),
  };
  let make = lifetime => {rows: Hashtbl.create(64), lifetime, sweep: every_minute()};
  let find = (table, name) => {
    let asked = monotonic();
    switch (Hashtbl.find_opt(table.rows, name)) {
    | Some((who, ends)) when ends > asked => Some({who, asked, ends})
    | _ => None
    };
  };
  let add = (table, name, who) => {
    Hashtbl.replace(table.rows, name, (who, monotonic() +. table.lifetime));
    table.sweep(() => {
      Hashtbl.filter_map_inplace(
        (_, (_, ends) as row) => ends > monotonic() ? Some(row) : None,
        table.rows,
      );
      Lwt.return_unit;
    });
  };
  let sessions = table => {
    find: (_request, name) => Lwt.return(find(table, name)),
    remove: (_request, name) => {
      Hashtbl.remove(table.rows, name);
      Lwt.return_unit;
    },
  };
};

let memory_users = (~lifetime) => {
  let table = Table.make(lifetime);
  /* The mark at which a user's sessions were last ended. */
  let ended: Hashtbl.t(string, int) = Hashtbl.create(8);
  let last = ref(0);
  let mark = () => {
    incr(last);
    last^;
  };
  {
    users: Table.sessions(table),
    mark: _request => Lwt.return(mark()),
    add: (_request, name, user, ~mark) =>
      switch (Hashtbl.find_opt(ended, user.Auth.id)) {
      | Some(end_) when end_ > mark => Lwt.return_false
      | _ => Lwt.map(() => true, Table.add(table, name, user))
      },
    remove_user: (_request, user_id) => {
      Hashtbl.replace(ended, user_id, mark());
      let names =
        Hashtbl.fold(
          (name, (user: Auth.user, _), names) =>
            String.equal(user.id, user_id) ? [name, ...names] : names,
          table.rows,
          [],
        );
      List.iter(Hashtbl.remove(table.rows), names);
      Lwt.return(names);
    },
  };
};

let memory_guests = (~lifetime) => {
  let table = Table.make(lifetime);
  {
    guests: Table.sessions(table),
    start: (_request, name, guest) => Table.add(table, name, guest),
    renew: (_request, name) =>
      switch (Table.find(table, name)) {
      | None => Lwt.return_false
      | Some({who, _}) => Lwt.map(() => true, Table.add(table, name, who))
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

  let find_guest = Q.(T.string ->? T.(t2(string, float)))(
    {|SELECT guest_id, EXTRACT(EPOCH FROM expires_at - now())::float8
      FROM resync_guest WHERE token_hash = $1 AND expires_at > now()|},
  );
  let start_guest = Q.(T.(t3(string, string, float)) ->. T.unit)(
    {|INSERT INTO resync_guest (token_hash, guest_id, expires_at)
      VALUES ($1, $2, now() + $3 * interval '1 second')|},
  );
  let renew_guest = Q.(T.(t2(string, float)) ->? T.bool)(
    {|UPDATE resync_guest SET expires_at = now() + $2 * interval '1 second'
      WHERE token_hash = $1 AND expires_at > now() RETURNING true|},
  );
  let remove_guest = Q.(T.string ->. T.unit)("DELETE FROM resync_guest WHERE token_hash = $1");
  let expired_guests = Q.(T.unit ->. T.unit)("DELETE FROM resync_guest WHERE expires_at <= now()");

  let run = (request, query) => Dream.sql(request, db => Lwt.bind(query(db), Caqti_lwt.or_fail));
  let exec = (request, query, value) =>
    run(request, ((module Db): Caqti_lwt.connection) => Db.exec(query, value));

  /* The end is counted from before the question. A slow answer would
     otherwise prolong the session. */
  let sessions = (~find, ~remove, read) => {
    find: (request, name) => {
      let asked = monotonic();
      let* row = run(request, ((module Db): Caqti_lwt.connection) => Db.find_opt(find, name));
      Lwt.return(
        switch (Option.map(read, row)) {
        | Some((who, remaining)) when asked +. remaining > monotonic() =>
          Some({who, asked, ends: asked +. remaining})
        | _ => None
        },
      );
    },
    remove: (request, name) => exec(request, remove, name),
  };

  /* The new session is there. Old rows can wait for the next one. */
  let sweeping = query => {
    let sweep = every_minute();
    request => sweep(() => Lwt.catch(() => exec(request, query, ()), _ => Lwt.return_unit));
  };
};

let sql_users = (~lifetime) => {
  let sweep = Sql.sweeping(Sql.expired);
  {
    users:
      Sql.(
        sessions(~find, ~remove, ((id, role, remaining)) => ({Auth.id: id, role}, remaining))
      ),
    mark: request =>
      Sql.run(request, ((module Db): Caqti_lwt.connection) => Db.find(Sql.mark, ())),
    add: (request, name, user, ~mark) => {
      let* added =
        Sql.run(request, ((module Db): Caqti_lwt.connection) =>
          Db.find_opt(Sql.add, (name, user.Auth.id, user.role, lifetime, mark))
        );
      let* () = sweep(request);
      Lwt.return(added != None);
    },
    remove_user: (request, user_id) =>
      Sql.run(request, ((module Db): Caqti_lwt.connection) =>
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

let sql_guests = (~lifetime) => {
  let sweep = Sql.sweeping(Sql.expired_guests);
  {
    guests:
      Sql.(
        sessions(~find=find_guest, ~remove=remove_guest, ((id, remaining)) =>
          ({Auth.id: id}, remaining)
        )
      ),
    start: (request, name, guest) => {
      let* () = Sql.exec(request, Sql.start_guest, (name, guest.Auth.id, lifetime));
      sweep(request);
    },
    renew: (request, name) =>
      Lwt.map(
        still => still != None,
        Sql.run(request, ((module Db): Caqti_lwt.connection) =>
          Db.find_opt(Sql.renew_guest, (name, lifetime))
        ),
      ),
  };
};
