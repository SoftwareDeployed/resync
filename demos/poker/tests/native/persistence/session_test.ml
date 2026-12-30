(* Opt-in test. Use a disposable, migrated PostgreSQL database with only
   the runtime grants. No HTTP listeners, real model requests or API keys. *)
open Lwt.Syntax
open Yojson.Safe.Util
module M = Dream_pure.Message

let check label ok = if not ok then failwith label

let send ?(fields=[]) socket kind =
  M.send socket (PokerProtocol.message (PokerProtocol.envelope kind fields))

let read socket kind =
  let* bytes = M.receive socket in
  let msg = Yojson.Safe.from_string (Option.get bytes) in
  let name = member "type" msg |> to_string in
  check ("expected " ^ kind ^ ", got " ^ name) (name = kind);
  Lwt.return msg

let game socket = let+ f = read socket "state" in member "game" f
let cards g i = member "players" g |> index i |> member "holeCards"
let close socket = Dream_pure.Stream.close socket 1000; Lwt.pause ()

let connect ?fixture ?heartbeat_timeout_ms store =
  let* response = PokerStream.handler ~store ?heartbeat_timeout_ms
      ~configured_key:(fun () -> Option.map (fun _ -> "test") fixture)
      ~configured_model:(fun () -> "offline")
      ~upstream_decision:(fun ~key:_ body -> match fixture with
        | None -> failwith "Unexpected inference request"
        | Some reply -> Lwt.return (reply body))
      (Dream.request "") in
  let socket = fst (Option.get (M.get_websocket response)) in
  let* status = read socket "status" in
  check "PostgreSQL mode" (member "persistent" status = `Bool true);
  let* _ = game socket in
  Lwt.return socket

let credential socket =
  let+ session = read socket "session" in
  let token = member "token" session |> to_string in
  check "opaque resume credential" (String.length token = 43);
  token

let restore ?fixture store token =
  let* socket = connect ?fixture store in
  let* () = send ~fields:["token", `String token] socket "restore" in
  Lwt.return socket

let archive socket =
  let+ msg = read socket "archive" in
  member "hands" msg |> to_list

let request_replay socket =
  send ~fields:["number", `Int 1; "requestId", `Int 7] socket "replay"

let replay socket =
  let* () = request_replay socket in
  let+ reply = read socket "replay" in
  check "replay id" (member "requestId" reply = `Int 7);
  member "events" reply |> to_list

(* No close frame from the old socket. Only clients that have sent a ping
   should expire; the replacement must recover the original private seat. *)
let heartbeat_restore store =
  let* host = connect ~heartbeat_timeout_ms:100 store in
  let* () = send host "host" in
  let* token = credential host in
  let* lobby = read host "state" in
  let room = member "room" lobby in
  let code = member "code" room in
  let live = Hashtbl.find PokerSavedRoom.active (to_string code) in
  let clock = (Option.get live.room.seats.(live.room.host)).clock in
  let idle = clock.idle_at in
  let ping () =
    let* () = M.send host {|{ "type" : "ping" }|} in
    Lwt_unix.with_timeout 1. (fun () -> read host "pong") in
  let* _ = ping () in
  (* Hold a real save behind a controlled predecessor. Neither the ping nor
     lease expiry should wait for it; a new reader must still wait. *)
  let gate, release = Lwt.wait () in
  live.log.pending <- gate;
  PokerSavedRoom.save live ignore;
  let* _ = ping () in
  check "ping does not extend idle clock" (clock.idle_at = idle);
  let* () = send host "deal" in
  let* eof = Lwt_unix.with_timeout 2. (fun () -> M.receive host) in
  check "missed heartbeat closes old socket" (eof = None);
  check "lost host released before reconnect" (not (Hashtbl.mem PokerRoom.tables (to_string code)));
  let loading = PokerJournal.load store ~token in
  check "pending write survives expiry" (Lwt.is_sleeping live.log.pending);
  check "restore waits for pending write" (Lwt.is_sleeping loading &&
    Hashtbl.mem PokerJournal.writing (PokerJournal.digest token));
  Lwt.wakeup release ();
  let* loaded = loading in
  check "restore reads latest revision"
    ((Option.get loaded).journal.revision = live.log.revision);
  let* replacement = restore store token in
  let* renewed = credential replacement in
  let* _ = archive replacement in
  let* restored = read replacement "state" in
  let seat = member "room" restored in
  check "recover the same host after heartbeat timeout"
    (renewed = token && member "code" seat = code && member "host" seat = `Bool true);
  let* () = close replacement in
  print_endline "Heartbeat: stale socket released and same lobby host restored OK";
  Lwt.return_unit

