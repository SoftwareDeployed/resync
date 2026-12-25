open Lwt.Syntax
open Yojson.Safe.Util
module M = Dream_pure.Message
module C = CommandCases
let check = C.check
let channel n = Printf.sprintf "poker.%032x" n
let configured_key () = None
let configured_model () = "offline"
let upstream_decision ~key:_ _ = failwith "unexpected inference"

let runtime ?store ?wrap_connection () =
  PokerRealtime.create ?store ?wrap_connection ~configured_model ~configured_key ~upstream_decision ()

(* Check the envelope and nested projections, including custom replay data. *)
let rec inspect = function
  | `Assoc fields -> List.iter (function
      | ("token" | "digest" | "members" | "checkpoint" | "diagnostic"), _ -> failwith "private field"
      | "deck", `List [] | ("rngSeed" | "nextCard"), `Int 0 -> ()
      | ("deck" | "rngSeed" | "nextCard" | "credential"), _ -> failwith "unredacted field"
      | "type", `String "session" -> failwith "v1 credential event"
      | "players", `List (_ :: others) as pair ->
          List.iter (fun p -> check "opponent cards" (member "holeCards" p = `List [])) others;
          inspect (snd pair)
      | _, value -> inspect value) fields
  | `List items -> List.iter inspect items
  | `String s when String.length s = 43 || String.length s = 64 ->
      check "unexpected secret" (not (String.for_all (function
        | 'A'..'Z' | 'a'..'z' | '0'..'9' | '_' | '-' -> true | _ -> false) s))
  | _ -> ()

let inspect_frame frame =
  let one message =
    let fields = to_assoc message in
    if List.mem_assoc "credential" fields then
      check "credential envelope" (member "type" message = `String "snapshot" &&
        member "channel" message <> `String "poker-status" &&
        match member "credential" message with
        | `String s -> String.length s = 43 | `Null -> true | _ -> false);
    inspect (`Assoc (List.remove_assoc "credential" fields)) in
  if member "type" frame = `String "batch" then begin
    inspect (`Assoc (List.remove_assoc "messages" (to_assoc frame)));
    List.iter one (member "messages" frame |> to_list)
  end else one frame

let excludes trace tokens =
  let contains text secret =
    let rec loop i =
      i + String.length secret <= String.length text &&
      (String.sub text i (String.length secret) = secret || loop (i + 1)) in
    loop 0 in
  List.iter (fun token ->
      List.iter (fun bytes ->
          check "other seat secret" (not (contains bytes token || contains bytes (PokerJournal.digest token))))
        !trace) tokens

type inbox = { pending : Yojson.Safe.t Queue.t; trace : string list ref; bridge : bool }

let connect ?(trace=ref []) ?(bridge=false) handler =
  let+ response = handler (Dream.request "") in
  fst (Option.get (M.get_websocket response)), { pending = Queue.create (); trace; bridge }
let close (socket, _) = Dream_pure.Stream.close socket 1000; Lwt.pause ()
let send (socket, _) fields = M.send socket (Yojson.Safe.to_string (`Assoc fields))
let receive (socket, { pending; trace; bridge }) =
  if not (Queue.is_empty pending) then Lwt.return (Queue.take pending) else
  let+ bytes = M.receive socket in
  let bytes = Option.get bytes in
  let frame = Yojson.Safe.from_string bytes in
  if not bridge then (inspect_frame frame; trace := bytes :: !trace);
  if member "type" frame <> `String "batch" then frame else begin
    List.iter (fun message -> Queue.add message pending) (member "messages" frame |> to_list);
    Queue.take pending
  end
let select socket name = send socket ["type", `String "select"; "subscription", `String name; "updatedAt", `Int 0]
let attach socket n payload =
  let* () = select socket (channel n) in
  send socket ["type", `String "attach"; "channel", `String (channel n); "payload", payload]
