open Lwt.Syntax

let deployed = Cloudflare_compat.parse (Sys.getenv_opt "RESYNC_CLOUDFLARE")
let digest s = Digestif.SHA256.(to_hex (digest_string s))

(* Cloudflare injects the application ID at runtime. RESYNC_CLOUDFLARE also
   enables local routing previews, so it cannot identify production. *)
let hosted =
  match Sys.getenv_opt "CLOUDFLARE_APPLICATION_ID" with
  | Some id -> String.trim id <> ""
  | None -> false

(* Starting or forking a chat makes a stranger a guest, and chats belong to a
   guest. Nobody can sign in yet, so nothing has to move to an account. A local
   preview runs on http, where a browser does not keep a Secure cookie. *)
let session =
  AuthSession.middleware ~store:AuthSession.Sql ~cookie:"llm-chat.session"
    ?secure:(if hosted then Some true else None)
    ~guests:(fun _ _ _ -> Lwt.return_unit) ()

(* Every answer depends on who asks, so no cache may keep one. *)
let guard next =
  session (fun request ->
      let* response = next request in
      Dream.set_header response "Cache-Control" "private, no-store";
      Lwt.return response)

(* Whose chats a request is about, or nobody for a stranger. Hashed, because
   only the first 26 characters fit into a channel name, and ids can begin
   alike. The model's provider sees it too. *)
let owner request =
  Option.map (fun id -> digest ("llm-chat:" ^ id)) (Auth.id_of (AuthSession.state request))

(* Raises for a stranger, so ask [owner] first. *)
let owner_exn request = Option.get (owner request)

(* PostgreSQL identifiers are limited to 63 bytes including the 36-byte UUID.
   This public prefix is routing metadata, never an authorization credential. *)
let scope request =
  match owner request with
  | Some owner -> String.sub owner 0 26 ^ "_"
  | None -> ""

let set_owner (module Db : Caqti_lwt.CONNECTION) visitor =
  let query = Caqti_request.Infix.(Caqti_type.string ->! Caqti_type.string)
      "SELECT set_config('resync.chat_owner', $1, true)" in
  let* result = Db.find query visitor in
  let* _ = Caqti_lwt.or_fail result in
  Lwt.return_unit

(* SET LOCAL cannot survive a return to either connection pool. SQL also
   explicitly filters by this setting, including for BYPASSRLS roles. *)
let transaction owner ((module Db : Caqti_lwt.CONNECTION) as db) callback =
  let* started = Db.start () in
  let* () = Caqti_lwt.or_fail started in
  Lwt.catch (fun () ->
      let* () = match owner with Some owner -> set_owner db owner | None -> Lwt.return_unit in
      let* value = callback db in
      let* committed = Db.commit () in
      let* () = Caqti_lwt.or_fail committed in
      Lwt.return value)
    (fun exn -> let* _ = Db.rollback () in Lwt.fail exn)

let sql request callback =
  let owner = owner_exn request in
  Dream.sql request (fun db -> transaction (Some owner) db callback)

(* For a shared link, which anybody may open. It reaches no chat, because no
   chat is without an owner. *)
let sql_for_anybody request callback =
  Dream.sql request (fun db -> transaction None db callback)

(* The middleware's ledger interface has no request parameter. Bind the
   authenticated owner to each use_db callback, not to a pooled connection. *)
let current = Lwt.new_key ()
let use_db request callback =
  let visitor = owner_exn request in
  Dream.sql request (fun db -> Lwt.with_value current (Some visitor) (fun () -> callback db))

module Ledger : Action_store.S = struct
  let key visitor mutation_name action_id =
    digest (visitor ^ ":" ^ mutation_name ^ ":" ^ action_id)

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