let idle_close store =
  let* host = connect store in
  let* () = send host "host" in
  let* _ = credential host in
  let* lobby = read host "state" in
  let code = member "code" (member "room" lobby) |> to_string in
  let table = Hashtbl.find PokerRoom.tables code in
  let clock = (Option.get table.seats.(0)).clock in
  clock.idle_at <- clock.now () - 1;
  let* () = send host "deal" in
  let closed, signal = Lwt.wait () in
  let unexpected _ _ _ = failwith "unexpected control frame" in
  Dream_pure.Stream.read host ~data:(fun _ _ _ _ _ -> failwith "unexpected data")
    ~flush:(fun () -> failwith "unexpected flush") ~ping:unexpected ~pong:unexpected
    ~close:(Lwt.wakeup_later signal) ~exn:(Lwt.wakeup_later_exn signal);
  let+ reason = closed in
  check "idle closes with 4001" (reason = 4001)

let heartbeat_fold store =
  let* host = connect store in
  let* guest = connect store in
  let* () = send host "host" in
  let* _ = credential host in
  let* lobby = read host "state" in
  let code = member "code" (member "room" lobby) in
  let* () = send ~fields:["code", code] guest "join" in
  let* _ = credential guest in
  let* _ = game host in
  let* _ = game guest in
  let* () = send host "deal" in
  let* _ = game host in
  let* _ = game guest in
  (* Expire the actor without waking the sleeping game alarm. The next
     frame must both wake the fold and get a transport reply. *)
  let live = Hashtbl.find PokerSavedRoom.active (to_string code) in
  let actor = (Option.get live.room.seats.(live.room.host)).clock in
  let turn = Option.get actor.turn in
  actor.turn <- Some { turn with regular_end = actor.now () - 1 };
  let* () = M.send host {|{"type":"ping"}|} in
  let* _ = read host "pong" in
  let* _ = game host in
  let* _ = game guest in
  check "expired turn still folds" actor.sitting_out;
  let* () = close host in
  let* () = close guest in
  print_endline "Heartbeat: expired turn folds without swallowing ping OK";
  Lwt.return_unit

