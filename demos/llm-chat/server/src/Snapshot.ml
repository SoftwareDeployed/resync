open Lwt.Syntax
open Caqti_request.Infix

(* Only the server reads the source conversation. Never accept a transcript,
   role or owner from the share/fork request. *)
let publish =
  Caqti_type.(t2 string string ->? int) {|
    INSERT INTO chat_snapshots (token_hash, thread_id, expires_at, transcript)
    SELECT $1, t.id, t.created_at + interval '24 hours',
      jsonb_agg(jsonb_build_object('role', m.role, 'content', m.content)
                ORDER BY m.created_at, m.id)
    FROM threads t JOIN messages m ON (m.owner_key, m.thread_id) = (t.owner_key, t.id)
    WHERE t.id = $2::uuid AND t.owner_key = current_setting('resync.chat_owner')
      AND t.created_at > now() - interval '24 hours'
    GROUP BY t.owner_key, t.id
    RETURNING 1
  |}

let set_hash = Caqti_type.(string ->! string)
  "SELECT set_config('resync.snapshot_hash', $1, true)"

let read = Caqti_type.(string ->? redacted string) {|
  SELECT transcript::text FROM chat_snapshots WHERE token_hash = $1 AND expires_at > now()
|}

(* Preserve turn order with distinct timestamps, even inside one transaction.
   Both inserts use the reader's owner default and generate fresh UUIDs. *)
let copy = Caqti_type.(string ->? string) {|
  WITH source AS (
    SELECT transcript FROM chat_snapshots WHERE token_hash = $1 AND expires_at > now()
  ), fork AS (
    INSERT INTO threads (title) SELECT 'Forked conversation' FROM source RETURNING id
  ), copied AS (
    INSERT INTO messages (thread_id, role, content, created_at)
    SELECT fork.id, msg->>'role', msg->>'content',
      now() - (jsonb_array_length(transcript) - pos) * interval '1 microsecond'
    FROM fork CROSS JOIN source CROSS JOIN LATERAL
      jsonb_array_elements(transcript) WITH ORDINALITY AS items(msg, pos)
  ) SELECT id::text FROM fork
|}

(* The link stays on this site. With "no-referrer" a browser would send
   "Origin: null" with the fork button, which looks like another site. *)
let headers = ["Cache-Control", "private, no-store"; "Referrer-Policy", "same-origin";
               "X-Robots-Tag", "noindex, nofollow, noarchive"]
let missing () = Dream.respond ~headers ~status:`Not_Found "Snapshot unavailable or expired."
let create ~id =
  AuthSession.same_origin (AuthSession.require_guest_or_user (fun _ request ->
    let token = Dream.to_base64url (Dream.random 32) in
    let* saved = Visitor.sql request (fun (module Db : Caqti_lwt.CONNECTION) ->
      let* result = Db.find_opt publish (Visitor.digest token, ThreadId.toString id) in
      Caqti_lwt.or_fail result) in
    match saved with
    | None -> missing ()
    | Some _ -> Dream.respond ~headers (RouteHandles.SharedChat.href ~token:(Option.get (SnapshotToken.parse token)) ())))

let with_snapshot sql query ~token request =
  let hash = Visitor.digest (SnapshotToken.toString token) in
  sql request (fun (module Db : Caqti_lwt.CONNECTION) ->
    let* result = Db.find set_hash hash in
    let* _ = Caqti_lwt.or_fail result in
    let* result = Db.find_opt query hash in
    Caqti_lwt.or_fail result)

let show token transcript =
  let open Yojson.Safe.Util in
  let message item =
    let role = if member "role" item = `String "user" then "user" else "assistant" in
    let content = member "content" item |> to_string |> Dream.html_escape in
    Printf.sprintf {|<div class="message message--%s snapshot-text" data-role="%s">%s</div>|}
      role role content
  in
  let messages = Yojson.Safe.from_string transcript |> to_list |> List.map message |> String.concat "" in
  Dream.html ~headers (Printf.sprintf {|<!doctype html><html lang="en"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>Shared conversation</title><link rel="stylesheet" href="%s"></head>
<body><div id="root"><main class="chat-layout">
<aside class="thread-sidebar snapshot-info"><h1>Shared conversation</h1>
<p>Read-only snapshot. Fork it to continue in your own private chat.</p>
<form method="post" action="%s"><button class="new-thread-button" type="submit">Fork conversation</button></form></aside>
<div class="chat-main"><section id="snapshot-messages" class="message-list">%s</section></div>
</main></div><script type="module" src="%s"></script></body></html>|}
    (Dream.html_escape (UniversalRouter.publicPath "/style.css"))
    (Dream.html_escape (RouteHandles.ForkSnapshot.href ~token ())) messages
    (Dream.html_escape (UniversalRouter.publicPath "/app.js")))

let view ~token request =
  let* transcript = with_snapshot Visitor.sql_for_anybody read ~token request in
  match transcript with None -> missing () | Some transcript -> show token transcript

(* The copy belongs to whoever asks for it, so a stranger becomes a guest. A
   link that is gone makes nobody one. *)
let copyThread ~token = AuthSession.same_origin (fun request ->
  let* transcript = with_snapshot Visitor.sql_for_anybody read ~token request in
  if Option.is_none transcript then missing ()
  else
    let* _ = AuthSession.continue_as_guest request in
    let* copied = with_snapshot Visitor.sql copy ~token request in
    match copied with
    | None -> missing ()
    | Some id ->
        Dream.redirect ~headers request (RouteHandles.Thread.href ~threadId:(ThreadId.ofString id) ()))
