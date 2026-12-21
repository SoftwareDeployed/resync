/* Execution policy shared by both transports. No socket or ack encoding.
   A runtime owns its no-DB receipts; database stores own their transactions. */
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
type t = (Dream.request, Realtime_frame.mutation) => Lwt.t(Mutation_result.t);

let create = (
  ~broadcast: broadcast_fn,
  ~action_store: (module Action_store.S),
  ~use_db,
  ~handle_mutation: option(handle_mutation),
  ~handle_mutation_without_db: option(handle_mutation_without_db),
  ~dispatch_mutation: option(dispatch_mutation),
  ~validate_mutation,
): t => {
  module Store = (val action_store: Action_store.S);
  let receipts = In_memory_action_store.create();

  let execute = (request, ~action_id, ~mutation_name, action) =>
    switch (dispatch_mutation, handle_mutation, handle_mutation_without_db) {
    | (None, None, Some(handler)) =>
      /* The original owns the post-ack callback. A disconnected caller
         must not cancel a running write or invalidate the shared receipt.
         Unlike a rolled-back DB transaction, a no-DB exception is final. */
      In_memory_action_store.with_receipts(receipts, ~mutation_name, ~action_id, () =>
        Lwt.catch(
          () => Lwt.no_cancel(handler(broadcast, request, ~action_id, ~mutation_name, action)),
          exn => Lwt.return(Ack(Error(Printexc.to_string(exn)))),
        )
      )
    | _ =>
      let guarded = db =>
        Store.with_guard(db, ~mutation_name, ~action_id, () => {
          let dispatched = Option.bind(dispatch_mutation, dispatch =>
            dispatch(db, ~mutation_name, action)
          );
          switch (dispatched, handle_mutation) {
          | (Some(promise), _) =>
            let* result = promise;
            Lwt.return(Ack(result));
          | (None, Some(handler)) =>
            handler(broadcast, request, ~db, ~action_id, ~mutation_name, action)
          | (None, None) => Lwt.return(Ack(Error("Invalid mutation frame")))
          };
        });

      let record_exception = exn => {
        let msg = Printexc.to_string(exn);
        /* The original DB operation may have rolled back. Recording a
           failure is best effort; it must not mask the original error. */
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
      };
      Lwt.catch(() => use_db(request, guarded), record_exception);
    };

  (request, {Realtime_frame.action_id, mutation_name, action}) => {
    let* validation =
      switch (validate_mutation) {
      | None => Lwt.return(Ok(()))
      | Some(validate) => validate(request, action)
      };
    switch (validation) {
    | Error(reason) => Lwt.return(Ack(Error(reason)))
    | Ok(()) =>
      /* PostgreSQL UUID equality is case-insensitive. Keep the original
         spelling on the frame for the caller's ack correlation. */
      execute(request, ~action_id=String.lowercase_ascii(action_id), ~mutation_name, action)
    };
  };
};
