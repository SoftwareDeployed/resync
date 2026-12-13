open PokerTypes;

/* Never take a game or its shuffled deck here. All derived information must
   be available to the acting player. */
type holding = {
  startingHand: string,
  weakOffsuitStart: bool,
  madeHand: string,
  drawCards: int,
  highCard: bool,
};

let playsBoard = (hand, board) =>
  switch (PokerHand.evaluate(board)) {
  | Some(shared) => PokerHand.compareValue(hand, shared) == 0
  | None => false
  };

/* Count distinct unseen cards completing a straight or flush next street,
   excluding those that merely put it on the board. Not a win probability. */
let drawCards = (known, board) =>
  Array.fold_left(
    (total, card) =>
      if (Array.mem(card, known)) {
        total;
      } else {
        switch (PokerHand.evaluate(Array.append(known, [|card|]))) {
        | Some(hand) when
            (hand.category == 4 || hand.category == 5 || hand.category == 8)
            && !playsBoard(hand, Array.append(board, [|card|])) => total + 1
        | _ => total
        };
      },
    0,
    PokerEngine.freshDeck(),
  );

let describe = (hand: PokerHand.value, hole, board) => {
  if (playsBoard(hand, board)) {
    PokerHand.categoryName(hand.category) ++ " on the board";
  } else if (hand.category == 1) {
    let pair = hand.ranks[0];
    let top = Array.fold_left((n, c) => max(n, c.rank), 0, board);
    if (!Array.exists(c => c.rank == pair, hole)) {
      "Pair on board; kicker plays";
    } else if (pair > top) {
      "Overpair";
    } else if (pair == top) {
      "Top pair";
    } else {
      "Pair below top board card";
    };
  } else {
    PokerHand.categoryName(hand.category);
  };
};

let analyze = (a: card, b: card, board) => {
  let high = max(a.rank, b.rank);
  let low = min(a.rank, b.rank);
  let offsuit = a.suit != b.suit && high != low;
  let label = r => r == 10 ? "T" : PokerHand.rankLabel(r);
  let startingHand = label(high) ++ label(low) ++ (high == low ? "" : offsuit ? "o" : "s");
  let hole = [|a, b|];
  let known = Array.append(hole, board);
  let (madeHand, drawCards, highCard) =
    switch (PokerHand.evaluate(known)) {
    | None => ("Preflop", 0, false)
    | Some(hand) =>
      let draws = Array.length(board) < 5 && hand.category < 4 ? drawCards(known, board) : 0;
      (describe(hand, hole, board), draws, hand.category == 0)
    };
  let weakOffsuitStart = Array.length(board) == 0 && offsuit && high <= 9;
  {startingHand, weakOffsuitStart, madeHand, drawCards, highCard};
};

type signals = {
  foldToPrice: option(float),
  aggression: option((float, float)), /* for value, as a bluff */
};

/* Strong evidence can veto a line, not manufacture a bet. Borderline reads
   leave the Choice alone. These are policy cutoffs, not showdown equities. */
let resolve = (~holding, ~call, ~stack, ~potAfterCall, ~canCheck, ~signals, choice) => {
  let aggressive = choice == "raise" || choice == "bet" || choice == "all_in";
  let costly =
    holding.weakOffsuitStart
    && call > PokerEngine.bigBlindAmount
    && (call >= 5 * PokerEngine.bigBlindAmount || 3 * call >= stack)
    && 4 * call >= potAfterCall;
  let missed = holding.highCard && holding.drawCards == 0 && 3 * call >= potAfterCall;
  switch (signals.foldToPrice, signals.aggression) {
  | _ when choice == "fold" || choice == "check" => (choice, None)
  | (Some(_), _) when costly || (missed && choice == "call") =>
    ("fold", Some("Local price limit"))
  | (_, Some((value, bluff))) when aggressive && (value >= 0.65 || bluff >= 0.75) =>
    (choice, None)
  | (Some(fold), _) when fold >= 0.70 => ("fold", Some("Jev price check"))
  | (_, Some((value, bluff))) when aggressive && value <= 0.30 && bluff <= 0.30 =>
    switch (signals.foldToPrice) {
    | _ when canCheck => ("check", Some("Jev value and bluff checks"))
    | Some(fold) =>
      (fold >= 0.5 || missed ? "fold" : "call", Some("Jev price, value and bluff checks"))
    | None => (choice, None)
    }
  | _ => (choice, None)
  };
};
