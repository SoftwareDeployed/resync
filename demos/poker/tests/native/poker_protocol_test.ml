open PokerTypes

let room_message = function
  | PokerProtocol.State json | Clock json -> Yojson.Safe.from_string (PokerProtocol.message json)
  | _ -> failwith "unexpected room delivery"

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

let face_up_is_solo_only () =
  let game = dealt () in
  let open Yojson.Safe.Util in
  let state ?room ?cards_face_up game =
    PokerProtocol.state_message ?room ?cards_face_up game
    |> Yojson.Safe.from_string |> member "game" in
  let cards game i = member "players" game |> index i |> member "holeCards" in
  let normal = state game in
  let debug = state ~cards_face_up:true game in
  Alcotest.check Alcotest.bool "off by default" true (normal = state ~cards_face_up:false game);
  Alcotest.check Alcotest.bool "private room cannot opt in" true
    (state ~room:(`Assoc []) ~cards_face_up:true game = normal);
  Array.iteri (fun i (p : player) ->
      Alcotest.check Alcotest.bool "actual dealt cards" true
        (cards debug i = PokerProtocol.cards_json p.holeCards)) game.players;
  List.iter (fun key ->
      Alcotest.check Alcotest.bool key true (member key debug = member key normal))
    ["deck"; "nextCard"; "rngSeed"; "board"; "history"];
  let actor = Option.get game.currentPlayer in
  let folded = get_ok (PokerEngine.applyAction game actor Fold) in
  let after = state ~cards_face_up:true folded in
  Alcotest.check Alcotest.bool "folded hand redacted" true (cards after actor = `List []);
  Alcotest.check Alcotest.int "muck still counts the cards" 2
    (member "players" after |> index actor |> member "holeCardCount" |> to_int);
  Alcotest.check Alcotest.bool "client cannot request a reveal" true
    (Result.is_error (PokerProtocol.parse_intent {|{"version":1,"type":"deal","cardsFaceUp":true}|}))

let decision_panel_status () =
  let open Yojson.Safe.Util in
  let status available show_jev_decisions =
    PokerProtocol.status_message ~available ~show_jev_decisions ~model:"jev-latest" PokerProtocol.Jev
    |> Yojson.Safe.from_string in
  let visible s = member "showJevDecisions" s |> to_bool in
  Alcotest.check Alcotest.bool "shown with key" true (visible (status true true));
  Alcotest.check Alcotest.bool "hidden without key" false (visible (status false true));
  let hidden = status true false in
  Alcotest.check Alcotest.bool "hidden by configuration" false (visible hidden);
  Alcotest.check Alcotest.bool "still available" true (member "available" hidden |> to_bool);
  Alcotest.check Alcotest.string "engine unchanged" "jev" (member "opponentMode" hidden |> to_string);
  Alcotest.check Alcotest.bool "no panel intent" true (Result.is_error
    (PokerProtocol.parse_intent {|{"version":1,"type":"mode","mode":"jev","showJevDecisions":true}|}))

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
  check "time" true (parse {|{"version":1,"type":"time","turn":4}|} = Ok (PokerProtocol.Time 4));
  check "resume" true (parse {|{"version":1,"type":"resume"}|} = Ok PokerProtocol.Resume);
  check "wait for big blind" true
    (parse {|{"version":1,"type":"return","choice":"wait"}|} = Ok (PokerProtocol.Return false));
  check "post missed blinds" true
    (parse {|{"version":1,"type":"return","choice":"post"}|} = Ok (PokerProtocol.Return true));
  check "host" true (parse {|{"version":1,"type":"host"}|} = Ok PokerProtocol.Host);
  check "leave" true (parse {|{"version":1,"type":"leave"}|} = Ok PokerProtocol.Leave);
  check "join" true
    (parse {|{"version":1,"type":"join","code":"abcdefghijklmnopqrstuv_-"}|}
     = Ok (PokerProtocol.Join "abcdefghijklmnopqrstuv_-"));
  Array.iter (fun text -> check "reject forged seat or invalid link" true (Result.is_error (parse text)))
    [| {|{"version":1,"type":"time","turn":4,"amount":30000}|};
       {|{"version":1,"type":"resume","seat":3}|};
       {|{"version":1,"type":"return","choice":"free"}|};
       {|{"version":1,"type":"return","choice":"post","amount":1}|};
       {|{"version":1,"type":"host","seat":3}|};
       {|{"version":1,"type":"join","code":"abcdefghijklmnopqrstuv_-","seat":0}|};
       {|{"version":1,"type":"join","code":"../abcdefghijklmnopqrstu"}|};
       {|{"version":1,"type":"join","code":"too-short"}|};
       {|{"version":1,"type":"action","seat":3,"action":{"kind":"call"}}|} |]

let test_clock () = PokerClock.create (fun () -> 0)

let heads_up_privacy () =
  let first = ref `Null and other = ref `Null in
  let receive latest data = latest := room_message data in
  let code = String.make 24 'a' in
  let timers = Queue.create () in
  let after_hand callback = Queue.add callback timers in
  let host = get_ok (PokerRoom.host ~clock:(test_clock ()) ~after_hand ~code ~send:(receive first)) in
  let rejected label result = Alcotest.check Alcotest.bool label true (Result.is_error result) in
  rejected "no phantom opponents" (PokerRoom.handle host Deal);
  let guest = get_ok (PokerRoom.join ~clock:(test_clock ()) ~code ~send:(receive other)) in
  rejected "guests cannot deal" (PokerRoom.handle guest Deal);
  rejected "no Jev at a private table" (PokerRoom.handle host (Set_mode Jev));
  get_ok (PokerRoom.handle host Deal);
  rejected "no late seats" (PokerRoom.join ~clock:(test_clock ()) ~code ~send:ignore);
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
  rejected "empty room expires" (PokerRoom.join ~clock:(test_clock ()) ~code ~send:ignore)

let paced_room_runout () =
  let code = String.make 24 'r' and timers = Queue.create () in
  let after_hand f = Queue.add f timers in
  let views = Array.make 3 `Null in
  let receive i data = views.(i) <- room_message data in
  let host = get_ok (PokerRoom.host ~clock:(test_clock ()) ~after_hand ~code ~send:(receive 0)) in
  let join i = get_ok (PokerRoom.join ~clock:(test_clock ()) ~code ~send:(receive i)) in
  let big = join 1 in
  let small = join 2 in
  let t = host.table in
  let act player intent = get_ok (PokerRoom.handle player intent) in
  let open Yojson.Safe.Util in
  let check = Alcotest.check Alcotest.bool and int = Alcotest.check Alcotest.int in
  act host Deal;
  let initial = t.game in
  let chips = PokerEngine.chipTotal initial in
  let inspect ~reveal ~over ~board ~award =
    int "chips conserved" chips (PokerEngine.chipTotal t.game);
    int "one table timer only when locked or settled" (if reveal then 1 else 0) (Queue.length timers);
    check "locked until settlement" (reveal && not over) (PokerEngine.isRunout t.game);
    Array.iteri (fun i (viewer : PokerRoom.member) ->
        let state = views.(i) in
        let field key = member key (member "game" state) in
        check "hand status" over (field "handOver" |> to_bool);
        int "award only at showdown" award (field "awardedPot" |> to_int);
        check "no actor while exposed" reveal (field "currentPlayer" = `Null);
        check "no clock while exposed" reveal (member "clock" state = `Null);
        check "no future cards" true (field "deck" = `List []);
        int "no cursor" 0 (field "nextCard" |> to_int);
        int "no seed" 0 (field "rngSeed" |> to_int);
        check "only the dealt board prefix" true
          (field "board" = PokerProtocol.cards_json (Array.sub initial.deck initial.nextCard board));
        Array.iteri (fun seat (p : player) ->
            let relative = (seat + PokerRoom.capacity - viewer.seat) mod PokerRoom.capacity in
            let visible = seat = viewer.seat || (reveal && (seat = host.seat || seat = big.seat)) in
            let expected = if visible then PokerProtocol.cards_json p.holeCards else `List [] in
            check "only own hand and exposed contenders" true
              (member "holeCards" (index relative (field "players")) = expected)) initial.players)
      [| host; big; small |]
  in
  let pending () = inspect ~reveal:false ~over:false ~board:0 ~award:0 in
  act host (Act AllIn);
  pending ();
  act small (Act Fold);
  pending ();
  act big (Act Call);
  let pot = PokerEngine.potTotal t.game in
  int "two stacks and folded small blind" (chips / 3 * 2 + PokerEngine.smallBlindAmount) pot;
  let tick () =
    let callback = Queue.take timers in
    callback ();
    let advanced = t.game in
    callback ();
    check "replayed timer cannot advance again" true (t.game == advanced)
  in
  List.iter (fun board ->
      inspect ~reveal:true ~over:false ~board ~award:0;
      List.iter (fun intent -> check "cannot interrupt runout" true
          (Result.is_error (PokerRoom.handle host intent))) [Deal; Restart; Act Fold; Time 1];
      tick ()) [0; 3; 4; 5];
  inspect ~reveal:true ~over:true ~board:5 ~award:pot;
  check "settled at showdown" true (t.game.street = Showdown);
  tick ();
  int "single next deal" 2 t.game.handNumber;
  int "back to live betting" 0 (Queue.length timers);
  List.iter PokerRoom.leave [small; big; host]

let full_table_and_disconnect () =
  let code = String.make 24 'b' in
  let timers = Queue.create () in
  let after_hand callback = Queue.add callback timers in
  let host = get_ok (PokerRoom.host ~clock:(test_clock ()) ~after_hand ~code ~send:ignore) in
  let guests = Array.init 5 (fun _ -> get_ok (PokerRoom.join ~clock:(test_clock ()) ~code ~send:ignore)) in
  Alcotest.check Alcotest.bool "no seventh player" true (Result.is_error (PokerRoom.join ~clock:(test_clock ()) ~code ~send:ignore));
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

let heartbeat () =
  let check = Alcotest.check Alcotest.bool in
  check "ping ignores JSON spacing" true
    (PokerProtocol.parse_frame {|{ "type" : "ping" }|} = Ok `Ping);
  check "ping is not a game action" true
    (Result.is_error (PokerProtocol.parse_intent {|{"type":"ping"}|}));
  check "extra fields are not a transport frame" true
    (Result.is_error (PokerProtocol.parse_frame {|{"type":"ping","action":"deal"}|}))