let intent name = PokerProtocol.envelope name []
let command socket n sequence action =
  send socket ["type", `String "command"; "channel", `String (channel n);
               "actionId", `String (Printf.sprintf "019056af-8260-7c01-9837-%012d" sequence);
               "sequence", `Int sequence; "action", action]

let read socket n kind =
  let* json = Lwt.catch (fun () -> Lwt_unix.with_timeout 3. (fun () -> receive socket))
      (fun _ -> Lwt.fail_with (Printf.sprintf "waiting for %s on %d" kind n)) in
  if n = 3 && Sys.getenv_opt "POKER_TEST_SOLO_FRAMES" = Some "1" then print_endline (Yojson.Safe.to_string json);
  let actual = member "type" json |> to_string in
  check ("expected " ^ kind ^ ", got " ^ actual) (actual = kind);
  check "channel" (member "channel" json = `String (channel n));
  Lwt.return json
let ended socket n reason =
  let+ json = read socket n "error" in check reason (member "message" json = `String reason)
let ack socket n error =
  let+ json = read socket n "ack" in
  check "command result" (match error with
    | None -> member "status" json = `String "ok"
    | Some s -> member "status" json = `String "error" && member "error" json = `String s)
let snapshot socket n position =
  let+ json = read socket n "snapshot" in
  check "cursor" (member "lastProcessed" json = `Int position);
  json
