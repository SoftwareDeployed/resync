/* Only a server authorization decision may supply these two values. */
type scope = {principal: string, resource: string};
type operation = Mutation(string) | Command(int);
type t = pri {
  scope_hash: string,
  action_id: string,
  mutation_name: string,
  request_hash: string,
  sequence: option(int),
  replay_only: bool,
  mutable replay_position: option(int),
};

let scope_hash: scope => string;
let make: (
  ~scope: scope,
  ~action_id: string,
  ~operation: operation,
  ~action: Yojson.Basic.t,
) => result(t, string);
let replay_only: t => t;
/* For a matching command receipt only, report the authoritative position. */
let confirm_replay: (t, int) => unit;
let conflict: Mutation_result.t;
let unavailable: Mutation_result.t;
