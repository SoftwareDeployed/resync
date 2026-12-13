open PokerTypes

let get_ok = function Ok value -> value | Error message -> Alcotest.fail message
let dealt () = get_ok (PokerEngine.startHand (PokerEngine.createGame ~seed:42 ()))

let public_state_hides_private_data () =
  let game = dealt () in
  let json = PokerProtocol.public_game_json game in
  let open Yojson.Safe.Util in
  Alcotest.check Alcotest.int "no deck cards" 0 (member "deck" json |> to_list |> List.length);
  Alcotest.check Alcotest.int "no deck cursor" 0 (member "nextCard" json |> to_int);
  Alcotest.check Alcotest.int "no RNG seed" 0 (member "rngSeed" json |> to_int);
  let players = member "players" json |> to_list in
  Alcotest.check Alcotest.int "human cards visible" 2
    (List.hd players |> member "holeCards" |> to_list |> List.length);
  List.tl players
  |> List.iter (fun player ->
         Alcotest.check Alcotest.int "opponent cards hidden" 0
           (member "holeCards" player |> to_list |> List.length);
         Alcotest.check Alcotest.int "card-back count remains public" 2
           (member "holeCardCount" player |> to_int))

let showdown_reveals_only_contenders () =
  let game = dealt () in
  let players = Array.copy game.players in
  players.(1) <- { players.(1) with folded = true };
  let showdown = { game with players; street = Showdown; handOver = true } in
  let json = PokerProtocol.public_game_json showdown in
  let open Yojson.Safe.Util in
  let public_players = member "players" json |> to_list |> Array.of_list in
  Alcotest.check Alcotest.int "folded opponent remains hidden" 0
    (public_players.(1) |> member "holeCards" |> to_list |> List.length);
  Alcotest.check Alcotest.int "showdown contender revealed" 2
    (public_players.(2) |> member "holeCards" |> to_list |> List.length)

let native_snapshot_is_complete () =
  let game = dealt () in
  let private_snapshot = PokerProtocol.native_snapshot game in
  let public_message = PokerProtocol.state_message game in
  Alcotest.check Alcotest.bool "private guard differs from public state" true
    (private_snapshot <> public_message);
  Alcotest.check Alcotest.bool "exact native snapshot is stable" true
    (private_snapshot = PokerProtocol.native_snapshot game)

let parses_versioned_action_intents () =
  (match PokerProtocol.parse_intent
          {|{"version":1,"type":"action","action":{"kind":"raise","amount":80}}|} with
  | Ok (PokerProtocol.Act (RaiseTo 80)) -> ()
  | Ok _ -> Alcotest.fail "wrong action intent"
  | Error message -> Alcotest.fail message);
  Alcotest.check Alcotest.bool "rejects negative sizing" true
    (Result.is_error
       (PokerProtocol.parse_intent
          {|{"version":1,"type":"action","action":{"kind":"bet","amount":-1}}|}));
  Alcotest.check Alcotest.bool "rejects unknown fields" true
    (Result.is_error
       (PokerProtocol.parse_intent
          {|{"version":1,"type":"action","action":{"kind":"fold"},"deck":[]}|}));
  Alcotest.check Alcotest.bool "rejects unsupported versions" true
    (Result.is_error (PokerProtocol.parse_intent {|{"version":2,"type":"deal"}|}))

let builds_request_from_native_state () =
  let game = dealt () in
  let acting = Option.get game.currentPlayer in
  let request = PokerProtocol.decision_request game acting in
  Alcotest.check Alcotest.int "native acting seat" acting request.snapshot.acting_seat;
  Alcotest.check Alcotest.int "only acting private cards supplied" 2
    (List.length request.snapshot.acting_player.hole_cards);
  Alcotest.check Alcotest.int "native pot" (PokerEngine.potTotal game) request.snapshot.pot;
  let body = JevDecision.upstream_body ~model:"jev-latest" request in
  let open Yojson.Safe.Util in
  let state = Yojson.Safe.from_string body |> member "state" in
  Alcotest.check Alcotest.bool "no deck upstream" true (member "deck" state = `Null);
  member "public_players" state |> to_list
  |> List.iter (fun player ->
         Alcotest.check Alcotest.bool "public player has no hole cards" true
           (member "hole_cards" player = `Null))

