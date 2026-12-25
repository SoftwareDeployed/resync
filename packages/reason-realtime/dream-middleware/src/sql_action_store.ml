open Lwt.Syntax

module T = Caqti_type
open Mutation_result

let log fmt =
  Printf.ksprintf
    (fun message ->
      Printf.eprintf "[resync-sql %.6f] %s\n%!" (Unix.gettimeofday ()) message)
    fmt

let table_name mutation_name = "_resync_actions_" ^ mutation_name

let truncate_msg msg =
  if String.length msg > 4096 then String.sub msg 0 4096 else msg

let local_error msg =
  Caqti_error.request_failed
    ~uri:(Uri.of_string "")
    ~query:"resync action ledger"
    (Caqti_error.Msg msg)

let best_effort_rollback (module Db : Caqti_lwt.CONNECTION) =
  Lwt.catch
    (fun () ->
       let* _ = Db.rollback () in
       Lwt.return_unit)
    (fun _ -> Lwt.return_unit)

let return_error_after_rollback db error =
  let* () = best_effort_rollback db in
  Lwt.return (Error error)

let exec_unit (module Db : Caqti_lwt.CONNECTION) sql =
  let query =
    Caqti_request.Infix.(T.unit ->. T.unit) sql
  in
  Db.exec query ()

let exec_steps db sqls =
  let rec loop = function
    | [] -> Lwt.return (Ok ())
    | sql :: rest ->
        let* result = exec_unit db sql in
        (match result with
         | Ok () -> loop rest
         | Error err -> Lwt.return (Error err))
  in
  loop sqls

let is_safe_identifier_suffix value =
  String.length value > 0
  &&
  String.for_all
    (function
      | 'a' .. 'z' | 'A' .. 'Z' | '0' .. '9' | '_' -> true
      | _ -> false)
    value

type storage =
  | Per_mutation_table of {
      table : string;
      action_id_expr : string;
    }
  | Generic_table of {
      action_id_expr : string;
    }

