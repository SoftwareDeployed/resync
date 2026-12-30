open Lwt.Syntax

let deployed = Cloudflare_compat.parse (Sys.getenv_opt "RESYNC_CLOUDFLARE")
let digest s = Digestif.SHA256.(to_hex (digest_string s))

(* The Worker replaces this header. The origin must not be directly reachable.
   Never serialize the credential or take an identity from a browser cookie. *)
let identify request =
  if not deployed then Some "local"
  else
    match Dream.headers request "X-Resync-Visitor" with
    | [value] when String.length value = 64 &&
        String.for_all (function '0'..'9' | 'a'..'f' -> true | _ -> false) value ->
        Some (digest ("llm-chat:" ^ value))
    | _ -> None

let owner request = Option.get (identify request)

(* PostgreSQL identifiers are limited to 63 bytes including the 36-byte UUID.
   This public prefix is routing metadata, never an authorization credential. *)
let scope request = if deployed then String.sub (owner request) 0 26 ^ "_" else ""

let guard next request =
  match identify request with
  | None -> Dream.respond ~status:`Forbidden "Forbidden"
  | Some _ ->
      let* response = next request in
      if deployed then Dream.set_header response "Cache-Control" "private, no-store";
      Lwt.return response

let set_owner (module Db : Caqti_lwt.CONNECTION) visitor =
  let query = Caqti_request.Infix.(Caqti_type.string ->! Caqti_type.string)
      "SELECT set_config('resync.chat_owner', $1, true)" in
  let* result = Db.find query visitor in
  let* _ = Caqti_lwt.or_fail result in
  Lwt.return_unit

(* SET LOCAL cannot survive a return to either connection pool. SQL also
   explicitly filters by this setting, including for BYPASSRLS roles. *)
let transaction visitor ((module Db : Caqti_lwt.CONNECTION) as db) callback =
  let* started = Db.start () in
  let* () = Caqti_lwt.or_fail started in
  Lwt.catch (fun () ->
      let* () = set_owner db visitor in
      let* value = callback db in
      let* committed = Db.commit () in
      let* () = Caqti_lwt.or_fail committed in
      Lwt.return value)
    (fun exn -> let* _ = Db.rollback () in Lwt.fail exn)

let sql request callback =
  Dream.sql request (fun db -> transaction (owner request) db callback)

(* The middleware's ledger interface has no request parameter. Bind the
   authenticated owner to each use_db callback, not to a pooled connection. *)
let current = Lwt.new_key ()
let use_db request callback =
  let visitor = owner request in
  Dream.sql request (fun db -> Lwt.with_value current (Some visitor) (fun () -> callback db))

module Ledger : Action_store.S = struct
  let key visitor mutation_name action_id =
    if deployed then digest (visitor ^ ":" ^ mutation_name ^ ":" ^ action_id)
    else action_id

  let with_guard db ~mutation_name ~action_id callback =
    let visitor = Option.get (Lwt.get current) in
    Sql_action_store.with_guard db ~mutation_name ~action_id:(key visitor mutation_name action_id)
      (fun () ->
        (* The SQL ledger has already started a transaction. *)
        let* () = set_owner db visitor in
        if not deployed then callback ()
        else
          let open Mutation_result in
          let failed = Ack (Error "Mutation failed") in
          Lwt.catch (fun () ->
              let* result = callback () in
              Lwt.return (match result with Ack (Error _) -> failed | _ -> result))
            (fun _ -> Lwt.return failed))

  let record_failed db ~mutation_name ~action_id ~msg:_ =
    let visitor = Option.get (Lwt.get current) in
    Sql_action_store.record_failed db ~mutation_name ~action_id:(key visitor mutation_name action_id)
      ~msg:"Mutation failed"
end
