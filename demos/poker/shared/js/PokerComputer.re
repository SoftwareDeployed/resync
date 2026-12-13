open PokerTypes;

let maxHoleRank = (player: player) =>
  player.holeCards->Js.Array.reduce(~f=(highest, card) => max(highest, card.rank), ~init=0);

let strength = (game: game, player: player) => {
  if (Array.length(player.holeCards) != 2) {
    0;
  } else {
    let first = player.holeCards[0];
    let second = player.holeCards[1];
    let paired = first.rank == second.rank;
    let suited = first.suit == second.suit;
    let gap = abs(first.rank - second.rank);
    let base =
      if (paired) {
        52 + first.rank * 2;
      } else {
        maxHoleRank(player) * 2 + min(first.rank, second.rank) + (suited ? 7 : 0) + (gap <= 2 ? 5 : 0);
      };
    let boardPairBonus =
      game.board->Js.Array.reduce(
        ~f=(bonus, card) => bonus + (card.rank == first.rank || card.rank == second.rank ? 18 : 0),
        ~init=0,
      );
    switch (PokerHand.bestFor(player, game.board)) {
    | Some(value) => max(base + boardPairBonus, 35 + value.category * 22)
    | None => base + boardPairBonus
    };
  };
};

/* Raise TO a street total, after matching the outstanding chips. Share this
   menu with Jev so a clamped fraction never masquerades as a distinct size.
   Leave at least a quarter of the last increment above the legal floor
   when stacks permit. Only the explicit all-in action can use the last chip. */
let wagerSizes = (~pot, ~currentBet, ~callAmount, ~minimum, ~maximum) => {
  let fraction = PokerEngine.potFractionTarget(~pot, ~currentBet, ~callAmount, ~minimum, ~maximum);
  let floor = minimum + (currentBet == 0 ? 1 : max(1, (minimum - currentBet) / 4));
  let targets = currentBet == 0
    ? [|("half_pot", fraction(1, 2)), ("third_pot", fraction(1, 3)),
        ("three_quarters", fraction(3, 4)), ("pot", fraction(1, 1))|]
    : [|("three_quarters", fraction(3, 4)), ("half_pot", fraction(1, 2)),
        ("pot", fraction(1, 1))|];
  let offered = targets->Js.Array.filter(~f=((_, n)) => n >= floor && n < maximum);
  if (Array.length(offered) > 0 || minimum >= maximum) {
    offered;
  } else {
    /* The pot is too large for a normal raise. Split the remaining room
       between the legal minimum and a shove, not between calling and a shove. */
    let target = minimum + (maximum - minimum) / 2;
    [|("short_stack", min(target, max(floor, currentBet + pot + callAmount)))|];
  };
};

/* Local decisions remain reproducible; vary sizing using the public deal,
   seat and street, never the deck or another player's cards. */
let chooseAction = (game: game, index: int): action => {
  let player = game.players[index];
  let options = PokerEngine.legalOptions(game, index);
  let score = strength(game, player);
  let toCall = max(0, game.currentBet - player.streetCommitted);
  let pot = PokerEngine.potTotal(game);
  let pressure = toCall * 100 / max(1, pot + toCall);
  let wager = () => {
    let sizes = wagerSizes(
      ~pot, ~currentBet=game.currentBet, ~callAmount=options.callAmount,
      ~minimum=options.canBet ? options.minBet : options.minRaiseTo,
      ~maximum=options.canBet ? options.maxBet : options.maxRaiseTo,
    );
    let count = Array.length(sizes);
    if (count == 0) {
      AllIn;
    } else {
      let slot = (game.handNumber + index + PokerEngine.streetNumber(game.street)) mod count;
      let target = snd(sizes[slot]);
      options.canBet ? Bet(target) : RaiseTo(target);
    };
  };
  let personality = index mod 3;
  let threshold = 40 + personality * 5;
  let bluff = (game.handNumber + index + PokerEngine.streetNumber(game.street)) mod 7 == 0;

  if (options.canAllIn && score >= 88 && player.chips <= PokerEngine.bigBlindAmount * 4) {
    AllIn;
  } else if (toCall > 0) {
    if (options.canFold && score < threshold && (pressure > 24 || toCall > PokerEngine.bigBlindAmount * 2)) {
      Fold;
    } else if (options.canRaise && score >= 74 + personality * 2) {
      wager();
    } else if (options.canCall) {
      Call;
    } else if (options.canAllIn && player.chips <= toCall) {
      AllIn;
    } else if (options.canFold) {
      Fold;
    } else {
      Check;
    };
  } else if (options.canBet && (score >= 60 + personality * 4 || bluff)) {
    wager();
  } else if (options.canCheck) {
    Check;
  } else if (options.canCall) {
    Call;
  } else if (options.canFold) {
    Fold;
  } else {
    AllIn;
  };
};