let origin_validation () =
  Alcotest.check Alcotest.bool "foreign origin rejected" false
    (PokerProtocol.origin_allowed ~origin:(Some "https://evil.example") ~host:(Some "localhost:8090"));
  Alcotest.check Alcotest.bool "loopback origin allowed" true
    (PokerProtocol.origin_allowed ~origin:(Some "http://localhost:8090") ~host:(Some "localhost:8090"));
  Alcotest.check Alcotest.bool "HTTPS loopback origin allowed" true
    (PokerProtocol.origin_allowed ~origin:(Some "https://localhost:8090") ~host:(Some "localhost:8090"));
  Alcotest.check Alcotest.bool "missing host rejected when origin present" false
    (PokerProtocol.origin_allowed ~origin:(Some "https://evil.example") ~host:None);
  Alcotest.check Alcotest.bool "non-browser client without Origin allowed" true
    (PokerProtocol.origin_allowed ~origin:None ~host:None);
  Alcotest.check Alcotest.bool "default HTTP port matches" true
    (PokerProtocol.origin_allowed ~origin:(Some "http://localhost") ~host:(Some "localhost:80"));
  Alcotest.check Alcotest.bool "default HTTPS port matches" true
    (PokerProtocol.origin_allowed ~origin:(Some "https://example.com") ~host:(Some "example.com:443"));
  Alcotest.check Alcotest.bool "trailing slash accepted" true
    (PokerProtocol.origin_allowed ~origin:(Some "http://localhost:8090/") ~host:(Some "localhost:8090"))

let private_room_intents () =
  let parse text = PokerProtocol.parse_intent text in
  let check = Alcotest.check Alcotest.bool in
  check "host" true (parse {|{"version":1,"type":"host"}|} = Ok PokerProtocol.Host);
  check "leave" true (parse {|{"version":1,"type":"leave"}|} = Ok PokerProtocol.Leave);
  check "join" true
    (parse {|{"version":1,"type":"join","code":"abcdefghijklmnopqrstuv_-"}|}
     = Ok (PokerProtocol.Join "abcdefghijklmnopqrstuv_-"));
  Array.iter (fun text -> check "reject forged seat or invalid link" true (Result.is_error (parse text)))
    [| {|{"version":1,"type":"host","seat":3}|};
       {|{"version":1,"type":"join","code":"abcdefghijklmnopqrstuv_-","seat":0}|};
       {|{"version":1,"type":"join","code":"../abcdefghijklmnopqrstu"}|};
       {|{"version":1,"type":"join","code":"too-short"}|};
       {|{"version":1,"type":"action","seat":3,"action":{"kind":"call"}}|} |]

let heads_up_privacy () =
  let first = ref `Null and other = ref `Null in
  let receive latest data = latest := Yojson.Safe.from_string data in
  let code = String.make 24 'a' in
  let timers = Queue.create () in
  let after_hand callback = Queue.add callback timers in
  let host = get_ok (PokerRoom.host ~after_hand ~code ~send:(receive first)) in
  let rejected label result = Alcotest.check Alcotest.bool label true (Result.is_error result) in
  rejected "no phantom opponents" (PokerRoom.handle host Deal);
  let guest = get_ok (PokerRoom.join ~code ~send:(receive other)) in
  rejected "guests cannot deal" (PokerRoom.handle guest Deal);
  rejected "no Jev at a private table" (PokerRoom.handle host (Set_mode Jev));
  get_ok (PokerRoom.handle host Deal);
  rejected "no late seats" (PokerRoom.join ~code ~send:ignore);
  rejected "no mid-hand reset" (PokerRoom.handle host Restart);
  rejected "out of turn" (PokerRoom.handle guest (Act Fold));
  let open Yojson.Safe.Util in
  let check = Alcotest.check Alcotest.int in
  let view state dealer =
    let g = member "game" !state in
    check "relative dealer" dealer (member "dealer" g |> to_int);
    check "heads-up button posts small blind" dealer (member "smallBlind" g |> to_int);
    check "button acts first preflop" dealer (member "currentPlayer" g |> to_int);
    check "no RNG" 0 (member "rngSeed" g |> to_int);
    check "no deck" 0 (member "deck" g |> to_list |> List.length);
    let players = member "players" g |> to_list |> Array.of_list in
    Array.iteri (fun i p ->
        check "relative id" i (member "id" p |> to_int);
        check "public card backs" (if i mod 3 = 0 then 2 else 0) (member "holeCardCount" p |> to_int);
        check "only my two cards" (if i = 0 then 2 else 0) (member "holeCards" p |> to_list |> List.length)) players;
    member "holeCards" players.(0) in
  Alcotest.check Alcotest.bool "distinct hands" true (view first 0 <> view other 3);
  get_ok (PokerRoom.handle host (Act Call));
  get_ok (PokerRoom.handle guest (Act Check));
  let field name state = member name (member "game" !state) in
  Alcotest.check Alcotest.bool "same flop" true (field "board" first = field "board" other);
  check "big blind acts first on flop" 0 (field "currentPlayer" other |> to_int);
  get_ok (PokerRoom.handle guest (Act Fold));
  check "no folded face" 0 (field "players" first |> index 3 |> member "holeCards" |> to_list |> List.length);
  check "one timer for both sockets" 1 (Queue.length timers);
  check "show result before the next hand" 1 (field "handNumber" first |> to_int);
  let resume = Queue.take timers in
  resume ();
  check "next hand dealt to host" 2 (field "handNumber" first |> to_int);
  check "next hand dealt to guest" 2 (field "handNumber" other |> to_int);
  check "dealer rotates" 0 (field "dealer" other |> to_int);
  get_ok (PokerRoom.handle guest (Act Fold));
  resume ();
  check "old callback cannot skip the result" 2 (field "handNumber" first |> to_int);
  get_ok (PokerRoom.handle host Restart);
  Queue.take timers ();
  check "reopening cancels the pending deal" 0 (field "handNumber" first |> to_int);
  get_ok (PokerRoom.handle host Deal);
  get_ok (PokerRoom.handle host (Act Fold));
  PokerRoom.leave guest;
  Queue.take timers ();
  check "remaining host can invite again" 0 (field "handNumber" first |> to_int);
  PokerRoom.leave host;
  rejected "empty room expires" (PokerRoom.join ~code ~send:ignore)

