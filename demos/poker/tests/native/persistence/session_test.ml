(* Opt-in test. Use a disposable, migrated PostgreSQL database with only
   the runtime grants. No HTTP listeners, real model requests or API keys. *)
open Lwt.Syntax
open Yojson.Safe.Util
module M = Dream_pure.Message

let check label ok = if not ok then failwith label

module R = RealtimeCases
module C = CommandCases

let connect ?fixture ?(lease_ms=15000) store =
  let rt = PokerRealtime.create ~store
      ~configured_key:(fun () -> Option.map (fun _ -> "test") fixture)
      ~configured_model:(fun () -> "offline")
      ~upstream_decision:(fun ~key:_ body -> match fixture with
        | None -> failwith "Unexpected inference request"
        | Some reply -> Lwt.return (reply body)) () in
  let config = Option.get rt.participants in
  R.connect (Middleware.websocket { rt with participants = Some { config with lease_ms } })

let admit socket n intent cursor =
  let* () = R.attach socket n intent in
  let+ view = R.snapshot socket n cursor in
  check "PostgreSQL mode" (member "persistent" (member "status" (R.payload view)) = `Bool true);
  view

let archive socket n =
  let+ msg = R.custom socket n "archive" in
  member "hands" msg |> to_list

let restore ?fixture store n token cursor =
  let* socket = connect ?fixture store in
  let* view = admit socket n (R.restore token) cursor in
  check "same credential" (R.credential view = token);
  let+ hands = archive socket n in
  socket, view, hands

let heartbeat_restore store =
  let* host = connect ~lease_ms:250 store in
  let* lobby = admit host 100 (R.intent "host") 0 in
  let token = R.credential lobby and code = R.code lobby in
  let live = Hashtbl.find PokerSavedRoom.active code in
  let clock = (Option.get live.room.seats.(live.room.host)).clock in
  let idle = clock.idle_at in
  let ping () =
    let* () = R.send host ["type", `String "ping"] in
    let+ msg = Lwt_unix.with_timeout 1. (fun () -> R.receive host) in
    check "pong" (member "type" msg = `String "pong") in
  let* () = ping () in
  (* Lease expiry must release the seat without losing a pending write. *)
  let gate, release = Lwt.wait () in
  live.log.pending <- gate;
  PokerSavedRoom.save live ignore;
  let* () = ping () in
  check "ping does not extend idle clock" (clock.idle_at = idle);
  let* eof = Lwt_unix.with_timeout 2. (fun () -> M.receive (fst host)) in
  check "missed heartbeat closes old socket" (eof = None);
  check "lost host released before reconnect" (not (Hashtbl.mem PokerRoom.tables code));
  let loading = PokerJournal.load store ~token in
  check "pending write survives expiry" (Lwt.is_sleeping live.log.pending);
  check "restore waits for pending write" (Lwt.is_sleeping loading &&
    Hashtbl.mem PokerJournal.writing (PokerJournal.digest token));
  Lwt.wakeup release ();
  let* loaded = loading in
  check "restore reads latest revision"
    ((Option.get loaded).journal.revision = live.log.revision);
  let* replacement, restored, hands = restore store 101 token 0 in
  check "same empty lobby after lease expiry" (hands = [] && R.code restored = code &&
    member "host" (member "room" (R.state restored)) = `Bool true);
  R.close replacement

let request_replay socket n seq view =
  R.play socket n seq view {|{"version":1,"type":"replay","number":1,"requestId":7}|}