let private_game store =
  let* host = connect store in
  let* guest = connect store in
  let* () = send host "host" in
  let* h = credential host in
  let* lobby = read host "state" in
  let code = member "code" (member "room" lobby) in
  let resume_lobby token is_host =
    let* socket = restore store token in
    let* copy = credential socket in
    let* hands = archive socket in
    let* state = read socket "state" in
    let room = member "room" state in
    check "same empty lobby and seat" (copy = token && hands = [] &&
      member "code" room = code && member "host" room = `Bool is_host &&
      member "handNumber" (member "game" state) = `Int 0);
    Lwt.return socket in
  let* () = close host in
  check "empty lobby evicted" (not (Hashtbl.mem PokerRoom.tables (to_string code)));
  let* host = resume_lobby h true in
  let* () = send ~fields:["code", code] guest "join" in
  let* g = credential guest in
  check "independent credentials" (h <> g);
  let* _ = game host in
  let* _ = game guest in
  let* () = close guest in
  let* waiting = read host "state" in
  check "cannot deal to a refreshing guest" (member "canDeal" (member "room" waiting) = `Bool false);
  let* guest = resume_lobby g false in
  let* seated = read host "state" in
  check "can deal after guest reload" (member "canDeal" (member "room" seated) = `Bool true);
  print_endline "Private lobby: host and guest reload, same invite, no phantom players OK";
  let* () = send host "deal" in
  let* a = game host in
  let* b = game guest in
  let* unseen = replay host in
  check "no partial replay" (unseen = []);
  let* duplicate = restore store h in
  (* An active session is not revoked. Never send session:null here. *)
  let* rejected = read duplicate "error" in
  check "no duplicate" (member "message" rejected = `String "This seat is already connected.");
  let* () = close duplicate in
  let* () = close host in
  let* () = close guest in
  check "last disconnect discards room" (not (Hashtbl.mem PokerRoom.tables (to_string code)));
  let resume token expected =
    let* socket = restore store token in
    let* copy = credential socket in
    check "original seat" (copy = token);
    let* hands = archive socket in
    check "no uncompleted hands" (hands = []);
    let* actual = game socket in
    check "same seat and game after cold restore" (actual = expected);
    Lwt.return socket in
  let* host = resume h a in
  let* guest = resume g b in
  let* () = send ~fields:["action", `Assoc ["kind", `String "fold"]] host "action" in
  let* _ = game host in
  let* _ = game guest in
  let hand socket expected =
    let* hands = archive socket in
    let uuid = List.hd hands |> member "uuid" |> to_string in
    check "UUIDv4" (String.length uuid = 36 && uuid.[14] = '4'
                    && String.contains "89ab" uuid.[19]);
    let+ frames = replay socket in
    check "deal plus fold" (List.length frames = 2);
    List.iter (fun event ->
        let state = member "game" event in
        check "hidden deck" (member "deck" state = `List [] && member "rngSeed" state = `Int 0);
        check "only own private cards" (cards state 0 = cards expected 0 && cards state 3 = `List []);
        check "no private diagnostics" (member "diagnostic" event = `Null)) frames;
    uuid in
  let* first = hand host a in
  let* second = hand guest b in
  check "same hand UUID across players" (first = second);
  let state socket ~is_host =
    let+ frame = read socket "state" in
    check "acting host flag" (member "host" (member "room" frame) = `Bool is_host);
    member "game" frame in
  let reclaim replacement =
    let* token = credential replacement in
    check "reconnect keeps host credential" (token = h);
    let* hands = archive replacement in
    check "reconnect keeps hand UUID" (member "uuid" (List.hd hands) = `String first);
    let* _ = state replacement ~is_host:true in
    let* _ = state guest ~is_host:false in
    Lwt.return replacement in
  (* A reload opens a new socket just before the original disconnects. *)
  let* replacement = restore store h in
  let* () = Lwt_unix.sleep 0.45 in
  let* () = close host in
  let* _ = state guest ~is_host:true in
  let* host = reclaim replacement in
  let* () = send guest "deal" in
  let* denied = read guest "error" in
  check "temporary host loses deal authority on return"
    (member "message" denied = `String "Only the host can deal or reopen the lobby.");
  let* () = close host in
  let* _ = state guest ~is_host:true in
  let* () = send guest "deal" in
  let* next = state guest ~is_host:true in
  check "acting host can deal" (member "handNumber" next = `Int 2);
  let* replacement = restore store h in
  let* host = reclaim replacement in
  print_endline "Reconnect: delayed close, acting host deal, returning host authority OK";
  let* () = send guest "leave" in
  let* _ = read guest "session" in
  let* _ = read host "session" in
  let* lobby_token = credential host in
  check "replacement lobby has a fresh credential" (lobby_token <> h);
  let* _ = game host in
  let* () = send host "leave" in
  let* _ = read host "session" in
  let* gone = PokerJournal.load store ~token:lobby_token in
  check "leaving last lobby seat revokes access" (Option.is_none gone);
  let* revoked = PokerJournal.load store ~token:g in
  check "leave revokes membership" (Option.is_none revoked);
  let* outsider = restore store g in
  let* rejected = read outsider "session" in
  check "revoked token cannot restore" (member "token" rejected = `Null);
  let* _ = read outsider "error" in
  let* () = request_replay outsider in
  let* _ = read outsider "error" in
  let* () = close outsider in
  print_endline "Auth: duplicate seat, revoked restore and unauthenticated replay rejected";
  let* () = close host in
  let* () = close guest in
  print_endline "Private: cold restore, duplicate, seat-safe replay, UUID and leave OK";
  Lwt.return_unit

let reopen_lobby store =
  let* host = connect store in
  let* guest = connect store in
  let* () = send host "host" in
  let* h = credential host in
  let* lobby = read host "state" in
  let code = member "code" (member "room" lobby) in
  let* () = send ~fields:["code", code] guest "join" in
  let* _ = credential guest in
  let* _ = game host in
  let* _ = game guest in
  let* () = send host "deal" in
  let* _ = game host in
  let* _ = game guest in
  let* () = send ~fields:["action", `Assoc ["kind", `String "fold"]] host "action" in
  let* _ = game host in
  let* _ = game guest in
  let* _ = archive guest in
  let* () = close host in
  let* _ = game guest in
  let* () = send guest "restart" in
  let* _ = read guest "session" in
  let* token = credential guest in
  let* _ = game guest in
  let* () = close guest in
  let* restored = restore store token in
  let* _ = credential restored in
  let* hands = archive restored in
  let* state = read restored "state" in
  let room = member "room" state in
  check "reopened lobby keeps its new owner, not the old history"
    (member "host" room = `Bool true && member "players" room = `Int 1 &&
     member "code" room = code && hands = []);
  let* revoked = PokerJournal.load store ~token:h in
  check "former owner revoked" (Option.is_none revoked);
  let* () = send restored "leave" in
  let* _ = read restored "session" in
  close restored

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
  let* () = send socket "deal" in
  let* token = credential socket in
  let* _ = game socket in
  let* () = if mode = "local" then Lwt.return_unit else
      let* _ = read socket "thinking" in
      if mode = "fallback" then let+ _ = read socket "error" in ()
      else let+ d = read socket "jevDecision" in
        check "measured pacing" (member "pacingMs" d |> to_int > 0);
        check "real sized raise" (member "actionLabel" d = `String "Raise to 57")
  in
  let* first = game socket in
  let* () = close socket in
  let* restored = restore ?fixture store token in
  let* _ = credential restored in
  let* _ = archive restored in
  let* status = read restored "status" in
  let* () = if mode <> "jev" then Lwt.return_unit else
      let+ event = read restored "jevDecision" in
      check "decision rail restored without diagnostics"
        (member "actionLabel" event = `String "Raise to 57" &&
         member "diagnostic" event = `Null && member "game" event = `Null) in
  let* state = read restored "state" in
  check "solo restored committed decision" (first = member "game" state);
  let* () = close restored in
  let* () = if mode <> "local" then Lwt.return_unit else
      let module R = RealtimeCases in
      let* s = R.connect (Middleware.websocket (R.runtime ~store ())) in
      let* () = R.attach s 40 (R.restore token) in
      let* view = R.snapshot s 40 0 in
      check "solo local parity" (R.state view = state && member "status" (R.payload view) = status);
      let* _ = R.custom s 40 "archive" in
      let* () = R.play s 40 1 view {|{"version":1,"type":"restart"}|} in
      let* () = R.ack s 40 None in
      let* reset = R.snapshot s 40 1 in
      check "explicit clear" (List.assoc "credential" (to_assoc reset) = `Null);
      let revision frame = member "revision" (R.payload frame) |> to_int in
      check "closing journal revision" (revision reset = revision view + 1);
      let* () = R.ended s 40 "left" in
      R.close s in
  Printf.printf "Solo: %s path and cold resume OK\n%!" mode;
  Lwt.return_unit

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
      else let* () = BridgeBytes.run store in
      let* () = CommandCases.run ~store () in
      let* () = RealtimeCases.persisted store in
      let* () = RealtimeCases.mixed_commit store in
      let* () = RealtimeCases.lifetimes store in
      let* () = RealtimeCases.late_bet store in
      let* () = RealtimeCases.failed_commit store ~lost:false in
      let* () = RealtimeCases.failed_commit store ~lost:true in
      let* () = Lwt.join [RealtimeCases.guest_grace store; CommandCases.lobby_grace store; idle_close store; heartbeat_restore store; heartbeat_fold store; private_game store; reopen_lobby store;
                solo store "local"; solo store "jev"; solo store "fallback"] in
      print_endline "Checking queued guest command during lobby replacement";
      RealtimeCases.queued_restart store))