let payload = member "payload"
let state json = member "state" (payload json)
let game json = member "game" (state json)
let code json = member "room" (state json) |> member "code" |> to_string
let request json body =
  let turn = match member "clock" (state json) with
    | `Assoc _ as clock -> member "turn" clock | _ -> `Null in
  `Assoc ["revision", member "revision" (payload json); "hand", member "handNumber" (game json);
          "turn", turn; "intent", Yojson.Safe.from_string body]

let memory () =
  List.iter (fun s -> check "exact namespace" (not (PokerRealtime.private_channel s)))
    ["poker."; channel 1 ^ "0"; "poker." ^ String.make 32 'F'; "poker." ^ String.make 32 'g'];
  let handler = Middleware.websocket (runtime ()) in
  let* s = connect handler in
  let* () = attach s 1 (PokerProtocol.envelope "solo" ["extra", `Null]) in
  let* () = ended s 1 "invalid_attach" in
  let* () = attach s 2 (PokerProtocol.envelope "join" ["code", `String (String.make 24 'x')]) in
  let* () = ended s 2 "denied" in
  let* () = attach s 3 (intent "solo") in
  let* lobby = snapshot s 3 0 in
  let* bridge = connect ~bridge:true (PokerStream.handler ~configured_key ~configured_model ~upstream_decision) in
  let compare field =
    let+ msg = receive bridge in
    check "solo parity" (msg = member field (payload lobby)) in
  let* () = compare "status" in
  let* () = compare "state" in
  let* () = close bridge in
  let* () = command s 3 1 (request lobby {|{"version":1,"type":"mode","mode":"local"}|}) in
  let* () = ack s 3 None in
  let* () = command s 3 2 (request lobby C.call) in
  let* () = ack s 3 (Some "out_of_turn") in
  let* () = command s 3 3 (request lobby {|{"version":1,"type":"host"}|}) in
  let* () = ack s 3 (Some "invalid_command") in
  let* () = select s (channel 3) in
  let* _ = snapshot s 3 3 in
  close s

let credential json = member "credential" json |> to_string
let restore token = PokerProtocol.envelope "restore" ["token", `String token]
let join lobby = PokerProtocol.envelope "join" ["code", `String (code lobby)]
let custom socket n kind =
  let+ frame = read socket n "custom" in
  check kind (member "type" (payload frame) = `String kind && member "eventId" frame <> `Null);
  payload frame
let unsubscribe socket n = send socket ["type", `String "unsubscribe"; "channel", `String (channel n)]
let play socket n sequence view body =
  command socket n sequence (request view body)

(* A live sender sees the new cursor and view before success. A peer sees
   its own cursor and no ack. Self-terminating commands are acked first. *)
let confirmed socket n sequence =
  let* view = snapshot socket n sequence in
  let+ () = ack socket n None in
  view

let status socket =
  let* () = select socket "poker-status" in
  let+ frame = receive socket in
  check "public status" (member "type" frame = `String "snapshot" &&
    member "channel" frame = `String "poker-status" &&
    payload frame = `List [PokerRealtime.status ~configured_key ~configured_model] &&
    not (List.mem_assoc "credential" (to_assoc frame)))

let still_subscribed rt socket =
  let* () = Middleware.send_to_channel rt "poker-status"
      {|{"type":"custom","channel":"poker-status","eventId":"probe","payload":"alive"}|} in
  let+ frame = Lwt_unix.with_timeout 2. (fun () -> receive socket) in
  check "original listener retained" (payload frame = `String "alive")

let persisted store =
  let open Caqti_request.Infix in
  let query = Caqti_type.(unit ->! bool)
      {|SELECT NOT EXISTS (SELECT FROM pg_class WHERE relnamespace = 'river_room'::regnamespace
          AND relkind IN ('r', 'p') AND has_table_privilege(oid, 'SELECT, INSERT, UPDATE, DELETE'))|} in
  let* restricted = PokerStore.find store query () in
  check "no direct table privileges" restricted;
  let rt = runtime ~store () in
  let handler = Middleware.websocket rt in
  let ht = ref [] and gt = ref [] in
  let* h = connect ~trace:ht handler in
  let* g = connect ~trace:gt handler in
  let* () = status h in
  let* () = attach h 10 (restore (String.make 43 'x')) in
  let* () = ended h 10 "revoked" in
  let* () = attach h 11 (intent "host") in
  let* first = snapshot h 11 0 in
  let* () = attach g 12 (restore (credential first)) in
  let* () = ended g 12 "busy" in
  let* () = attach g 13 (join first) in
  let* second = snapshot g 13 0 in
  check "separate credentials" (credential first <> credential second);
  let* seated = snapshot h 11 0 in
  let* () = play h 11 1 seated C.deal in
  let* a = confirmed h 11 1 in
  let* b = snapshot g 13 0 in
  let cards frame = member "players" (game frame) |> index 0 |> member "holeCards" in
  check "different seats" (cards a <> cards b);
  let reject seq field value =
    let fields = request a C.call |> to_assoc in
    let* () = command h 11 seq (`Assoc ((field, value) :: List.remove_assoc field fields)) in
    ack h 11 (Some ("stale_" ^ field)) in
  let* () = reject 2 "revision" (`Int 0) in
  let* () = reject 3 "turn" `Null in
  let* () = reject 4 "hand" (`Int 0) in
  let* () = command g 13 1 (request b C.call) in
  let* () = ack g 13 (Some "out_of_turn") in
  let* () = command h 11 5 (request a {|{"version":1,"type":"action","action":{"kind":"check"}}|}) in
  let* () = ack h 11 (Some "illegal_move") in
  let table = Hashtbl.find PokerRoom.tables (code first) in
  let clock = (Option.get table.seats.(0)).clock in
  clock.turn <- Some { (Option.get clock.turn) with regular_end = clock.now () + PokerClock.warning_ms };
  let turn = member "turn" (member "clock" (state a)) |> to_int in
  let* () = play h 11 6 a (Printf.sprintf {|{"version":1,"type":"time","turn":%d}|} turn) in
  let* own = custom h 11 "clock" in
  let* other = custom g 13 "clock" in
  check "private turn" (member "turn" (member "clock" own) = `Int turn &&
                        member "turn" (member "clock" other) = `Null);
  let* a = confirmed h 11 6 in
  let* _ = snapshot g 13 1 in
  let* () = play h 11 7 a C.fold in
  let* final = confirmed h 11 7 in
  let* _ = snapshot g 13 1 in
  let* archive = custom h 11 "archive" in
  let* _ = custom g 13 "archive" in
  let* () = play h 11 8 final {|{"version":1,"type":"replay","number":1,"requestId":7}|} in
  let* () = ack h 11 None in
  let* replay = custom h 11 "replay" in
  check "completed replay" (List.length (member "events" replay |> to_list) = 2);
  let* () = unsubscribe h 11 in
  let* handoff = snapshot g 13 1 in
  check "acting host" (member "host" (member "room" (state handoff)) = `Bool true);
  let* bridge = connect ~bridge:true (PokerStream.handler ~store ~configured_key ~configured_model ~upstream_decision) in
  let* bridge_status = receive bridge in
  let* _ = receive bridge in
  let* () = M.send (fst bridge) (PokerProtocol.message (restore (credential first))) in
  let* _ = receive bridge in
  let* bridge_archive = receive bridge in
  let* bridge_state = receive bridge in
  let* _ = snapshot g 13 1 in
  let* () = M.send (fst bridge) {|{"version":1,"type":"replay","number":1,"requestId":7}|} in
  let* bridge_replay = receive bridge in
  check "same seat across transports" (bridge_status = member "status" (payload final) &&
    bridge_state = state final && bridge_archive = archive && bridge_replay = replay);
  let* () = close bridge in
  let* _ = snapshot g 13 1 in
  let* () = attach h 14 (restore (credential first)) in
  let* restored = snapshot h 14 8 in
  let* _ = custom h 14 "archive" in
  let* _ = snapshot g 13 1 in
  check "restore hand" (game restored = game final && credential restored = credential first);
  let* () = play h 14 9 restored {|{"version":1,"type":"restart"}|} in
  let* () = ack h 14 None in
  let* rotated = snapshot h 14 9 in
  let* () = ended h 14 "replaced" in
  let* guest = snapshot g 13 1 in
  let* () = ended g 13 "replaced" in
  check "rotated credentials" (credential rotated <> credential first && credential guest <> credential second);
  let* () = attach h 15 (restore (credential rotated)) in
  let* lobby = snapshot h 15 0 in
  let* _ = custom h 15 "archive" in
  let* () = attach g 16 (restore (credential guest)) in
  let* other_lobby = snapshot g 16 0 in
  let* _ = custom g 16 "archive" in
  let* ready = snapshot h 15 0 in
  let role frame = member "host" (member "room" (state frame)) |> to_bool in
  check "new credentials preserve roles" (credential lobby = credential rotated &&
    credential other_lobby = credential guest && credential lobby <> credential other_lobby &&
    role ready && not (role other_lobby) && code ready = code other_lobby);
  let* () = command g 16 1 (request other_lobby C.deal) in
  let* () = ack g 16 (Some "illegal_move") in
  let* () = play h 15 1 ready C.leave in
  let* () = ack h 15 None in
  let* () = ended h 15 "left" in
  let* () = still_subscribed rt h in
  excludes ht [credential second; credential guest];
  excludes gt [credential first; credential rotated];
  let* () = close h in
  close g

(* Hold the real transaction after the save and receipt, before commit.
   Both the sender and the other seat must stay on the prior baseline. *)
let failed_commit store ~lost =
  let entered, signal = Lwt.wait () and gate, resume = Lwt.wait () in
  let wrap_connection (module Db : Caqti_lwt.CONNECTION) : PokerOwner.db =
    let module Fault = struct
      include Db
      let commit () =
        Lwt.wakeup_later signal ();
        let* () = gate in
        let* () = Lwt.bind (if lost then Db.commit () else Db.rollback ()) Caqti_lwt.or_fail in
        Lwt.fail_with "unconfirmed"
    end in
    (module Fault) in
  let rt = runtime ~store () in
  let handler = Middleware.websocket rt in
  let* h = connect handler in
  let* g = connect handler in
  let* () = attach h 20 (intent "host") in
  let* first = snapshot h 20 0 in
  let* () = status g in
  let* () = attach g 21 (join first) in
  let* _ = snapshot g 21 0 in
  let* lobby = snapshot h 20 0 in
  let* () = play h 20 1 lobby C.deal in
  let* before = confirmed h 20 1 in
  let* _ = snapshot g 21 0 in
  let* () = close h in
  let* h = connect (Middleware.websocket (runtime ~store ~wrap_connection ())) in
  let* () = attach h 22 (restore (credential first)) in
  let* baseline = snapshot h 22 1 in
  let* _ = custom h 22 "archive" in
  let* _ = snapshot g 21 0 in
  let live = Hashtbl.find PokerSavedRoom.active (code first) in
  let hash = Action_claim.scope_hash {
    resource = "river-room/v1/" ^ live.log.id;
    principal = "occupant/" ^ PokerJournal.digest (credential first) } in
  let action = request baseline C.raise_to in
  let* () = command h 22 2 action in
  let* () = entered in
  let sender = ended h 22 "resync" and peer = ended g 21 "resync" in
  let* () = Lwt.pause () in
  check "nothing before commit" (Lwt.is_sleeping sender && Lwt.is_sleeping peer);
  Lwt.wakeup_later resume ();
  let* () = Lwt.both sender peer |> Lwt.map ignore in
  let* () = still_subscribed rt g in
  let open Caqti_request.Infix in
  let receipt = Caqti_type.(string ->! bool)
      {|SELECT EXISTS (SELECT FROM _resync_actions WHERE scope_hash = $1
          AND action_id = '019056af-8260-7c01-9837-000000000002')|} in
  let* present = PokerStore.find store receipt hash in
  check "receipt only on commit" (present = lost);
  let* () = attach g 23 (restore (credential first)) in
  let* actual = snapshot g 23 (if lost then 2 else 1) in
  let* _ = custom g 23 "archive" in
  let revision json = member "revision" (payload json) |> to_int in
  let chips json = member "players" (game json) |> index 0 |> member "chips" |> to_int in
  check "atomic journal" (revision actual = revision before + (if lost then 1 else 0));
  check "one debit or none" (chips actual = chips before - (if lost then 50 else 0));
  let* () = command g 23 2 action in
  let* retried =
    if lost then begin
      (* Replaying a committed receipt does not republish the view. *)
      let* () = ack g 23 None in
      let* () = select g (channel 23) in
      snapshot g 23 2
    end else confirmed g 23 2 in
  check "receipt and journal agree" (chips retried = chips before - 50 && revision retried = revision before + 1);
  let* () = close h in
  close g

let late_bet store =
  let rt = runtime ~store () in
  let handler = Middleware.websocket rt in
  let* h = connect handler in
  let* g = connect handler in
  let* () = status h in
  let* () = attach h 50 (intent "host") in
  let* first = snapshot h 50 0 in
  let* () = attach g 51 (join first) in
  let* _ = snapshot g 51 0 in
  let* lobby = snapshot h 50 0 in
  let* () = play h 50 1 lobby C.deal in
  let* before = confirmed h 50 1 in
  let* _ = snapshot g 51 0 in
  let table = Hashtbl.find PokerRoom.tables (code first) in
  let clock = (Option.get table.seats.(0)).clock in
  clock.turn <- Some { (Option.get clock.turn) with regular_end = clock.now () - 1 };
  let* () = command h 50 2 (request before C.raise_to) in
  let* () = ack h 50 (Some "stale_turn") in
  let* after = snapshot h 50 2 in
  let* _ = snapshot g 51 0 in
  check "timeout beats late raise" (clock.sitting_out && table.game.handOver &&
    member "revision" (payload after) = `Int (1 + to_int (member "revision" (payload before))));
  let* _ = custom h 50 "archive" in
  let* () = still_subscribed rt h in
  let* () = close h in
  close g

(* Only the selected command's commit blocks, never admission or a prior deal. *)
let commit_barrier () =
  let armed = ref false in
  let entered, signal = Lwt.wait () and gate, resume = Lwt.wait () in
  let wrap (module Db : Caqti_lwt.CONNECTION) : PokerOwner.db =
    let module Paused = struct
      include Db
      let commit () =
        let* () = if not !armed then Lwt.return_unit else begin
          armed := false;
          Lwt.wakeup_later signal ();
          gate
        end in
        Db.commit ()
    end in
    (module Paused) in
  wrap, (fun () -> armed := true), entered, (fun () -> Lwt.wakeup_later resume ())

let mixed_commit store =
  let wrap_connection, arm, entered, resume = commit_barrier () in
  let rt = runtime ~store ~wrap_connection () in
  let* h = connect (Middleware.websocket rt) in
  let* g = connect ~bridge:true (PokerStream.handler ~store ~configured_key ~configured_model ~upstream_decision) in
  let* _ = receive g in
  let* _ = receive g in
  let* () = attach h 60 (intent "host") in
  let* first = snapshot h 60 0 in
  let* () = M.send (fst g) (PokerProtocol.message (join first)) in
  let* token = receive g in
  let* _ = receive g in
  let* lobby = snapshot h 60 0 in
  let* () = attach h 61 (restore (member "token" token |> to_string)) in
  let* () = ended h 61 "busy" in
  let live = Hashtbl.find PokerSavedRoom.active (code lobby) in
  let* () = play h 60 1 lobby C.deal in
  let* before = confirmed h 60 1 in
  let* guest = receive g in
  let chips state = member "game" state |> member "players" |> index 0 |> member "chips" |> to_int in
  let revision = live.log.revision in
  arm ();
  let* () = command h 60 2 (request before C.raise_to) in
  let* () = entered in
  let sender = snapshot h 60 2 and peer = receive g in
  let* () = M.send (fst g) C.call in
  let* () = Lwt.pause () in
  check "successful commit held" (Lwt.is_sleeping sender && Lwt.is_sleeping peer &&
    live.log.revision = revision && live.log.guarded);
  resume ();
  let* _ = sender in
  let* () = ack h 60 None in
  let* raise_view = peer in
  let* called = receive g in
  let* () = select h (channel 60) in
  let* final = snapshot h 60 2 in
  check "bridge observed raise then one call" (chips raise_view = chips guest &&
    chips called = chips guest - 40 && chips (state final) = chips (state before) - 50 &&
    member "street" (member "game" called) = `String "flop");
  let* saved = PokerJournal.load store ~token:(credential first) in
  let saved = Option.get saved in
  check "one driver and two committed moves"
    (Hashtbl.find PokerSavedRoom.active (code first) == live &&
     List.length (Hashtbl.find_all PokerRoom.tables (code first)) = 1 &&
     live.log.revision = revision + 2 && saved.journal.revision = revision + 2 &&
     saved.game.players.(0).chips = 940 && saved.game.players.(3).chips = 940);
  let* () = close h in
  close g

let lifetimes store =
  let rt = runtime ~store () in
  let* h = connect (Middleware.websocket rt) in
  let* () = status h in
  let* () = attach h 70 (intent "host") in
  let* first = snapshot h 70 0 in
  let table = Hashtbl.find PokerRoom.tables (code first) in
  let clock = (Option.get table.seats.(0)).clock in
  clock.idle_at <- clock.now () - 1;
  let* () = command h 70 1 (request first C.deal) in
  let* () = ack h 70 (Some "stale_turn") in
  let* () = ended h 70 "idle" in
  let* () = still_subscribed rt h in
  let config = Option.get rt.participants in
  let short = { rt with participants = Some { config with lease_ms = 250 } } in
  let* s = connect (Middleware.websocket short) in
  let* () = attach s 71 (restore (credential first)) in
  let* _ = snapshot s 71 1 in
  let* _ = custom s 71 "archive" in
  let closed, signal = Lwt.wait () in
  let unexpected _ _ _ = failwith "unexpected control frame" in
  Dream_pure.Stream.read (fst s) ~data:(fun _ _ _ _ _ -> failwith "unexpected data")
    ~flush:(fun () -> failwith "unexpected flush") ~ping:unexpected ~pong:unexpected
    ~close:(Lwt.wakeup_later signal) ~exn:(Lwt.wakeup_later_exn signal);
  let* reason = Lwt_unix.with_timeout 2. (fun () -> closed) in
  check "lease close" (reason = 4000);
  let* () = attach h 72 (restore (credential first)) in
  let* _ = snapshot h 72 1 in
  let* _ = custom h 72 "archive" in
  close h

let guest_grace store =
  let handler = Middleware.websocket (runtime ~store ()) in
  let* h = connect handler in
  let* g = connect handler in
  let* () = attach h 73 (intent "host") in
  let* first = snapshot h 73 0 in
  let* () = attach g 74 (join first) in
  let* guest = snapshot g 74 0 in
  let* _ = snapshot h 73 0 in
  let* () = close g in
  let* waiting = snapshot h 73 0 in
  check "guest grace" (member "canDeal" (member "room" (state waiting)) = `Bool false);
  let* () = Lwt_list.iter_s (fun () ->
      let* () = Lwt_unix.sleep 4. in
      let* () = send h ["type", `String "ping"] in
      let+ pong = receive h in
      check "renew lease" (member "type" pong = `String "pong")) [(); (); ()] in
  let* expired = Lwt_unix.with_timeout 6. (fun () -> receive h) in
  check "guest removed" (member "players" (member "room" (state expired)) = `Int 1);
  let* () = attach h 75 (restore (credential guest)) in
  let* () = ended h 75 "revoked" in
  close h

(* Regression for the Dream terminal-vs-waiting-command race. Observe the
   guest actually waiting on the game lock, not just bytes sent to Dream. *)
let queued_restart store =
  let wrap_connection, arm, entered, resume = commit_barrier () in
  let rt = runtime ~store ~wrap_connection () in
  let config = Option.get rt.participants in
  let waiting, signal = Lwt.wait () and observe = ref false in
  let attach_hook request (target : Realtime_membership.target) payload =
    let+ result = config.attach request target payload in
    Result.map (fun (binding : Realtime_membership.binding) ->
        let serial task =
          let result = binding.serial task in
          if !observe && target.channel = channel 81 && Lwt.is_sleeping waiting then begin
            check "guest queued" (Lwt.is_sleeping result);
            Lwt.wakeup_later signal ()
          end;
          result in
        { binding with serial }) result in
  let handler = Middleware.websocket { rt with participants = Some { config with attach = attach_hook } } in
  let* h = connect handler in
  let* g = connect handler in
  let* () = attach h 80 (intent "host") in
  let* first = snapshot h 80 0 in
  let* () = attach g 81 (join first) in
  let* second = snapshot g 81 0 in
  let* lobby = snapshot h 80 0 in
  let* () = play h 80 1 lobby C.deal in
  let* dealt = confirmed h 80 1 in
  let* _ = snapshot g 81 0 in
  let* () = play h 80 2 dealt C.fold in
  let* host = confirmed h 80 2 in
  let* guest = snapshot g 81 0 in
  let* _ = custom h 80 "archive" in
  let* _ = custom g 81 "archive" in
  arm ();
  let* () = command h 80 3 (request host {|{"version":1,"type":"restart"}|}) in
  let* () = entered in
  observe := true;
  let* () = command g 81 1 (request guest C.leave) in
  let* () = Lwt_unix.with_timeout 2. (fun () -> waiting) in
  resume ();
  let* () = ack h 80 None in
  let* replacement = snapshot h 80 3 in
  let* () = ended h 80 "replaced" in
  let* rotated = snapshot g 81 0 in
  let* () = ended g 81 "replaced" in
  check "guest rotated" (credential second <> credential rotated);
  let* () = attach h 83 (restore (credential replacement)) in
  let* _ = snapshot h 83 0 in
  let* _ = custom h 83 "archive" in
  let* () = attach g 82 (restore (credential rotated)) in
  let* rebound = snapshot g 82 0 in
  check "reclaimed guest" (member "host" (member "room" (state rebound)) = `Bool false);
  let* () = close h in
  close g

let back_to_back () =
  let handler = Middleware.websocket (runtime ()) in
  let* h = connect handler in
  let* g = connect handler in
  let* () = attach h 90 (intent "host") in
  let* first = snapshot h 90 0 in
  let* () = attach g 91 (join first) in
  let* _ = snapshot g 91 0 in
  let* lobby = snapshot h 90 0 in
  let* () = play h 90 1 lobby C.deal in
  let* dealt = snapshot h 90 1 in
  let next = request dealt C.raise_to in
  let* () = ack h 90 None in
  let* () = command h 90 2 next in
  let* raised = confirmed h 90 2 in
  let* _ = snapshot g 91 0 in
  let* peer = snapshot g 91 0 in
  check "immediate raise from pre-ack view"
    (member "currentBet" (game raised) = `Int 60 && member "currentBet" (game peer) = `Int 60);
  let* () = send g ["type", `String "ping"] in
  let* pong = receive g in
  check "no peer ack" (member "type" pong = `String "pong");
  let* () = close g in
  close h

let mounted prefix =
  let runtime = runtime () in
  let stream request = PokerStream.handler ~configured_key ~configured_model ~upstream_decision request in
  let endpoints = [Server_builder.health_binding; PokerRealtime.binding runtime;
                   RouteHandles.Stream.endpoint, stream] in
  let router : unit UniversalRouter.t =
    UniversalRouter.create ~endpoints:(List.map fst endpoints) [] in
  let routes = UniversalRouterDream.endpointRoutes ~router endpoints in
  let dispatch = Dream.router (if prefix = "" then routes else [Dream.scope prefix [] routes]) in
  let http origin path =
    let target = Uri.resolve "https" (Uri.of_string ("https://example.org" ^ prefix ^ "/"))
        (Uri.of_string path) |> Uri.path in
    dispatch (Dream.request ~target ~headers:["Host", "example.org"; "Origin", origin;
                                            "Upgrade", "websocket"] "") in
  let same = http "https://example.org" in
  let* ready = same "readyz" in
  check "ready" (Dream.status ready = `OK);
  let* () = Lwt_list.iter_s (fun path ->
      let+ denied = http "https://elsewhere.example" path in
      check "origin denied" (Dream.status denied = `Forbidden)) ["_events"; "api/poker/stream"] in
  let* h = connect (fun _ -> same "_events") in
  let* g = connect ~bridge:true (fun _ -> same "api/poker/stream") in
  let* _ = receive g in
  let* _ = receive g in
  let* () = attach h 30 (intent "host") in
  let* first = snapshot h 30 0 in
  let* () = M.send (fst g) (PokerProtocol.message (join first)) in
  let* lobby = snapshot h 30 0 in
  let* _ = receive g in
  let* () = play h 30 1 lobby C.deal in
  let* host = confirmed h 30 1 in
  let* guest = receive g in
  let table = Hashtbl.find PokerRoom.tables (code first) in
  check "one game" (table.game.handNumber = 1 && PokerRoom.count table = 2);
  let* () = Lwt.join [command h 30 2 (request host C.raise_to); M.send (fst g) C.raise_to] in
  let* after = confirmed h 30 2 in
  let chips game = member "players" game |> index 0 |> member "chips" |> to_int in
  check "single debit" (chips (game after) = chips (game host) - 50 &&
                        chips (member "game" guest) = 980 && table.game.currentBet = 60);
  let* () = status h in
  let* () = close g in
  close h

