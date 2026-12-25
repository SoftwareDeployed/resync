open PokerTypes
module Room = PokerRoom
let ok = function Ok x -> x | Error message -> Alcotest.fail message
let amount = Alcotest.check Alcotest.int
let check label value = Alcotest.(check bool) label true value
let member table seat : Room.member = { table; seat }
let clock (table : Room.table) seat = (Option.get table.seats.(seat)).clock
let handle t i action = ok (Room.handle (member t i) action)
let timeout t i = ok (Room.timeout (member t i))
let deal t = handle t 0 Deal
let rec finish (t : Room.table) =
  if not t.game.handOver then begin
    handle t (Option.get t.game.currentPlayer) (Act Fold);
    finish t
  end

let with_room n test =
  let code = String.make 24 'y' in
  let messages = Array.make Room.capacity `Null in
  let send i = function
    | PokerProtocol.State json | Clock json -> messages.(i) <- json
    | _ -> failwith "unexpected room event" in
  let now () = 0 in
  let host = ok (Room.host ~clock:(PokerClock.create now) ~after_hand:ignore ~code ~send:(send 0)) in
  Fun.protect ~finally:(fun () -> Room.dispose host.table) (fun () ->
      for j = 1 to n - 1 do
        ignore (ok (Room.join ~clock:(PokerClock.create now) ~code ~send:(send Room.seating.(j))))
      done;
      deal host.table;
      test host.table messages)

let saved (t : Room.table) =
  let now () = 0 and wall_ms = 100_000 in
  let seats = Array.map (Option.map (fun (c : Room.connection) ->
      let clock = PokerCheckpoint.clock_json ~wall_ms c.clock
        |> PokerCheckpoint.clock_of_json ~wall_ms ~now in
      {c with clock})) t.seats in
  Room.create ~code:t.code ~after_hand:ignore ~seats ~host:t.host
    ~game:(CheckpointCases.round_trip t.game)

let early_return () = with_room 6 (fun t _ ->
    handle t 3 (Act Fold);
    timeout t 4;
    finish t;
    deal t;
    amount "BB has not reached seat four" 3 t.game.bigBlind;
    amount "no missed blind" 0 (clock t 4).missed;
    check "cannot pre-post" (Result.is_error (Room.handle (member t 4) (Return true)));
    handle t 4 Resume;
    check "no mid-hand admission" (t.game.players.(4).holeCards = [||]);
    check "no refill for a skipped hand" (not (clock t 4).playing);
    finish t;
    deal t;
    amount "natural BB next hand" 4 t.game.bigBlind;
    amount "no penalty" 980 t.game.players.(4).chips)

let wait () = with_room 3 (fun t messages ->
    timeout t 0;
    finish t;
    deal t;
    let p = t.game.players.(0) in
    amount "skipped BB only" 20 (clock t 0).missed;
    amount "skipped stack untouched" 1000 p.chips;
    check "not dealt, not busted" (p.folded && not p.busted && p.holeCards = [||]);
    amount "only two hands" 4 t.game.nextCard;
    let open Yojson.Safe.Util in
    let blind i key = member key (member "blind" messages.(i)) in
    let away = messages.(1) |> member "game" |> member "players" |> index 5 in
    amount "no hidden cards on observer view" 0 (away |> member "holeCardCount" |> to_int);
    amount "owner sees own debt" 20 (blind 0 "owed" |> to_int);
    amount "opponent sees own debt" 0 (blind 1 "owed" |> to_int);
    check "no free return" (Result.is_error (Room.handle {table = t; seat = 0} Resume));
    handle t 0 (Return false);
    check "waiting privately" (blind 0 "choice" = `String "wait");
    let t = saved t in
    finish t;
    deal t;
    amount "other active seat takes BB" 3 t.game.bigBlind;
    amount "no extra blind paid while waiting" 1000 t.game.players.(0).chips;
    amount "missed SB follows BB" 30 (clock t 0).missed;
    check "waiter has no clock" ((clock t 0).turn = None && not (clock t 0).playing);
    finish t;
    deal t;
    amount "waiter returns at natural BB" 0 t.game.bigBlind;
    amount "one BB only" 980 t.game.players.(0).chips;
    amount "debt cleared" 0 (clock t 0).missed;
    amount "three live hands" 6 t.game.nextCard;
    amount "conserved across rotation" 3000 (PokerEngine.chipTotal t.game))

let post () = with_room 6 (fun t _ ->
    timeout t 3;
    finish t;
    deal t;
    handle t 3 (Return false);
    handle t 3 (Return true);
    finish t;
    deal t;
    check "no re-entry between button and big blind" (t.game.players.(3).holeCards = [||]);
    amount "no premature post" 1000 t.game.players.(3).chips;
    let t = saved t in
    finish t;
    deal t;
    amount "posts both when eligible" 970 t.game.players.(3).chips;
    amount "live portion" 20 t.game.players.(3).streetCommitted;
    amount "dead portion" 10 t.game.deadPot;
    amount "no remaining debt" 0 (clock t 3).missed;
    let t = saved t in
    check "no second return" (Result.is_error (Room.handle (member t 3) (Return true)));
    finish t;
    deal t;
    amount "next hand no repeat post" 970 t.game.players.(3).chips;
    amount "dead money settled" 0 t.game.deadPot;
    amount "all stacks and pot conserved" 6000 (PokerEngine.chipTotal t.game))

let small_only () = with_room 6 (fun t _ ->
    while t.game.currentPlayer <> Some 2 do handle t (Option.get t.game.currentPlayer) (Act Call) done;
    timeout t 2;
    finish t;
    deal t;
    amount "only the small blind missed" 10 (clock t 2).missed;
    handle t 2 (Return true);
    finish t;
    deal t;
    finish t;
    deal t;
    amount "only small blind posted" 10 t.game.players.(2).streetCommitted;
    amount "no dead chips" 0 t.game.deadPot;
    amount "no extra BB charged" 970 t.game.players.(2).chips)

let capped () = with_room 3 (fun t _ ->
    timeout t 0;
    for _ = 1 to 9 do finish t; deal t done;
    amount "no repeated orbit debt" 30 (clock t 0).missed;
    amount "no forced posts" 1000 t.game.players.(0).chips;
    timeout t (Option.get t.game.currentPlayer);
    check "paused with one active player" (not (Room.can_deal t));
    handle t 0 (Return false);
    check "waiting player can restart heads up" (Room.can_deal t);
    deal t;
    amount "waiter takes BB" 0 t.game.bigBlind;
    amount "natural BB once" 980 t.game.players.(0).chips)

let cases = [
  Alcotest.test_case "resume before missing a blind" `Quick early_return;
  Alcotest.test_case "three to two, then wait for natural BB" `Quick wait;
  Alcotest.test_case "switch to post, respect position, restore once" `Quick post;
  Alcotest.test_case "miss only small blind" `Quick small_only;
  Alcotest.test_case "repeated orbits and paused table" `Quick capped;
]
