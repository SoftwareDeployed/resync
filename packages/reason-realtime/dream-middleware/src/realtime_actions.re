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

/* Install the promise before invoking a handler that may yield. Only retain
   the final ack, not an effect or the submitted action. */
let in_memory = (receipts, ~mutation_name, ~action_id, run) => {
  let key = (mutation_name, action_id);
  switch (Hashtbl.find_opt(receipts, key)) {
  | Some(promise) => promise
  | None =>
    let (pending, wake) = Lwt.wait();
    Hashtbl.add(receipts, key, pending);
    Lwt.async(() => {
      let* result = Lwt.catch(run, exn => Lwt.return(Ack(Error(Printexc.to_string(exn)))));
      switch (result) {
      | NoAck => Hashtbl.remove(receipts, key)
      | Ack_after_commit(_) => Hashtbl.replace(receipts, key, Lwt.return(Ack(Ok(()))))
      | Ack(_) => Hashtbl.replace(receipts, key, Lwt.return(result))
      };
      Lwt.wakeup_later(wake, result);
      Lwt.return_unit;
    });
    pending;
  };
};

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
  let receipts = Hashtbl.create(128);

  let execute = (request, ~action_id, ~mutation_name, action) =>
    switch (dispatch_mutation, handle_mutation, handle_mutation_without_db) {
    | (None, None, Some(handler)) =>
      in_memory(receipts, ~mutation_name, ~action_id, () =>
        handler(broadcast, request, ~action_id, ~mutation_name, action)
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
