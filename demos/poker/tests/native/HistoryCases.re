open PokerTypes;
open PokerHistory;

let ok = result => switch (result) {
| Ok(value) => value
| Error(message) => Alcotest.fail(message)
};
let check = Alcotest.check(Alcotest.bool);
let int = Alcotest.check(Alcotest.int);
let actor = game => switch (game.currentPlayer) {
| Some(i) => i
| None => Alcotest.fail("expected an actor")
};
let headsUp = () => {
  let base = PokerEngine.createGame(~seed=99, ());
  let players = PokerEngine.mapPlayers(base, (i, p) => {...p, chips: i < 2 ? 1000 : 0});
  ok(PokerEngine.startHand(~paced=true, {...base, players}));
};
let play = (game, action) => ok(PokerEngine.applyAction(~paced=true, game, actor(game), action));

let paced = () => {
  let game = headsUp();
  let shoved = play(game, AllIn);
  let called = play(shoved, Call);
  let initial = record(empty, game, [|0|]);
  let history = record(initial, shoved, [|0|]);
  int("no unfinished replays", 0, Array.length(history.hands));
  check("no odds before call", true, liveEquity(shoved, [|0, 1|]) == None);
  check("no placeholder odds", true, liveEquity(called, [|0|]) == None);
  let liveStreets = Array.make(6, None);
  let rec collect = (history, current) => {
    if (!current.handOver) {
      liveStreets[Array.length(current.board)] = liveEquity(current, [|0, 1|]);
    };
    let next = record(history, current, [|0, 1|]);
    current.handOver ? next : collect(next, PokerEngine.advanceStreet(~paced=true, current));
  };
  let done_ = collect(history, called);
  let hand = done_.hands[0];
  int("pot preserved after payout", 2000, hand.summary.pot);
  int("deal, shove, call, three streets, settlement", 7, Array.length(hand.frames));
  check("retrospective showdown", true, hand.pockets[0] != None && hand.pockets[1] != None);
  Array.iteri((step, (frame: PokerArchive.frame)) => {
    int("street board only", [|0, 0, 0, 3, 4, 5, 5|][step], Array.length(frame.board));
    if (step >= 2 && step <= 5) {
      let live = liveStreets[Array.length(frame.board)];
      check("replay and live equity match", true, live == PokerArchive.equity(hand, step));
      switch (live) {
      | Some(value) => check("known heads-up streets are exact", false, value.estimated)
      | None => Alcotest.fail("missing all-in equity")
      };
    };
  }, hand.frames);
};

let muck = () => {
  let deal = headsUp();
  let other = play(deal, Call);
  let result = play(other, Fold);
  let jev: PokerArchive.jev = {seat: 1, number: 1, street: Preflop, model: "test", choice: "call", adjustment: Some("price")};
  let initial = record(empty, deal, [|0, 1|]);
  let beforeFold = record(~jev, initial, other, [|0, 1|]);
  let history = record(~jev, beforeFold, result, [|0|]);
  let hand = history.hands[0];
  check("stale decision has wrong acting seat", true, hand.frames[1].decision == None);
  check("policy decision attached to fold only", true, hand.frames[2].decision == Some(jev));
  check("no decision on payout", true, hand.frames[3].decision == None);
  int("fold payout", 40, hand.summary.pot);
  int("deal, call, fold, award", 4, Array.length(hand.frames));
  check("own cards visible", true, hand.pockets[0] != None);
  check("no folded debug faces", true, hand.pockets[1] == None);
  switch (PokerArchive.equity(hand, 0)) {
  | Some(odds) => check("hidden opponent never used", true, odds.unknown && odds.estimated)
  | None => Alcotest.fail("missing estimate against random hand")
  };
  let repeated = record(history, result, [|0|]);
  int("settlement is idempotent", 1, Array.length(repeated.hands));
  let second = ok(PokerEngine.startHand(~paced=true, result));
  let finished = play(second, Fold);
  let next = record(record(repeated, second, [|0|]), finished, [|0|]);
  int("second replay", 2, Array.length(next.hands));
  let archive = PokerArchive.memory(next.hands);
  int("newest first", 2, archive.summaries[0].number);
  let received = ref(None);
  let load = number => {
    let cancel = archive.read(number, response => received := Some(response));
    cancel();
    received^;
  };
  check("read by number, not array position", true, load(1) == Some(Ok(hand)));
  check("missing hand", true, load(99) == Some(Error()));
  check("original unchanged", true, next.hands[1] == hand);
  int("blinds only for this hand", 1, Array.length(second.history));
  check("lobby clears all history", true, record(next, PokerEngine.createGame(), [||]) == empty);
};

let streets = () => {
  let rec loop = (history, game) => {
    let next = record(history, game, game.handOver ? [|0, 1|] : [|0|]);
    if (game.handOver) {
      next.hands[0];
    } else {
      let options = PokerEngine.legalOptions(game, actor(game));
      let action = options.canCall ? Call : game.street == River && game.currentBet == 0 ? Bet(100) : Check;
      loop(record(next, game, [|0|]), play(game, action));
    };
  };
  let hand = loop(empty, headsUp());
  int("deal, eight actions, four changes", 13, Array.length(hand.frames));
  int("last call included", 240, hand.summary.pot);
  int("closing action on previous board", 0, Array.length(hand.frames[2].board));
  int("flop arrives after closing action", 3, Array.length(hand.frames[3].board));
  int("last call before payout", 240, hand.frames[11].pot);
  check("final result", true, hand.frames[12].label == hand.summary.result);
  int("trimmed live history", 2, added([|"c", "b", "a"|], [|"e", "d", "c"|]));
};
let cases = [
  Alcotest.test_case("locked streets and retrospective equity", `Quick, paced),
  Alcotest.test_case("mucked hands, duplicates and reset", `Quick, muck),
  Alcotest.test_case("actions close before streets and payout", `Quick, streets),
];