let replay socket n seq view =
  let* () = request_replay socket n seq view in
  let* () = R.ack socket n None in
  let+ reply = R.custom socket n "replay" in
  check "replay id" (member "requestId" reply = `Int 7);
  member "events" reply |> to_list

let private_game store ~reopen =
  let* host = connect store in
  let* first = admit host 110 (R.intent "host") 0 in
  let h = R.credential first and code = R.code first in
  let* () = R.close host in
  check "empty lobby evicted" (not (Hashtbl.mem PokerRoom.tables code));
  let* host, lobby, hands = restore store 111 h 0 in
  let room view = member "room" (R.state view) in
  let role view = member "host" (room view) |> to_bool in
  let empty view = R.code view = code && member "handNumber" (R.game view) = `Int 0 in
  check "empty lobby" (hands = [] && empty lobby && role lobby);
  let* guest = connect store in
  let* joined = admit guest 112 (R.join lobby) 0 in
  let g = R.credential joined in
  check "independent credentials" (h <> g);
  let* _ = R.snapshot host 111 0 in
  let* () = R.close guest in
  let* waiting = R.snapshot host 111 0 in
  check "cannot deal to a refreshing guest" (member "canDeal" (room waiting) = `Bool false);
  let* guest, back, hands = restore store 113 g 0 in
  let* seated = R.snapshot host 111 0 in
  check "guest recovered" (hands = [] && empty back && not (role back) &&
    role seated && member "canDeal" (room seated) = `Bool true);
  let* () = R.play host 111 1 seated C.deal in
  let* a = R.confirmed host 111 1 in
  let* b = R.snapshot guest 113 0 in
  let* unseen = replay host 111 2 a in
  check "no partial replay" (unseen = []);
  let* () = R.close host in
  let* () = R.close guest in
  check "last disconnect discards room" (not (Hashtbl.mem PokerRoom.tables code));
  let* host, restored, hands = restore store 114 h 2 in
  let* guest, other, theirs = restore store 115 g 0 in
  check "cold restore preserves both seats" (R.game restored = R.game a &&
    R.game other = R.game b && hands = [] && theirs = []);
  let* () = R.play host 114 3 restored C.fold in
  let* final = R.confirmed host 114 3 in
  let* peer = R.snapshot guest 115 0 in
  let hand socket n seq view expected =
    let* hands = archive socket n in
    let uuid = List.hd hands |> member "uuid" |> to_string in
    check "UUIDv4" (String.length uuid = 36 && uuid.[14] = '4' &&
      String.contains "89ab" uuid.[19]);
    let+ frames = replay socket n seq view in
    check "deal plus fold" (List.length frames = 2);
    let cards game seat = member "players" game |> index seat |> member "holeCards" in
    List.iter (fun event ->
        let state = member "game" event in
        check "only own private cards" (cards state 0 = cards (R.game expected) 0 && cards state 3 = `List []);
        check "hidden deck" (member "deck" state = `List [] && member "rngSeed" state = `Int 0);
        check "no private diagnostics" (member "diagnostic" event = `Null)) frames;
    uuid in
  let* uuid = hand host 114 4 final a in
  let* other_uuid = hand guest 115 1 peer b in
  check "same hand UUID" (uuid = other_uuid);
  let* () = R.close host in
  let* acting = R.snapshot guest 115 1 in
  check "acting host" (role acting);
  let leave socket n seq view =
    let* () = R.play socket n seq view C.leave in
    let* () = R.ack socket n None in
    R.ended socket n "left" in
  if reopen then begin
    let* () = R.play guest 115 2 acting {|{"version":1,"type":"restart"}|} in
    let* () = R.ack guest 115 None in
    let* rotated = R.snapshot guest 115 2 in
    let* () = R.ended guest 115 "replaced" in
    let* () = R.close guest in
    let* new_host, state, hands = restore store 116 (R.credential rotated) 0 in
    check "reopened lobby keeps its new owner, not the old history"
      (role state && member "players" (room state) = `Int 1 && R.code state = code && hands = []);
    let* revoked = PokerJournal.load store ~token:h in
    check "former owner revoked" (Option.is_none revoked);
    let* () = leave new_host 116 1 state in
    R.close new_host
  end else begin
    let* host, back, hands = restore store 117 h 4 in
    let* peer = R.snapshot guest 115 1 in
    check "returning host and archive" (role back && not (role peer) &&
      member "uuid" (List.hd hands) = `String uuid);
    let* () = R.play guest 115 2 peer C.deal in
    let* () = R.ack guest 115 (Some "illegal_move") in
    let* () = R.close host in
    let* acting = R.snapshot guest 115 2 in
    let* () = R.play guest 115 3 acting C.deal in
    let* next = R.confirmed guest 115 3 in
    check "acting host can deal" (role next && member "handNumber" (R.game next) = `Int 2);
    let* host, back, _ = restore store 118 h 4 in
    let* peer = R.snapshot guest 115 3 in
    check "original host returns" (role back && not (role peer));
    let* () = leave guest 115 4 peer in
    let* replacement = R.snapshot host 118 4 in
    let* () = R.ended host 118 "replaced" in
    let token = R.credential replacement in
    check "new lobby credential" (token <> h);
    let* lobby = admit host 119 (R.restore token) 0 in
    let* _ = archive host 119 in
    let* () = leave host 119 1 lobby in
    let* gone = PokerJournal.load store ~token in
    let* revoked = PokerJournal.load store ~token:g in
    check "leave revokes access" (gone = None && revoked = None);
    let* () = R.attach guest 120 (R.restore g) in
    let* () = R.ended guest 120 "revoked" in
    let* () = request_replay guest 120 1 peer in
    let* () = R.ended guest 120 "resync" in
    (* The next frame must be public status, never an archive or replay. *)
    let* () = R.status guest in
    let* () = R.close host in
    R.close guest
  end

let raise_fixture raw =
  let questions = Yojson.Safe.from_string raw |> member "questions" in
  let choice name answer =
    let allowed = member name questions |> member "criteria" |> to_assoc in
    check "valid offered move" (List.mem_assoc answer allowed);
    let scores = List.map (fun (k, _) -> k, `Float (if k = answer then 1. else 0.)) allowed in
    `Assoc ["type", `String "choice"; "confidence", `Float 1.;
            "choice", `String answer; "probabilities", `Assoc scores] in
  let score n = `Assoc ["type", `String "noul"; "noul", `Float n] in
  Ok (Yojson.Safe.to_string (`Assoc [
      "model", `String "offline";
      "answers", `Assoc ["action", choice "action" "raise";
        "raise_size", choice "raise_size" "three_quarters";
        "fold_to_price", score 0.; "bluff", score 1.; "for_value", score 1.] ]))

let solo store mode =
  let fixture = match mode with
    | "local" -> None | "jev" -> Some raise_fixture | _ -> Some (fun _ -> Error `Upstream) in
  let* socket = connect ?fixture store in
  let* lobby = admit socket 130 (R.intent "solo") 0 in
  let* () = R.play socket 130 1 lobby C.deal in
  (* The targeted thinking event may precede the deal ack. The view must
     still precede the ack and the decision must follow thinking. *)
  let rec observe token acked thinking decided =
    let* msg = R.receive socket in
    check "solo channel" (member "channel" msg = `String (R.channel 130));
    match member "type" msg with
    | `String "snapshot" when token = None ->
        check "deal cursor" (member "lastProcessed" msg = `Int 1);
        observe (Some (R.credential msg)) acked thinking decided
    | `String "ack" ->
        check "confirmed deal" (Option.is_some token && not acked && member "status" msg = `String "ok");
        observe token true thinking decided
    | `String "custom" ->
        let event = R.payload msg in
        (match member "type" event with
         | `String "thinking" -> observe token acked true decided
         | `String "error" when mode = "fallback" && thinking -> observe token acked thinking true
         | `String "jevDecision" when mode = "jev" && thinking ->
             check "measured pacing" (member "pacingMs" event |> to_int > 0);
             check "real sized raise" (member "actionLabel" event = `String "Raise to 57");
             observe token acked thinking true
         | _ -> failwith "unexpected solo event")
    | `String "snapshot" ->
        check "confirmed opponent move" (acked && (mode = "local" || decided));
        Lwt.return (Option.get token, R.game msg)
    | _ -> failwith "unexpected solo response" in
  let* token, first = observe None false false false in
  let* () = R.close socket in
  let* restored, view, _ = restore ?fixture store 131 token 1 in
  check "solo restored committed decision" (first = R.game view);
  let* () = if mode <> "jev" then Lwt.return_unit else
      let+ event = R.custom restored 131 "jevDecision" in
      check "decision rail restored without diagnostics"
        (member "actionLabel" event = `String "Raise to 57" &&
         member "diagnostic" event = `Null && member "game" event = `Null) in
  let* () = if mode <> "local" then Lwt.return_unit else
      let* () = R.play restored 131 2 view {|{"version":1,"type":"restart"}|} in
      let* () = R.ack restored 131 None in
      let* reset = R.snapshot restored 131 2 in
      check "explicit clear" (List.assoc "credential" (to_assoc reset) = `Null);
      let revision frame = member "revision" (R.payload frame) |> to_int in
      check "closing journal revision" (revision reset = revision view + 1);
      R.ended restored 131 "left" in
  R.close restored

(* These tests create real games. Even when launched from a deployment
   shell, accept only explicit loopback or local Unix socket destinations. *)
let local_database url =
  let uri = Uri.of_string url in
  let hosts = match Uri.host uri with None | Some "" -> [] | Some h -> [h] in
  let hosts = hosts @ List.concat_map (function
      | "host", values -> values
      | ("hostaddr" | "service"), _ -> [""]
      | _ -> []) (Uri.query uri) in
  match hosts with
  | ["localhost" | "127.0.0.1" | "::1" | "[::1]"] -> true
  | [path] -> String.starts_with ~prefix:"/" path && not (String.contains path ',')
  | _ -> false

let () =
  let url = Sys.getenv "POKER_TEST_DB_URL" in
  if not (local_database url) || Sys.getenv_opt "PGHOSTADDR" <> None
     || Sys.getenv_opt "PGSERVICE" <> None then
    failwith "POKER_TEST_DB_URL must target local PostgreSQL without host overrides";
  let store = PokerStore.create url in
  Lwt_main.run (Lwt_unix.with_timeout 30. (fun () ->
      let* () = PokerStore.check store in
      if Array.length Sys.argv = 2 && Sys.argv.(1) = "retry" then CommandCases.retry store
      else let* () = ProjectionBytes.run store in
      let* () = CommandCases.run ~store () in
      let* () = RealtimeCases.persisted store in
      let* () = RealtimeCases.peer_commit store in
      let* () = RealtimeCases.lifetimes store in
      let* () = RealtimeCases.late_bet store in
      let* () = RealtimeCases.failed_commit store ~lost:false in
      let* () = RealtimeCases.failed_commit store ~lost:true in
      let* () = Lwt.join [RealtimeCases.guest_grace store; CommandCases.lobby_grace store; heartbeat_restore store;
                private_game store ~reopen:false; private_game store ~reopen:true;
                solo store "local"; solo store "jev"; solo store "fallback"] in
      print_endline "Checking queued guest command during lobby replacement";
      RealtimeCases.queued_restart store))
