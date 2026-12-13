open PokerTypes

let ok = function Ok value -> value | Error message -> Alcotest.fail message
let check = Alcotest.check Alcotest.bool
let amount = Alcotest.check Alcotest.int
let wire json = Yojson.Safe.from_string (Yojson.Safe.to_string json)
let snapshot game = PokerProtocol.game_json ~view:Native_snapshot game

let round_trip game =
  let restored = PokerCheckpoint.game_of_json (wire (snapshot game)) in
  check "exact private game" true (game = restored);
  restored

let deal () = ok (PokerEngine.startHand ~paced:true (PokerEngine.createGame ~seed:42 ()))
let act game action =
  let seat = Option.get game.currentPlayer in
  ok (PokerEngine.applyAction ~paced:true game seat action)

let actions () =
  let lobby = PokerEngine.createGame ~seed:42 () in
  let game = round_trip (ok (PokerEngine.startHand (round_trip lobby))) in
  let folded = round_trip (act game Fold) in
  let raised = round_trip (act folded (RaiseTo 80)) in
  let called = round_trip (act raised Call) in
  check "same next action after recovery" true (act called Call = act (act raised Call) Call)

let runout () =
  let game = ref (deal ()) in
  for _seat = 1 to PokerEngine.playerCount do
    game := round_trip (act !game AllIn)
  done;
  check "locked before flop" true (PokerEngine.isRunout !game);
  for _street = 1 to 4 do
    game := round_trip (PokerEngine.advanceStreet ~paced:true !game)
  done;
  check "settled" true ((!game).handOver && (!game).street = Showdown)

let corrupt () =
  let game = deal () in
  let reject json =
    match PokerCheckpoint.game_of_json json with
    | exception Invalid_argument _ -> ()
    | _ -> Alcotest.fail "invalid checkpoint accepted" in
  reject (PokerProtocol.public_game_json game);
  List.iter (fun broken -> reject (snapshot broken))
    [ { game with dealer = -1 }; { game with currentPlayer = Some PokerEngine.playerCount };
      { game with players = Array.sub game.players 0 5 };
      { game with deck = Array.sub game.deck 0 51 };
      { game with deadPot = -1 };
      { game with deadPot = PokerEngine.playerCount * PokerEngine.smallBlindAmount };
      { game with players = Array.map (fun p ->
          if p.id = game.bigBlind then { p with holeCards = [||]; folded = true } else p) game.players };
      { game with nextCard = game.nextCard + 1 };
      { game with players = Array.map (fun p -> { p with id = 0 }) game.players } ]

let wall = 1_800_000_000_000
let grant () =
  let time = ref 100_000 in
  let c = PokerClock.create (fun () -> !time) in
  PokerClock.observe c ~playing:true ~acting:true;
  time := 120_000;
  check "grant accepted" true (PokerClock.extend c 1);
  time := 132_000;
  wire (PokerCheckpoint.clock_json ~wall_ms:wall c)

let corrupt_blinds () =
  let now () = 0 in
  let clock = PokerClock.create now in
  let reject () =
    let snapshot = wire (PokerCheckpoint.clock_json ~wall_ms:wall clock) in
    match PokerCheckpoint.clock_of_json ~wall_ms:wall ~now snapshot with
    | exception Invalid_argument _ -> ()
    | _ -> Alcotest.fail "invalid blind state accepted" in
  clock.missed <- PokerEngine.bigBlindAmount;
  reject ();
  clock.sitting_out <- true;
  clock.missed <- 2 * PokerEngine.bigBlindAmount;
  reject ();
  clock.missed <- 0;
  clock.returning <- Post;
  reject ()

let regular_turn () =
  let time = ref 450_000 in
  let c = PokerClock.create (fun () -> !time) in
  PokerClock.observe c ~playing:true ~acting:true;
  time := 458_000;
  let json = wire (PokerCheckpoint.clock_json ~wall_ms:wall c) in
  let restored = PokerCheckpoint.clock_of_json ~wall_ms:(wall + 12_000) ~now:(fun () -> 20) json in
  check "regular deadline includes downtime" true (PokerClock.due restored = `Wait 10_000);
  check "same turn can request time" true (PokerClock.extend restored 1)

let disconnected_grant () =
  let json = grant () in
  let restore elapsed =
    PokerCheckpoint.clock_of_json ~wall_ms:(wall + elapsed) ~now:(fun () -> 7) json in
  let active = restore 3_000 in
  check "grant keeps running" true (PokerClock.due active = `Wait 5_000);
  PokerClock.finish_turn active;
  amount "charges both sides of restart" 25_000 active.bank;
  PokerClock.observe active ~playing:true ~acting:true;
  amount "turn serial continues" 2 active.serial;
  let expired = restore 900_000 in
  check "expired turn, not expired connection" true (PokerClock.due expired = `Fold);
  check "cannot extend after expiry" false (PokerClock.extend expired 1);
  PokerClock.finish_turn expired;
  amount "charged only reserved time" 20_000 expired.bank;
  check "new idle lease" true (PokerClock.due expired = `Wait PokerClock.idle_ms)

let disconnected_refill () =
  let time = ref 0 in
  let c = PokerCheckpoint.clock_of_json ~wall_ms:wall ~now:(fun () -> !time) (grant ()) in
  PokerClock.finish_turn c;
  time := 70_000;
  let json = wire (PokerCheckpoint.clock_json ~wall_ms:(wall + !time) c) in
  time := 100;
  let restored = PokerCheckpoint.clock_of_json ~wall_ms:(wall + 500_000) ~now:(fun () -> !time) json in
  PokerClock.observe restored ~playing:true ~acting:false;
  amount "no disconnected credits" 28_000 restored.bank;
  amount "live cooldown preserved" 5_000 restored.refill_in;
  time := 5_100;
  PokerClock.accrue restored !time;
  amount "refills on live play" 29_000 restored.bank

let cases : unit Alcotest.test_case list =
  [ Alcotest.test_case "deal and actions" `Quick actions;
    Alcotest.test_case "all-in runout to showdown" `Quick runout;
    Alcotest.test_case "reject corrupt or redacted state" `Quick corrupt;
    Alcotest.test_case "reject impossible blind debts and choices" `Quick corrupt_blinds;
    Alcotest.test_case "regular turn across restart" `Quick regular_turn;
    Alcotest.test_case "disconnected grant expiry" `Quick disconnected_grant;
    Alcotest.test_case "refill paused across restart" `Quick disconnected_refill ]