type check_result =
  [ `Already_ok
  | `Already_failed of string
  | `New
  ]

let storage_label = function
  | Per_mutation_table { table; _ } -> "per_mutation:" ^ table
  | Generic_table _ -> "generic:_resync_actions"

let mutation_label ~mutation_name ~action_id =
  Printf.sprintf "mutation=%s action=%s" mutation_name action_id

let table_exists (module Db : Caqti_lwt.CONNECTION) table =
  let query =
    Caqti_request.Infix.(
      T.string ->! T.string
    ) "SELECT COALESCE(to_regclass($1)::text, '')"
  in
  let* result = Db.find query table in
  match result with
  | Ok "" -> Lwt.return (Ok false)
  | Ok _ -> Lwt.return (Ok true)
  | Error err -> Lwt.return (Error err)

(* Even CREATE TABLE IF NOT EXISTS requires CREATE on the schema. A runtime
   role only needs DML on a migrated ledger. Preserve the existing bootstrap
   path for missing or older ledgers, without running DDL on every write. *)
let ensure_ledger (module Db : Caqti_lwt.CONNECTION) table migrate =
  let query =
    Caqti_request.Infix.(T.string ->! T.bool)
      {|SELECT count(*) FILTER (
                 WHERE attname IN ('action_id', 'error_message')
                    OR (attname = 'status' AND attnotnull)
                    OR (attname = 'processed_at' AND attnotnull AND atthasdef)
               ) = 4
           AND ($1 <> '_resync_actions'
                OR count(*) FILTER (WHERE attname = 'mutation_name' AND attnotnull) = 1)
          FROM pg_catalog.pg_attribute
         WHERE attrelid = to_regclass($1) AND attnum > 0 AND NOT attisdropped|}
  in
  let* ready = Db.find query table in
  match ready with
  | Ok true -> Lwt.return (Ok ())
  | Ok false -> migrate ()
  | Error err -> Lwt.return (Error err)

let ensure_status_columns db table =
  let sql template = Printf.sprintf template table in
  exec_steps db
    [
      sql "ALTER TABLE %s ADD COLUMN IF NOT EXISTS status text DEFAULT 'ok'";
      sql "UPDATE %s SET status = 'ok' WHERE status IS NULL";
      sql "ALTER TABLE %s ALTER COLUMN status SET DEFAULT 'ok'";
      sql "ALTER TABLE %s ALTER COLUMN status SET NOT NULL";
      sql
        "ALTER TABLE %s ADD COLUMN IF NOT EXISTS processed_at timestamptz DEFAULT NOW()";
      sql "UPDATE %s SET processed_at = NOW() WHERE processed_at IS NULL";
      sql "ALTER TABLE %s ALTER COLUMN processed_at SET DEFAULT NOW()";
      sql "ALTER TABLE %s ALTER COLUMN processed_at SET NOT NULL";
      sql "ALTER TABLE %s ADD COLUMN IF NOT EXISTS error_message text";
    ]

let ensure_mutation_name_column db =
  exec_steps db
    [
      "ALTER TABLE _resync_actions ADD COLUMN IF NOT EXISTS mutation_name text DEFAULT ''";
      "UPDATE _resync_actions SET mutation_name = '' WHERE mutation_name IS NULL";
      "ALTER TABLE _resync_actions ALTER COLUMN mutation_name SET DEFAULT ''";
      "ALTER TABLE _resync_actions ALTER COLUMN mutation_name SET NOT NULL";
    ]

let ensure_generic_table db =
  let* created =
    exec_steps db
      [
        "CREATE TABLE IF NOT EXISTS _resync_actions (action_id text PRIMARY KEY, mutation_name text NOT NULL DEFAULT '', status text NOT NULL DEFAULT 'ok', processed_at timestamptz NOT NULL DEFAULT NOW(), error_message text)";
      ]
  in
  match created with
  | Error err -> Lwt.return (Error err)
  | Ok () ->
    let* mutation_name = ensure_mutation_name_column db in
    match mutation_name with
    | Error err -> Lwt.return (Error err)
    | Ok () -> ensure_status_columns db "_resync_actions"

let ensure_per_mutation_table db table =
  let* created =
    exec_steps db
      [
        Printf.sprintf
          "CREATE TABLE IF NOT EXISTS %s (action_id text PRIMARY KEY)"
          table;
      ]
  in
  match created with
  | Error err -> Lwt.return (Error err)
  | Ok () -> ensure_status_columns db table

let action_id_expr (module Db : Caqti_lwt.CONNECTION) table =
  let query =
    Caqti_request.Infix.(
      T.string ->! T.string
    ) "SELECT atttypid::regtype::text FROM pg_catalog.pg_attribute WHERE attrelid = to_regclass($1) AND attname = 'action_id' AND NOT attisdropped"
  in
  let* result = Db.find query table in
  match result with
  | Ok "uuid" -> Lwt.return (Ok "$1::uuid")
  | Ok _ -> Lwt.return (Ok "$1")
  | Error err -> Lwt.return (Error err)

let resolve_storage db ~mutation_name =
  let per_mutation_table =
    if is_safe_identifier_suffix mutation_name then Some (table_name mutation_name) else None
  in
  let* generic_exists = table_exists db "_resync_actions" in
  match generic_exists with
  | Ok true ->
    let* ensured = ensure_ledger db "_resync_actions" (fun () -> ensure_generic_table db) in
    (match ensured with
     | Error err -> Lwt.return (Error (`Caqti err))
     | Ok () ->
       let* action_id_expr = action_id_expr db "_resync_actions" in
       (match action_id_expr with
        | Error err -> Lwt.return (Error (`Caqti err))
        | Ok action_id_expr -> Lwt.return (Ok (Generic_table { action_id_expr }))))
  | Error err -> Lwt.return (Error (`Caqti err))
  | Ok false ->
    match per_mutation_table with
    | Some table ->
      let* ensured = ensure_ledger db table (fun () -> ensure_per_mutation_table db table) in
      (match ensured with
       | Error err -> Lwt.return (Error (`Caqti err))
       | Ok () ->
         let* action_id_expr = action_id_expr db table in
         (match action_id_expr with
          | Error err -> Lwt.return (Error (`Caqti err))
          | Ok action_id_expr -> Lwt.return (Ok (Per_mutation_table { table; action_id_expr }))))
    | None ->
      Lwt.return
        (Error
           (`Msg
              (Printf.sprintf
                 "No action ledger table found for mutation %S. Expected _resync_actions or %s."
                 mutation_name
                 (match per_mutation_table with Some table -> table | None -> "<invalid mutation table name>"))))

(* UUID columns already normalize case and have a usable PK. On text,
   check for pre-upgrade spellings before inserting the canonical key;
   concurrent new writers still serialize on ON CONFLICT. *)
let canonical id = if UUID.isValidKey id then String.lowercase_ascii id else id

let predicate expr id =
  if expr = "$1" && UUID.isValidKey id then "lower(action_id) = lower($1)"
  else "action_id = " ^ expr

let unless_present table expr id =
  if expr = "$1" && UUID.isValidKey id then
    Printf.sprintf "WHERE NOT EXISTS (SELECT FROM %s WHERE %s)" table (predicate expr id)
  else ""

let check (module Db : Caqti_lwt.CONNECTION) storage ~mutation_name ~action_id =
  log "check.begin %s storage=%s"
    (mutation_label ~mutation_name ~action_id) (storage_label storage);
  let* result =
    match storage with
    | Per_mutation_table { table; action_id_expr } ->
      let query =
        Caqti_request.Infix.(
          T.string ->? T.(t2 string (option string))
        ) (Printf.sprintf "SELECT status, error_message FROM %s WHERE %s" table (predicate action_id_expr action_id))
      in
      Db.find_opt query action_id
    | Generic_table { action_id_expr } ->
      let query =
        Caqti_request.Infix.(
          T.(t2 string string) ->? T.(t2 string (option string))
        ) (Printf.sprintf "SELECT status, error_message FROM _resync_actions WHERE %s AND mutation_name = $2"
             (predicate action_id_expr action_id))
      in
      Db.find_opt query (action_id, mutation_name)
  in
  match result with
  | Error err ->
    log "check.error %s error=%s"
      (mutation_label ~mutation_name ~action_id) (Caqti_error.show err);
    Lwt.return (Error err)
  | Ok None ->
    log "check.end %s result=new" (mutation_label ~mutation_name ~action_id);
    Lwt.return (Ok `New)
  | Ok (Some ("ok", _)) ->
    log "check.end %s result=already_ok"
      (mutation_label ~mutation_name ~action_id);
    Lwt.return (Ok `Already_ok)
  | Ok (Some ("failed", Some msg)) ->
    log "check.end %s result=already_failed"
      (mutation_label ~mutation_name ~action_id);
    Lwt.return (Ok (`Already_failed msg))
  | Ok (Some ("failed", None)) ->
    log "check.end %s result=already_failed_empty"
      (mutation_label ~mutation_name ~action_id);
    Lwt.return (Ok (`Already_failed ""))
  | Ok (Some (_, _)) ->
    log "check.end %s result=unknown_status_new"
      (mutation_label ~mutation_name ~action_id);
    Lwt.return (Ok `New)

let claim_action (module Db : Caqti_lwt.CONNECTION) storage ~mutation_name ~action_id =
  let action_id = canonical action_id in
  match storage with
  | Per_mutation_table { table; action_id_expr } ->
      Caqti_request.Infix.(T.string ->? T.int64)
        (Printf.sprintf
           "INSERT INTO %s (action_id, status, error_message) SELECT %s, 'ok', NULL %s ON CONFLICT (action_id) DO NOTHING RETURNING txid_current()"
           table action_id_expr (unless_present table action_id_expr action_id))
      |> fun query -> Db.find_opt query action_id
  | Generic_table { action_id_expr } ->
      Caqti_request.Infix.(T.(t2 string string) ->? T.int64)
        (Printf.sprintf
           "INSERT INTO _resync_actions (action_id, mutation_name, status, error_message) SELECT %s, $2, 'ok', NULL %s ON CONFLICT (action_id) DO NOTHING RETURNING txid_current()"
           action_id_expr (unless_present "_resync_actions" action_id_expr action_id))
      |> fun query -> Db.find_opt query (action_id, mutation_name)

let update_status (module Db : Caqti_lwt.CONNECTION) storage ~mutation_name ~action_id ~status ~error_message =
  let action_id = canonical action_id in
  match storage with
  | Per_mutation_table { table; action_id_expr } ->
      Caqti_request.Infix.(
        T.(t3 string string (option string)) ->. T.unit
      )
        (Printf.sprintf
           "UPDATE %s SET status = $2, error_message = $3, processed_at = NOW() WHERE action_id = %s"
           table action_id_expr)
      |> fun query -> Db.exec query (action_id, status, error_message)
  | Generic_table { action_id_expr } ->
      Caqti_request.Infix.(
        T.(t4 string string string (option string)) ->. T.unit
      )
        (Printf.sprintf "UPDATE _resync_actions SET status = $3, error_message = $4, processed_at = NOW() WHERE action_id = %s AND mutation_name = $2"
           action_id_expr)
      |> fun query -> Db.exec query (action_id, mutation_name, status, error_message)

let record_failure_status (module Db : Caqti_lwt.CONNECTION) storage ~mutation_name ~action_id ~error_message =
  let action_id = canonical action_id in
  match storage with
  | Per_mutation_table { table; action_id_expr } ->
      Caqti_request.Infix.(
        T.(t2 string (option string)) ->. T.unit
      )
        (Printf.sprintf
           "INSERT INTO %s (action_id, status, error_message) SELECT %s, 'failed', $2 %s ON CONFLICT (action_id) DO NOTHING"
           table action_id_expr (unless_present table action_id_expr action_id))
      |> fun query -> Db.exec query (action_id, error_message)
  | Generic_table { action_id_expr } ->
      Caqti_request.Infix.(
        T.(t3 string string (option string)) ->. T.unit
      )
        (Printf.sprintf
           "INSERT INTO _resync_actions (action_id, mutation_name, status, error_message) SELECT %s, $2, 'failed', $3 %s ON CONFLICT (action_id) DO NOTHING"
           action_id_expr (unless_present "_resync_actions" action_id_expr action_id))
      |> fun query -> Db.exec query (action_id, mutation_name, error_message)

let record_failed (module Db : Caqti_lwt.CONNECTION) ~mutation_name ~action_id ~msg =
  let truncated = truncate_msg msg in
  log "record_failed.begin %s" (mutation_label ~mutation_name ~action_id);
  let db_module = (module Db : Caqti_lwt.CONNECTION) in
  (* Clear any leaked aborted transaction before touching the action ledger. *)
  log "record_failed.rollback_before.begin %s"
    (mutation_label ~mutation_name ~action_id);
  let* () = best_effort_rollback db_module in
  log "record_failed.rollback_before.end %s"
    (mutation_label ~mutation_name ~action_id);
  log "record_failed.resolve_storage.begin %s"
    (mutation_label ~mutation_name ~action_id);
  let* storage = resolve_storage db_module ~mutation_name in
  match storage with
  | Ok storage ->
    log "record_failed.resolve_storage.end %s storage=%s"
      (mutation_label ~mutation_name ~action_id) (storage_label storage);
    log "record_failed.write.begin %s"
      (mutation_label ~mutation_name ~action_id);
    let* result =
      record_failure_status db_module storage ~mutation_name ~action_id ~error_message:(Some truncated)
    in
    (match result with
     | Ok () ->
       log "record_failed.write.end %s"
         (mutation_label ~mutation_name ~action_id);
       Lwt.return (Ok ())
     | Error err ->
       log "record_failed.write.error %s error=%s"
         (mutation_label ~mutation_name ~action_id) (Caqti_error.show err);
       return_error_after_rollback db_module err)
  | Error (`Caqti err) ->
    log "record_failed.resolve_storage.error %s error=%s"
      (mutation_label ~mutation_name ~action_id) (Caqti_error.show err);
    return_error_after_rollback db_module err
  | Error (`Msg msg) ->
    log "record_failed.resolve_storage.error %s error=%s"
      (mutation_label ~mutation_name ~action_id) msg;
    Lwt.return (Error (local_error msg))

(* Caqti can reconnect while sending COMMIT. On a fresh connection that
   command succeeds without committing anything. Confirm the transaction
   that inserted the claim, not a later successful retry of the same key. *)
let confirmed =
  Caqti_request.Infix.(T.int64 ->! T.bool)
    "SELECT coalesce(txid_status($1) = 'committed', false)"

(* Both APIs use this transaction. A claim precedes the handler savepoint;
   rejection rolls back just the handler and persists the business result.
   A failed COMMIT can mean a lost response, not a failed transaction. *)
let transaction ((module Db : Caqti_lwt.CONNECTION) as db)
    ~claim ~reject ~on_exception ~on_error callback =
  let exec sql = Lwt.bind (exec_unit db sql) Caqti_lwt.or_fail in
  let rollback result =
    let* () = best_effort_rollback db in
    Lwt.return result
  in
  let commit xid result =
    Lwt.catch
      (fun () ->
        let* () = Lwt.bind (Db.commit ()) Caqti_lwt.or_fail in
        let* committed = Lwt.bind (Db.find confirmed xid) Caqti_lwt.or_fail in
        Lwt.return (if committed then result else NoAck))
      (fun _ -> rollback NoAck)
  in
  Lwt.no_cancel (Lwt.catch (fun () ->
    let* () = Lwt.bind (Db.start ()) Caqti_lwt.or_fail in
    let* decision = claim () in
    match decision with
    | `Replay result -> rollback result
    | `Claimed xid ->
      let* () = exec "SAVEPOINT resync_action_handler" in
      let* result = Lwt.catch callback on_exception in
      match result with
      | NoAck -> rollback NoAck
      | Ack (Error msg) ->
        let* () = exec "ROLLBACK TO SAVEPOINT resync_action_handler" in
        let* () = reject msg in
        commit xid result
      | Ack (Ok ()) | Ack_after_commit _ ->
        let* () = exec "RELEASE SAVEPOINT resync_action_handler" in
        commit xid result)
    (fun exn -> rollback (on_error exn)))

let load_cursor db ~scope =
  let* last_processed = Scoped_receipts.last_processed db (Action_claim.scope_hash scope) in
  Lwt.return (Action_guard.cursor ~scope ~last_processed)

let with_claim db claim callback =
  transaction db
    ~claim:(fun () -> Scoped_receipts.claim db claim)
    ~reject:(Scoped_receipts.reject db claim)
    ~on_exception:(fun _ -> Lwt.return NoAck)
    ~on_error:(fun _ -> NoAck)
    callback

let with_guard db ~mutation_name ~action_id callback =
  let error msg = Lwt.return (Ack (Error msg)) in
  let* () = best_effort_rollback db in
  let* storage = resolve_storage db ~mutation_name in
  match storage with
  | Error (`Caqti err) -> error (Caqti_error.show err)
  | Error (`Msg msg) -> error msg
  | Ok storage ->
    let claim () =
      let* inserted = Lwt.bind (claim_action db storage ~mutation_name ~action_id) Caqti_lwt.or_fail in
      match inserted with
      | Some xid -> Lwt.return (`Claimed xid)
      | None ->
        let* replay = Lwt.bind (check db storage ~mutation_name ~action_id) Caqti_lwt.or_fail in
        Lwt.return (`Replay (match replay with
          | `Already_ok -> Ack (Ok ())
          | `Already_failed msg -> Ack (Error msg)
          | `New -> Action_claim.unavailable))
    in
    let reject msg =
      Lwt.bind (update_status db storage ~mutation_name ~action_id
        ~status:"failed" ~error_message:(Some (truncate_msg msg))) Caqti_lwt.or_fail
    in
    transaction db ~claim ~reject
      ~on_exception:(fun exn -> error (Printexc.to_string exn))
      ~on_error:(function
        | Caqti_error.Exn err -> Ack (Error (Caqti_error.show err))
        | _ -> NoAck)
      callback
