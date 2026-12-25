/* Execution policy shared by socket and edge. No frame or ack encoding. */
open Lwt.Syntax;
open Mutation_result;
type broadcast_fn = (string, (~channel: string, string) => string) => Lwt.t(unit);
type db = (module Caqti_lwt.CONNECTION);
type handle_mutation =
  (broadcast_fn, Dream.request, ~db: db, ~action_id: string, ~mutation_name: string, Yojson.Basic.t) =>
    Lwt.t(Mutation_result.t);
type handle_mutation_without_db =
  (broadcast_fn, Dream.request, ~action_id: string, ~mutation_name: string, Yojson.Basic.t) =>
    Lwt.t(Mutation_result.t);
type dispatch_mutation =
  (db, ~mutation_name: string, Yojson.Basic.t) => option(Lwt.t(result(unit, string)));
type authorize_action = (
  Dream.request, ~channel: string, Yojson.Basic.t
) => Lwt.t(result(Action_claim.scope, string));
type t = (Dream.request, ~channel: string, Realtime_frame.mutation) => Lwt.t(Mutation_result.t);

type execution = {
  cursor: Action_guard.cursor,
  authorize: Action_guard.authorize,
  with_claim: (Action_claim.t, option(db) => Lwt.t(Mutation_result.t)) => Lwt.t(Mutation_result.t),
  apply: (option(db), Yojson.Basic.t) => Lwt.t(Mutation_result.t),
};

let command = (execution, {Realtime_frame.channel: _, action_id, sequence, action}) => {
  /* Keep the transaction connection local to this one invocation of the
     guard. A replay never calls apply. */
  let connection = ref(None);
  let run = (claim, handle) => execution.with_claim(claim, db => {
    connection := db;
    Lwt.finalize(handle, () => {connection := None; Lwt.return_unit});
  });
  Action_guard.command(execution.cursor, ~authorize=execution.authorize,
    ~action_id, ~sequence, ~action, run, () => execution.apply(connection^, action));
};

/* Only the old, unscoped contract supports out-of-transaction failure
   reporting. It must never be used to resolve an ambiguous scoped write. */
let legacy_db = (~action_store, ~use_db, request, ~mutation_name, ~action_id, handle) => {
  module Store = (val action_store: Action_store.S);
  let guarded = db => Store.with_guard(db, ~mutation_name, ~action_id, () => handle(db));
  Lwt.catch(() => use_db(request, guarded), exn => {
    let msg = Printexc.to_string(exn);
    let* () = Lwt.catch(
      () => {
        let* _ = use_db(request, db => {
          let* _ = Store.record_failed(db, ~mutation_name, ~action_id, ~msg);
          Lwt.return(Ack(Ok(())));
        });
        Lwt.return_unit;
      },
      error => {
        Printf.eprintf("[resync] failed to record mutation error: %s\n%!", Printexc.to_string(error));
        Lwt.return_unit;
      },
    );
    Lwt.return(Ack(Error(msg)));
  });
};

let create = (
  ~broadcast: broadcast_fn,
  ~action_store: (module Action_store.S),
  ~scoped_action_store: (module Action_store.Scoped),
  ~authorize_action: option(authorize_action),
  ~memory_receipt_capacity,
  ~memory_receipt_ttl,
  ~use_db,
  ~handle_mutation: option(handle_mutation),
  ~handle_mutation_without_db: option(handle_mutation_without_db),
  ~dispatch_mutation: option(dispatch_mutation),
  ~validate_mutation,
): t => {
  module Scoped = (val scoped_action_store: Action_store.Scoped);
  let receipts = In_memory_action_store.create(
    ~capacity=?memory_receipt_capacity, ~ttl=?memory_receipt_ttl, (),
  );

  (request, ~channel, {Realtime_frame.action_id, mutation_name, action}) => {
    let action_id = String.lowercase_ascii(action_id);
    let validate = () => switch (validate_mutation) {
    | None => Lwt.return(Ok(()))
    | Some(check) => check(request, action)
    };

    let handle_db = db => {
      let dispatched = Option.bind(dispatch_mutation, dispatch =>
        dispatch(db, ~mutation_name, action)
      );
      switch (dispatched, handle_mutation) {
      | (Some(promise), _) =>
        let* result = promise;
        Lwt.return(Ack(result));
      | (None, Some(handler)) => handler(broadcast, request, ~db, ~action_id, ~mutation_name, action)
      | (None, None) => Lwt.return(Ack(Error("Invalid mutation frame")))
      };
    };
    let memory_handler = switch (dispatch_mutation, handle_mutation, handle_mutation_without_db) {
    | (None, None, Some(handler)) =>
      Some(() => handler(broadcast, request, ~action_id, ~mutation_name, action))
    | _ => None
    };

    switch (authorize_action) {
    | Some(resolve) =>
      let authorize = () => {
        let* allowed = resolve(request, ~channel, action);
        switch (allowed) {
        | Error(_) => Lwt.return(allowed)
        | Ok(scope) =>
          let* valid = validate();
          Lwt.return(Result.map(() => scope, valid));
        };
      };
      switch (memory_handler) {
      | Some(handle) =>
        Action_guard.mutation(~authorize, ~action_id, ~mutation_name, ~action,
          In_memory_action_store.with_claim(receipts), handle)
      | None =>
        let run = (claim, handle) =>
          Lwt.catch(
            () => Lwt.no_cancel(use_db(request, db => Scoped.with_claim(db, claim, () => handle(db)))),
            _ => Lwt.return(NoAck),
          );
        Action_guard.mutation(~authorize, ~action_id, ~mutation_name, ~action, run, handle_db);
      };
    | None =>
      let* valid = validate();
      switch (valid, memory_handler) {
      | (Error(reason), _) => Lwt.return(Ack(Error(reason)))
      | (Ok(()), Some(handle)) =>
        In_memory_action_store.with_receipts(receipts, ~mutation_name, ~action_id, () =>
          Lwt.catch(handle, exn => Lwt.return(Ack(Error(Printexc.to_string(exn)))))
        )
      | (Ok(()), None) =>
        legacy_db(~action_store, ~use_db, request, ~mutation_name, ~action_id, handle_db)
      };
    };
  };
};
