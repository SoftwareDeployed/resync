open PokerTypes;

let c = rank => {rank, suit: Clubs};
let d = rank => {rank, suit: Diamonds};
let h = rank => {rank, suit: Hearts};
let s = rank => {rank, suit: Spades};
let aces = [|s(14), h(14)|];
let kings = [|s(13), h(13)|];
let flop = [|c(14), d(7), h(2)|];
let turn = [|c(14), d(7), h(2), c(13)|];
let both = [|true, true|];
let check = Alcotest.check(Alcotest.bool);
let near = Alcotest.check(Alcotest.float(0.000001));

let equity = (~estimated=false, ~unknown=false, board, hands, active) =>
  switch (PokerEquity.calculate(~board, ~hands, ~active, ())) {
  | None => Alcotest.fail("expected a valid deal")
  | Some(result) =>
    check("estimated", estimated, result.estimated);
    check("unknown", unknown, result.unknown);
    let total = ref(0.);
    Alcotest.check(Alcotest.int, "seat count", Array.length(hands), Array.length(result.percent));
    result.percent->Js.Array.forEach(~f=p => {
      check("in range", true, p >= 0. && p <= 100.);
      total := total^ +. p;
    });
    near("normalized", 100., total^);
    result.percent;
  };

let exact = () => {
  let hands = [|aces, kings|];
  near("only running kings", 100. /. 990., equity(flop, hands, both)[1]);
  near("one out", 100. /. 44., equity(turn, hands, both)[1]);
  let dead = equity(turn, [|aces, kings, [|d(13), d(14)|], [||]|], [|true, true, false, false|]);
  near("known dead king", 100., dead[0]);
  near("no outs", 0., dead[1]);
  let river = [|c(2), d(3), s(4), h(5), d(9)|];
  let split = equity(river, [|aces, [|d(14), c(10)|], kings, [|c(6), c(7)|]|], [|true, true, true, false|]);
  near("wheel splits", 50., split[0]);
  near("wheel beats pair", 0., split[2]);
  near("folded straight excluded", 0., split[3]);
};

let estimates = () => {
  let known = () => equity([||], [|aces, kings|], both);
  let first = known();
  check("preflop repeatable", true, first == known());
  check("aces favored", true, first[0] > 77. && first[0] < 87.);
  let hidden = () => equity(~estimated=true, ~unknown=true, [||], [|aces, [||]|], both);
  let random = hidden();
  check("hidden repeatable", true, random == hidden());
  check("aces vs random", true, random[0] > 81. && random[0] < 89.);
  let royal = [|d(10), d(11), d(12), d(13), d(14)|];
  let split = equity(~estimated=true, ~unknown=true, royal, [|aces, [||], [||]|], [|true, true, true|]);
  split->Js.Array.forEach(~f=p => near("board plays", 100. /. 3., p));
  let nuts = equity(~estimated=true, ~unknown=true, [|s(10), s(11), s(12), s(13), d(6)|], [|aces, [||]|], both);
  near("unseen hands cannot reuse spade ace", 100., nuts[0]);
};

/* Independent full enumeration: wins plus half the tied boards. */
let reportedHands = () => {
  let verify = (pair, overcards, board, wins, ties, expected) => {
    let hands = [|pair, [||], overcards, [||]|];
    let active = [|true, false, true, false|];
    Array.iteri((i, street) => {
      let cards = Array.sub(board, 0, street);
      let result = equity(cards, hands, active);
      let total = [|1712304., 990., 44., 1.|][i];
      near("split pot share", 100. *. (wins[i] +. ties[i] /. 2.) /. total, result[0]);
      let labels = PokerEquity.labels(result);
      check("displayed pair and overcards", true, (labels[0], labels[2]) == expected[i]);
      check("folded seat", true, labels[1] == "0.0%");
    }, [|0, 3, 4, 5|]);
  };
  verify([|c(11), d(11)|], [|d(13), d(14)|], [|c(6), h(8), d(7), s(13), h(2)|],
    [|924221., 687., 2., 0.|], [|7907., 30., 0., 0.|],
    [|("54.2%", "45.8%"), ("70.9%", "29.1%"), ("4.5%", "95.5%"), ("0.0%", "100.0%")|]);
  verify([|h(7), d(7)|], [|d(11), d(14)|], [|d(9), s(9), s(2), s(11), s(3)|],
    [|889876., 689., 2., 0.|], [|7523., 3., 0., 0.|],
    [|("52.2%", "47.8%"), ("69.7%", "30.3%"), ("4.5%", "95.5%"), ("0.0%", "100.0%")|]);
  check("three-way tie totals 100%", true,
    PokerEquity.labels(Array.make(3, 100. /. 3.)) == [|"33.4%", "33.3%", "33.3%"|]);
};

let invalid = () => {
  let reject = (board, hands, active) =>
    check("invalid input", true, PokerEquity.calculate(~board, ~hands, ~active, ()) == None);
  reject(flop, [|aces, kings|], [|true|]);
  reject(flop, [|aces, kings|], [|true, false|]);
  reject([|c(4)|], [|aces, kings|], both);
  reject(flop, [|aces, [|h(6)|]|], both);
  reject(flop, [|aces, [|h(15), c(3)|]|], both);
  reject(flop, [|aces, [|c(14), h(7)|]|], both);
  reject(flop, [|aces, kings, aces|], [|true, true, false|]);
  reject([||], Array.make(24, [||]), Array.make(24, true));
};

let differential = () => {
  let score = PokerEquity.makeScorer();
  let verify = cards =>
    switch (PokerHand.evaluate(cards)) {
    | None => Alcotest.fail("expected seven cards")
    | Some(value) =>
      let digits = ref(0);
      value.ranks->Js.Array.forEach(~f=rank => digits := digits^ * 16 + rank);
      Alcotest.check(Alcotest.int, "category and all kickers", value.category * PokerEquity.categoryUnit + digits^, score(cards));
    };
  verify([|s(14), s(2), s(3), s(4), s(5), h(6), h(7)|]);
  verify([|c(14), c(12), c(10), c(8), c(7), c(5), c(2)|]);
  verify([|s(9), c(9), h(9), s(5), c(5), h(5), d(14)|]);
  verify([|s(9), c(9), d(9), h(9), s(5), c(5), h(5)|]);
  verify([|s(9), c(9), s(5), c(5), d(4), h(4), h(2)|]);
  for (seed in 1 to 2000) {
    let (deck, _) = PokerEngine.shuffledDeck(seed);
    verify(Js.Array.slice(~start=0, ~end_=7, deck));
  };
};

let cases = [
  Alcotest.test_case("exact streets, splits and dead cards", `Quick, exact),
  Alcotest.test_case("deterministic preflop and hidden seats", `Quick, estimates),
  Alcotest.test_case("JJ vs AKs and 77 vs AJs on every street", `Quick, reportedHands),
  Alcotest.test_case("impossible deals", `Quick, invalid),
  Alcotest.test_case("seven-card scorer agrees with PokerHand", `Quick, differential),
];
