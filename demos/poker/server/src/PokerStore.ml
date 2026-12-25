(* Native only. The caller hashes each resume token before invoking this API.
   Only summaries and replay are suitable for returning to a seat. *)
open Lwt.Syntax
open Caqti_request.Infix

type t = (Caqti_lwt.connection, Caqti_error.t) Caqti_lwt_unix.Pool.t

let create url : t =
  let uri = Uri.of_string url in
  match Uri.scheme uri with
  | Some ("postgres" | "postgresql") ->
      let pool_config = Caqti_pool_config.create ~max_size:8 () in
      (match Caqti_lwt_unix.connect_pool ~pool_config uri with
       | Ok pool -> pool
       | Error _ -> failwith "Cannot create poker database pool")
  | _ -> invalid_arg "Poker requires a PostgreSQL DB_URL"

(* Keep credentials, checkpoints and driver diagnostics out of application logs. *)
let with_connection (pool : t) f =
  let* result = Caqti_lwt_unix.Pool.use (fun db ->
      let+ value = f db in Ok value) pool in
  match result with
  | Ok value -> Lwt.return value
  | Error _ -> Lwt.fail_with "Poker database connection failed"

let find (pool : t) query params =
  let* result =
    Caqti_lwt_unix.Pool.use
      (fun (module Db : Caqti_lwt.CONNECTION) -> Db.find query params)
      pool
  in
  match result with
  | Ok value -> Lwt.return value
  | Error _ -> Lwt.fail_with "Poker database request failed"

let check_query =
  Caqti_type.(unit ->! bool)
    {|
      SELECT has_function_privilege('river_room.save(jsonb)', 'EXECUTE')
         AND to_regclass('river_room.operations') IS NOT NULL
         AND has_function_privilege('txid_current()', 'EXECUTE')
         AND has_function_privilege('txid_status(bigint)', 'EXECUTE')
         AND NOT EXISTS (
           SELECT FROM (VALUES ('_resync_actions'), ('_resync_command_cursors')) AS ledger(name),
                       (VALUES ('SELECT'), ('INSERT'), ('UPDATE')) AS required(priv)
           WHERE NOT has_table_privilege(ledger.name, required.priv)
         )
         AND river_room.load('') IS NULL
         AND river_room.summaries('') = '[]'::jsonb
         AND river_room.replay('', 1) = '[]'::jsonb
    |}

let check pool =
  let* ready = find pool check_query () in
  if ready then Lwt.return_unit else Lwt.fail_with "Poker database is not ready"

let save_query =
  Caqti_type.(redacted string ->! int) "SELECT river_room.save($1::jsonb)"

let save_on (module Db : Caqti_lwt.CONNECTION) (change : Yojson.Safe.t) =
  let* result = Db.find save_query (Yojson.Safe.to_string change) in
  match result with
  | Ok value -> Lwt.return value
  | Error _ -> Lwt.fail_with "Poker journal write failed"

let save pool (change : Yojson.Safe.t) =
  find pool save_query (Yojson.Safe.to_string change)

let load_query =
  Caqti_type.(redacted string ->! redacted (option string))
    "SELECT river_room.load($1)::text"

let load pool digest =
  let+ row = find pool load_query digest in
  Option.map Yojson.Safe.from_string row

let summaries_query =
  Caqti_type.(redacted string ->! redacted string)
    "SELECT river_room.summaries($1)::text"

let summaries pool digest =
  let+ rows = find pool summaries_query digest in
  Yojson.Safe.from_string rows

let replay_query =
  Caqti_type.(t2 (redacted string) int ->! redacted string)
    "SELECT river_room.replay($1, $2::integer)::text"

let replay pool digest number =
  let+ rows = find pool replay_query (digest, number) in
  Yojson.Safe.from_string rows