let full_table_and_disconnect () =
  let code = String.make 24 'b' in
  let timers = Queue.create () in
  let after_hand callback = Queue.add callback timers in
  let host = get_ok (PokerRoom.host ~after_hand ~code ~send:ignore) in
  let guests = Array.init 5 (fun _ -> get_ok (PokerRoom.join ~code ~send:ignore)) in
  Alcotest.check Alcotest.bool "no seventh player" true (Result.is_error (PokerRoom.join ~code ~send:ignore));
  get_ok (PokerRoom.handle host Deal);
  let t = host.table in
  let check = Alcotest.check Alcotest.int in
  check "six human seats" 6 (PokerEngine.fundedCount t.game);
  check "first action at seat 3" guests.(0).seat (Option.get t.game.currentPlayer);
  PokerRoom.leave guests.(0);
  Alcotest.check Alcotest.bool "disconnected actor folds" true t.game.players.(3).folded;
  PokerRoom.leave host;
  check "host changes" guests.(1).seat t.host;
  while not t.game.handOver do
    let seat = Option.get t.game.currentPlayer in
    let actor = Option.get (Array.find_opt (fun (m : PokerRoom.member) -> m.seat = seat) guests) in
    get_ok (PokerRoom.handle actor (Act Fold))
  done;
  check "only the final fold schedules a deal" 1 (Queue.length timers);
  Queue.take timers ();
  check "next hand after host transfer" 2 t.game.handNumber;
  check "seat zero not required" 4 (PokerEngine.fundedCount t.game);
  check "vacated hands removed" 0 (Array.length t.game.players.(0).holeCards);
  Array.iteri (fun i guest -> if i > 0 then PokerRoom.leave guest) guests

let () =
  Alcotest.run "poker stream protocol"
    [ ("privacy", [
        Alcotest.test_case "public state hides private data" `Quick public_state_hides_private_data;
        Alcotest.test_case "showdown reveals only contenders" `Quick showdown_reveals_only_contenders;
        Alcotest.test_case "native snapshot remains private and exact" `Quick native_snapshot_is_complete;
      ]);
      ("intents", [Alcotest.test_case "parses versioned action intents" `Quick parses_versioned_action_intents]);
      ("friends", [
        Alcotest.test_case "strict room intents" `Quick private_room_intents;
        Alcotest.test_case "private hands, heads-up betting and expiry" `Quick heads_up_privacy;
        Alcotest.test_case "capacity, departure and host transfer" `Quick full_table_and_disconnect;
      ]);
      ("Jev adapter", [Alcotest.test_case "builds request from native state" `Quick builds_request_from_native_state]);
      ("security", [Alcotest.test_case "validates WebSocket origins" `Quick origin_validation]);
    ]