let clock_bank () =
  let now = ref 0 in
  let c = PokerClock.create (fun () -> !now) in
  let check = Alcotest.check Alcotest.bool in
  let amount = Alcotest.check Alcotest.int in
  let start () = PokerClock.observe c ~playing:true ~acting:true in
  let finish () = PokerClock.finish_turn c in
  let extend n = PokerClock.extend c n in
  start ();
  check "30 seconds at the start" true (PokerClock.due c = `Wait 30000);
  now := 19999;
  check "too early" false (extend 1);
  now := 20000;
  check "one grant" true (extend 1);
  check "no double tap" false (extend 1);
  now := 26000;
  finish ();
  amount "unused time stays banked" 30000 c.bank;
  start ();
  now := 46000;
  check "old turn request" false (extend 1);
  check "new turn" true (extend 2);
  now := 59000;
  finish ();
  amount "only overrun charged" 27000 c.bank;
  start ();
  List.iter (fun ms -> now := ms; check "can use remaining time" true (extend 3))
    [79000; 89000; 99000];
  now := 110000;
  check "balance limits grant" false (extend 3);
  check "only six seconds left" true (PokerClock.due c = `Wait 6000);
  now := 116000;
  check "late" false (extend 3);
  check "must fold" true (PokerClock.due c = `Fold);
  finish ();
  amount "bank exhausted" 0 c.bank;
  now := 190999;
  PokerClock.accrue c !now;
  amount "cooldown plus one refill interval" 0 c.bank;
  now := 191000;
  PokerClock.accrue c !now;
  amount "one second restored" 1000 c.bank;
  PokerClock.observe c ~playing:false ~acting:false;
  now := 300000;
  start ();
  amount "no refill outside active play" 1000 c.bank;
  finish ();
  now := 599999;
  check "passive updates do not renew lease" true (PokerClock.due c = `Wait 1);
  now := 600000;
  check "ten minute idle deadline" true (PokerClock.due c = `Disconnect);
  let lobby = PokerClock.create (fun () -> !now) in
  now := 610000;
  PokerClock.activity lobby;
  now := 1200000;
  check "player activity renews lease" true (PokerClock.due lobby = `Wait 10000);
  now := 1210000;
  check "idle lobby expires too" true (PokerClock.due lobby = `Disconnect)

let timeouts () =
  let now = ref 0 and timers = Queue.create () in
  let after_hand f = Queue.add f timers in
  let clock () = PokerClock.create (fun () -> !now) in
  let a = clock () and b = clock () in
  let first = ref `Null and other = ref `Null in
  let receive latest data = latest := room_message data in
  let code = String.make 24 'z' in
  let host = get_ok (PokerRoom.host ~clock:a ~after_hand ~code ~send:(receive first)) in
  let guest = get_ok (PokerRoom.join ~clock:b ~code ~send:(receive other)) in
  let open Yojson.Safe.Util in
  let check = Alcotest.check Alcotest.bool in
  let int = Alcotest.check Alcotest.int in
  let field json key = member key (member "clock" !json) in
  let act member action = get_ok (PokerRoom.handle member action) in
  act host Deal;
  int "private turn number" 1 (field first "turn" |> to_int);
  int "opponents see countdown" 30000 (field other "remainingMs" |> to_int);
  check "no opponent bank or alert token" true
    (field other "bankMs" = `Null && field other "turn" = `Null);
  now := 23000;
  check "cannot extend another player's turn" true (Result.is_error (PokerRoom.handle guest (Time 1)));
  act host (Time 1);
  int "observer follows extension" 17000 (field other "remainingMs" |> to_int);
  now := 40000;
  get_ok (PokerRoom.timeout host);
  check "fold on expiry" true (host.table.game.handOver && host.table.game.players.(0).folded);
  int "charge only extension" 20000 a.bank;
  check "owner marked away" true (member "sittingOut" !first = `List [`Int 0]);
  check "observer gets relative seat" true (member "sittingOut" !other = `List [`Int 3]);
  check "heads-up table pauses" true (Queue.is_empty timers && not (PokerRoom.can_deal host.table));
  check "manual deal cannot farm away seat" true (Result.is_error (PokerRoom.handle host Deal));
  int "no blind missed on a paused table" 0 a.missed;
  int "no chips taken" 990 host.table.game.players.(0).chips;
  act host Resume;
  check "return does not un-fold" true (not a.sitting_out && host.table.game.players.(0).folded);
  Queue.take timers ();
  int "a single new hand starts" 2 host.table.game.handNumber;
  act guest (Act Call);
  check "return gets a real turn" true (Option.is_some a.turn);
  int "same bank across hands" 20000 a.bank;
  now := 70000;
  get_ok (PokerRoom.timeout host);
  check "one player cannot continue alone" true (Queue.is_empty timers && not (PokerRoom.can_deal host.table));
  int "no passive lease renewal" 600000 a.idle_at;
  act host Resume;
  int "only one pending deal on return" 1 (Queue.length timers);
  check "duplicate resume rejected" true (Result.is_error (PokerRoom.handle host Resume));
  Queue.take timers ();
  int "resumed table" 3 host.table.game.handNumber;
  PokerRoom.leave host;
  PokerRoom.leave guest

let opponent_timing () =
  let game = dealt () in
  let seat = Option.get game.currentPlayer in
  let range name g low high =
    Alcotest.(check int) (name ^ " minimum") low (PokerPace.target_ms ~draw:(fun _ -> 0) g seat);
    Alcotest.(check int) (name ^ " maximum") high (PokerPace.target_ms ~draw:pred g seat)
  in
  range "opening" game 900 1650;
  range "flop" { game with street = Flop } 1250 2150;
  range "river" { game with street = River } 1550 2650;
  range "large raise" { game with currentBet = 700 } 1900 3450;
  range "all-in call" { game with currentBet = game.players.(seat).chips } 1900 3450;
  let after elapsed = PokerPace.remaining_seconds ~target:3000 ~elapsed in
  Alcotest.(check (float 0.001)) "fast inference uses remaining time" 2.75 (after 250);
  Alcotest.(check (float 0.001)) "no delay after slow inference" 0. (after 5000)

let () =
  Alcotest.run "poker stream protocol"
    [ ("checkpoints", CheckpointCases.cases);
      ("missed blinds", BlindCases.cases);
      ("privacy", [
        Alcotest.test_case "public state hides private data" `Quick public_state_hides_private_data;
        Alcotest.test_case "showdown reveals only contenders" `Quick showdown_reveals_only_contenders;
        Alcotest.test_case "face-up debug is solo only" `Quick face_up_is_solo_only;
        Alcotest.test_case "decision panel is independent of Jev mode" `Quick decision_panel_status;
        Alcotest.test_case "native snapshot remains private and exact" `Quick native_snapshot_is_complete;
      ]);
      ("intents", [Alcotest.test_case "parses versioned action intents" `Quick parses_versioned_action_intents]);
      ("clock", [
        Alcotest.test_case "transport heartbeat" `Quick heartbeat;
        Alcotest.test_case "variable opponent timing counts inference" `Quick opponent_timing;
        Alcotest.test_case "turn grants, refill and idle lease" `Quick clock_bank;
        Alcotest.test_case "observer clocks, auto-fold and return" `Quick timeouts;
      ]);
      ("friends", [
        Alcotest.test_case "strict room intents" `Quick private_room_intents;
        Alcotest.test_case "private hands, heads-up betting and expiry" `Quick heads_up_privacy;
        Alcotest.test_case "all-in privacy and paced room runout" `Quick paced_room_runout;
        Alcotest.test_case "capacity, departure and host transfer" `Quick full_table_and_disconnect;
      ]);
      ("Jev adapter", [Alcotest.test_case "builds request from native state" `Quick builds_request_from_native_state]);
      ("security", [Alcotest.test_case "validates WebSocket origins" `Quick origin_validation]);
    ]
