/* Shared by memory, SQL and application-owned transactions. Neither the
   payload nor an authorization credential belongs in the receipt. */
module Json = Yojson.Basic;
type scope = {principal: string, resource: string};
type operation = Mutation(string) | Command(int);
type t = {
  scope_hash: string,
  action_id: string,
  mutation_name: string,
  request_hash: string,
  sequence: option(int),
  replay_only: bool,
  mutable replay_position: option(int),
};

let conflict = Mutation_result.Ack(Error("Action ID already used for another request"));
let unavailable = Mutation_result.Ack(Error("Action receipt unavailable; resync required"));
let replay_only = claim => {...claim, replay_only: true};

/* A business rejection can have exactly the same text as a conflict.
   Only the store knows whether a matching receipt was found. */
let confirm_replay = (claim, position) =>
  switch (claim.sequence) {
  | Some(n) when position >= n => claim.replay_position = Some(position)
  | _ => ()
  };

let digest = json =>
  Json.to_string(json) |> Digestif.SHA256.digest_string |> Digestif.SHA256.to_hex;

/* Json.sort orders object keys recursively, preserving array order and
   number types. Reject ambiguous duplicate names rather than relying on
   which occurrence a particular application decoder selects. */
let rec unambiguous = (json: Json.t) =>
  switch (json) {
  | `Assoc(fields) =>
    let rec check = (previous, rest) =>
      switch (rest) {
      | [] => true
      | [(name, value), ...tail] =>
        previous != Some(name) && unambiguous(value) && check(Some(name), tail)
      };
    check(None, fields);
  | `List(values) => List.for_all(unambiguous, values)
  | `Float(value) => Float.is_finite(value)
  | _ => true
  };

let scope_hash = scope =>
  digest(`List([`String(scope.principal), `String(scope.resource)]));

let make = (~scope, ~action_id, ~operation, ~action) => {
  let (kind, mutation_name, sequence) = switch (operation) {
  | Mutation(name) => (`String("mutation"), name, None)
  | Command(position) => (`List([`String("command"), `Int(position)]), "command", Some(position))
  };
  if (!UUID.isValidKey(action_id)) {
    Error("actionId must be a valid UUID");
  } else if (scope.principal == "" || scope.resource == "") {
    Error("Missing action scope");
  } else {
    let canonical = Json.sort(action);
    if (mutation_name == "" || !unambiguous(canonical)
        || Option.fold(~none=false, ~some=n => n <= 0, sequence)) {
      Error("Invalid action");
    } else {
      Ok({
        scope_hash: scope_hash(scope),
        action_id: String.lowercase_ascii(action_id),
        mutation_name,
        request_hash: digest(`List([kind, `String(mutation_name), canonical])),
        sequence,
        replay_only: false,
        replay_position: None,
      });
    };
  };
};
