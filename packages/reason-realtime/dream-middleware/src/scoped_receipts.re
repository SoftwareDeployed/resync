/* DML only, inside Sql_action_store.transaction. The migrated generic
   ledger has a single uniqueness boundary across all operations. */
open Lwt.Syntax;
open Mutation_result;
module T = Caqti_type;
module Q = Caqti_request.Infix;

let tombstone = Q.(T.string ->! T.bool)(
  {|SELECT EXISTS (SELECT FROM _resync_actions
      WHERE scope_hash = '' AND lower(action_id::text) = $1)|},
);
let insert = Q.(T.(t4(string, string, string, string)) ->? T.int64)(
  {|INSERT INTO _resync_actions (scope_hash, action_id, mutation_name, request_hash, status)
    VALUES ($1, $2, $3, $4, 'ok')
    ON CONFLICT (scope_hash, action_id) DO NOTHING RETURNING txid_current()|},
);
let lookup = Q.(T.(t2(string, string)) ->? T.(t3(string, string, option(string))))(
  {|SELECT request_hash, status, error_message FROM _resync_actions
    WHERE scope_hash = $1 AND action_id = $2|},
);
let failure = Q.(T.(t4(string, string, string, string)) ->! T.bool)(
  {|UPDATE _resync_actions SET status = 'failed', error_message = $4
    WHERE scope_hash = $1 AND action_id = $2 AND request_hash = $3
    RETURNING true|},
);

/* The current position is session state, not a history of commands.
   Reserve it before the handler savepoint so rejection consumes a position
   but an aborted transaction consumes neither position nor receipt. */
let current = Q.(T.string ->? T.int)(
  "SELECT last_processed FROM _resync_command_cursors WHERE scope_hash = $1",
);
let first = Q.(T.string ->? T.bool)(
  {|INSERT INTO _resync_command_cursors (scope_hash, last_processed)
    VALUES ($1, 1) ON CONFLICT DO NOTHING RETURNING true|},
);
let advance = Q.(T.(t2(string, int)) ->? T.bool)(
  {|UPDATE _resync_command_cursors SET last_processed = $2
    WHERE scope_hash = $1 AND last_processed = $2 - 1 RETURNING true|},
);
let last_processed = (module Db: Caqti_lwt.CONNECTION, scope_hash) => {
  let* value = Lwt.bind(Db.find_opt(current, scope_hash), Caqti_lwt.or_fail);
  Lwt.return(Option.value(value, ~default=0));
};

let claim = (module Db: Caqti_lwt.CONNECTION, claim: Action_claim.t) => {
  let {Action_claim.scope_hash, action_id, mutation_name, request_hash, sequence, replay_only, _} = claim;
  let* legacy = Lwt.bind(Db.find(tombstone, action_id), Caqti_lwt.or_fail);
  if (legacy) {
    Lwt.return(`Replay(Action_claim.unavailable));
  } else {
    let* fresh =
      replay_only
        ? Lwt.return_none
        : Lwt.bind(Db.find_opt(insert, (scope_hash, action_id, mutation_name, request_hash)),
                   Caqti_lwt.or_fail);
    switch (fresh) {
    | Some(xid) =>
      let* reserved = switch (sequence) {
      | None => Lwt.return_some(true)
      | Some(1) => Lwt.bind(Db.find_opt(first, scope_hash), Caqti_lwt.or_fail)
      | Some(n) => Lwt.bind(Db.find_opt(advance, (scope_hash, n)), Caqti_lwt.or_fail)
      };
      Lwt.return(reserved == Some(true) ? `Claimed(xid) : `Replay(Action_claim.unavailable));
    | None =>
      /* A competing insert blocks on the PK. Read in a separate statement
         so READ COMMITTED sees the winner even after a long wait. */
      let* receipt = Lwt.bind(Db.find_opt(lookup, (scope_hash, action_id)), Caqti_lwt.or_fail);
      let matching = result => {
        let* () = switch (sequence) {
        | Some(_) when !replay_only =>
          let* position = last_processed((module Db), scope_hash);
          Action_claim.confirm_replay(claim, position);
          Lwt.return_unit;
        | _ => Lwt.return_unit
        };
        Lwt.return(result);
      };
      let* replay = switch (receipt) {
      | Some((hash, _, _)) when hash != request_hash => Lwt.return(Action_claim.conflict)
      | Some((_, "ok", _)) => matching(Ack(Ok(())))
      | Some((_, "failed", Some(message))) => matching(Ack(Error(message)))
      | _ => Lwt.return(Action_claim.unavailable)
      };
      Lwt.return(`Replay(replay));
    };
  };
};

let reject = (module Db: Caqti_lwt.CONNECTION, claim: Action_claim.t, message) => {
  let* _ = Lwt.bind(
    Db.find(failure, (claim.scope_hash, claim.action_id, claim.request_hash, message)),
    Caqti_lwt.or_fail,
  );
  Lwt.return_unit;
};
