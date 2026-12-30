type run = (Action_claim.t, unit => Lwt.t(Mutation_result.t)) => Lwt.t(Mutation_result.t);
type authorize = unit => Lwt.t(result(Action_claim.scope, string));

let mutation: (
  ~authorize: authorize,
  ~action_id: string,
  ~mutation_name: string,
  ~action: Yojson.Basic.t,
  (Action_claim.t, 'handler) => Lwt.t(Mutation_result.t),
  'handler,
) => Lwt.t(Mutation_result.t);

/* One cursor per authenticated session, independent of the receipt cache.
   After restart restore from the authoritative state, not from receipts. */
type cursor;
let cursor: (~scope: Action_claim.scope, ~last_processed: int) => cursor;
let last_processed: cursor => int;
let matches_scope: (cursor, Action_claim.scope) => bool;
let command: (
  cursor,
  ~authorize: authorize,
  ~action_id: string,
  ~sequence: int,
  ~action: Yojson.Basic.t,
  run,
  unit => Lwt.t(Mutation_result.t),
) => Lwt.t(Mutation_result.t);
