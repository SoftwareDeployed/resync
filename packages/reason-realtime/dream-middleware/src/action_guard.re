open Lwt.Syntax;
open Mutation_result;
type run = (Action_claim.t, unit => Lwt.t(Mutation_result.t)) => Lwt.t(Mutation_result.t);
type authorize = unit => Lwt.t(result(Action_claim.scope, string));

/* A new authorization decision is required even for cached rejections.
   No receipt, request fingerprint or connection is consulted before it. */
let authorized = (~authorize: authorize, ~action_id, ~operation, ~action, dispatch) =>
  if (!UUID.isValidKey(action_id)) {
    Lwt.return(Ack(Error("actionId must be a valid UUID")));
  } else {
    let* allowed = authorize();
    switch (allowed) {
    | Error(reason) => Lwt.return(Ack(Error(reason)))
    | Ok(scope) =>
      switch (Action_claim.make(~scope, ~action_id, ~operation, ~action)) {
      | Error(reason) => Lwt.return(Ack(Error(reason)))
      | Ok(claim) => dispatch(scope, claim)
      }
    };
  };

let mutation = (~authorize, ~action_id, ~mutation_name, ~action, run, callback) =>
  authorized(~authorize, ~action_id, ~operation=Mutation(mutation_name), ~action,
    (_, claim) => run(claim, callback));

type cursor = {
  scope: Action_claim.scope,
  mutex: Lwt_mutex.t,
  mutable last: int,
  mutable uncertain: bool,
};
let cursor = (~scope, ~last_processed) => {
  if (last_processed < 0) {
    invalid_arg("Negative session sequence");
  };
  {scope, mutex: Lwt_mutex.create(), last: last_processed, uncertain: false};
};
let last_processed = cursor => cursor.last;
let matches_scope = (cursor, scope) => cursor.scope == scope;

let command = (cursor, ~authorize, ~action_id, ~sequence, ~action, run: run, callback) =>
  Lwt.no_cancel(Lwt_mutex.with_lock(cursor.mutex, () =>
    authorized(
      ~authorize, ~action_id, ~operation=Command(sequence), ~action,
      (scope, claim) =>
        if (!matches_scope(cursor, scope)) {
          Lwt.return(Ack(Error("Not authorized for this session")));
        } else if (cursor.uncertain) {
          Lwt.return(Action_claim.unavailable);
        } else if (sequence <= cursor.last) {
          run(Action_claim.replay_only(claim), () => Lwt.return(Action_claim.unavailable));
        } else if (sequence != cursor.last + 1) {
          Lwt.return(Action_claim.unavailable);
        } else {
          /* An overlapping attachment may already have settled this position.
             Never infer a matching replay from the acknowledgement text. */
          let started = ref(false);
          cursor.uncertain = true;
          let* result = run(claim, () => {
            started := true;
            callback();
          });
          switch (result) {
          | NoAck => ()
          | Ack(_) | Ack_after_commit(_) =>
            cursor.last = started^ ? sequence :
              Option.value(claim.replay_position, ~default=cursor.last);
            cursor.uncertain = false;
          };
          Lwt.return(result);
        },
    )
  ));
