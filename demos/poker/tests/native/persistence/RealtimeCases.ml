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
  let participants = PokerRealtime.participants ?store ?wrap_connection
      ~configured_model ~configured_key ~upstream_decision () in
  Middleware.create ~adapter:PokerRealtime.adapter ~participants
    ~resolve_subscription:(fun _ _ -> Lwt.return_none)
    ~load_snapshot:(fun _ _ -> failwith "private query") ()

let connect handler =
  let+ response = handler (Dream.request "") in
  fst (Option.get (M.get_websocket response)), Queue.create ()
let close (socket, _) = Dream_pure.Stream.close socket 1000; Lwt.pause ()
let send (socket, _) fields = M.send socket (Yojson.Safe.to_string (`Assoc fields))
let receive (socket, pending) =
  if not (Queue.is_empty pending) then Lwt.return (Queue.take pending) else
  let+ bytes = M.receive socket in
  let frame = Yojson.Safe.from_string (Option.get bytes) in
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
  | _ -> ()

let read socket n kind =
  let* json = Lwt.catch (fun () -> Lwt_unix.with_timeout 3. (fun () -> receive socket))
      (fun _ -> Lwt.fail_with (Printf.sprintf "waiting for %s on %d" kind n)) in
  if n = 3 && Sys.getenv_opt "POKER_TEST_SOLO_FRAMES" = Some "1" then print_endline (Yojson.Safe.to_string json);
  let actual = member "type" json |> to_string in
  check ("expected " ^ kind ^ ", got " ^ actual) (actual = kind);
  check "channel" (member "channel" json = `String (channel n));
  inspect (`Assoc (List.remove_assoc "credential" (to_assoc json)));
  if List.mem_assoc "credential" (to_assoc json) then
    check "credential envelope" (kind = "snapshot" && match member "credential" json with
      | `String s -> String.length s = 43 | `Null -> true | _ -> false);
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
  let* bridge = connect (PokerStream.handler ~configured_key ~configured_model ~upstream_decision) in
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
  let* () = command socket n sequence (request view body) in
  ack socket n None

let persisted store =
  let handler = Middleware.websocket (runtime ~store ()) in
  let* h = connect handler in
  let* g = connect handler in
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
  let* a = snapshot h 11 1 in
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
  let* a = snapshot h 11 6 in
  let* _ = snapshot g 13 1 in
  let* () = play h 11 7 a C.fold in
  let* final = snapshot h 11 7 in
  let* _ = snapshot g 13 1 in
  let* _ = custom h 11 "archive" in
  let* _ = custom g 13 "archive" in
  let* () = play h 11 8 final {|{"version":1,"type":"replay","number":1,"requestId":7}|} in
  let* replay = custom h 11 "replay" in
  check "completed replay" (List.length (member "events" replay |> to_list) = 2);
  let* () = unsubscribe h 11 in
  let* handoff = snapshot g 13 1 in
  check "acting host" (member "host" (member "room" (state handoff)) = `Bool true);
  let* () = attach h 14 (restore (credential first)) in
  let* restored = snapshot h 14 8 in
  let* _ = custom h 14 "archive" in
  let* _ = snapshot g 13 1 in
  check "restore hand" (game restored = game final && credential restored = credential first);
  let* () = play h 14 9 restored {|{"version":1,"type":"restart"}|} in
  let* rotated = snapshot h 14 9 in
  let* () = ended h 14 "replaced" in
  let* guest = snapshot g 13 1 in
  let* () = ended g 13 "replaced" in
  check "rotated credentials" (credential rotated <> credential first && credential guest <> credential second);
  let* () = attach h 15 (restore (credential rotated)) in
  let* lobby = snapshot h 15 0 in
  let* _ = custom h 15 "archive" in
  let* () = play h 15 1 lobby C.leave in
  let* () = ended h 15 "left" in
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
  let handler = Middleware.websocket (runtime ~store ()) in
  let* h = connect handler in
  let* g = connect handler in
  let* () = attach h 20 (intent "host") in
  let* first = snapshot h 20 0 in
  let* () = attach g 21 (join first) in
  let* _ = snapshot g 21 0 in
  let* lobby = snapshot h 20 0 in
  let* () = play h 20 1 lobby C.deal in
  let* before = snapshot h 20 1 in
  let* _ = snapshot g 21 0 in
  let* () = close h in
  let* h = connect (Middleware.websocket (runtime ~store ~wrap_connection ())) in
  let* () = attach h 22 (restore (credential first)) in
  let* baseline = snapshot h 22 1 in
  let* _ = custom h 22 "archive" in
  let* _ = snapshot g 21 0 in
  let action = request baseline C.raise_to in
  let* () = command h 22 2 action in
  let* () = entered in
  let sender = ended h 22 "resync" and peer = ended g 21 "resync" in
  let* () = Lwt.pause () in
  check "nothing before commit" (Lwt.is_sleeping sender && Lwt.is_sleeping peer);
  Lwt.wakeup_later resume ();
  let* () = Lwt.both sender peer |> Lwt.map ignore in
  let* () = attach g 23 (restore (credential first)) in
  let* actual = snapshot g 23 (if lost then 2 else 1) in
  let* _ = custom g 23 "archive" in
  let revision json = member "revision" (payload json) |> to_int in
  let chips json = member "players" (game json) |> index 0 |> member "chips" |> to_int in
  check "atomic journal" (revision actual = revision before + (if lost then 1 else 0));
  check "one debit or none" (chips actual = chips before - (if lost then 50 else 0));
  let* () = command g 23 2 action in
  let* () = ack g 23 None in
  let* () = if lost then select g (channel 23) else Lwt.return_unit in
  let* retried = snapshot g 23 2 in
  check "receipt and journal agree" (chips retried = chips before - 50 && revision retried = revision before + 1);
  let* () = close h in
  close g

