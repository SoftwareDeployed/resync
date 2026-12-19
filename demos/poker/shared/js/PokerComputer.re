open PokerTypes;

/* Only the actor's cards enter the estimator. Canonical suits give the same
   estimate for equivalent holdings and bound the cache to 169 * 5 entries. */
let randomEquity = {
  let cache = Array.make(169 * 5, -1.);
  (a: card, b: card, opponents) => {
    let high = max(a.rank, b.rank);
    let low = min(a.rank, b.rank);
    let suited = a.suit == b.suit;
    let key = suited ? (low - 2) * 13 + high - 2 : (high - 2) * 13 + low - 2;
    let count = max(1, min(5, opponents));
    let index = (count - 1) * 169 + key;
    if (cache[index] < 0.) {
      let hands = Array.make(count + 1, [||]);
      hands[0] = [|{rank: high, suit: Clubs}, {rank: low, suit: suited ? Clubs : Diamonds}|];
      let result = PokerEquity.compute(~board=[||], ~hands, ~active=Array.make(count + 1, true), ());
      cache[index] = Option.get(result).percent[0];
    };
    cache[index];
  };
};

type advice = {headsUp: float, field: float, line: string};

/* Showdown share against random cards isn't a calling threshold against
   a raiser. Use it to rank opens, then tighten for price and prior raises.
   Position and playability adjustments are points, never reported as equity. */
let preflop = (~a: card, ~b: card, ~opponents, ~position, ~bet, ~call, ~potAfterCall) => {
  let headsUp = randomEquity(a, b, 1);
  let field = randomEquity(a, b, opponents);
  let high = max(a.rank, b.rank);
  let gap = abs(a.rank - b.rank);
  let playable = a.suit == b.suit && gap <= 2 && high >= 6;
  let rank = int_of_float(headsUp +. 0.5) + (playable ? 4 : 0);
  let button = position == "button" || position == "heads-up button / small blind";
  let blind = position == "big blind";
  let openAt = switch (position) {
  | "heads-up button / small blind" => 45
  | "button" | "small blind" => 52
  | "cutoff" => 55
  | "hijack" => 57
  | _ => 59
  };
  let price = 100 * call / max(1, potAfterCall);
  let bb = PokerEngine.bigBlindAmount;
  let premium = gap == 0 && high >= 12 || high == 14 && gap == 1;
  let line =
    if (bet <= bb) {
      if (rank >= openAt || premium) {"raise"}
      else if (call == 0) {"check"}
      else if (price <= 25 && (rank >= 48 || playable || gap == 0)) {"call"}
      else {"fold"};
    } else {
      let large = bet > 5 * bb;
      let reraiseAt = large ? 72 : button || blind || position == "small blind" ? 62 : 64;
      let defendAt = large ? 63 : blind ? 50 : button ? 54 : 57;
      let margin = large ? 16 : 9;
      if (premium || rank >= reraiseAt) {"raise"}
      else if (call == 0) {"check"}
      else if (rank >= defendAt && rank >= price + margin &&
               (opponents <= 1 || field >= 100. /. float_of_int(opponents + 1))) {"call"}
      else {"fold"};
    };
  {headsUp, field, line};
};

let position = (game: game, index) => {
  if (index == game.dealer) {
    index == game.smallBlind ? "heads-up button / small blind" : "button";
  } else if (index == game.smallBlind) {"small blind"}
  else if (index == game.bigBlind) {"big blind"}
  else {
    let between = ref(0);
    let distance = seat => (game.dealer - seat + 6) mod 6;
    Array.iteri((seat, p) => {
      if (!p.busted && seat != game.dealer && distance(seat) < distance(index)) {incr(between);};
    }, game.players);
    switch (between^) { | 0 => "cutoff" | 1 => "hijack" | _ => "under the gun" };
  };
};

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

  if (game.street == Preflop && Array.length(player.holeCards) == 2) {
    let cap = player.committed + options.callAmount;
    let opponents = game.players->Js.Array.filter(~f=p =>
      p.id != player.id && !p.folded && !p.busted)->Array.length;
    let potAfterCall = game.players->Js.Array.reduce(
      ~init=game.deadPot + options.callAmount,
      ~f=(total, p) => total + min(cap, p.committed),
    );
    let advice = preflop(~a=player.holeCards[0], ~b=player.holeCards[1],
      ~opponents, ~position=position(game, index), ~bet=game.currentBet,
      ~call=options.callAmount, ~potAfterCall);
    switch (advice.line) {
    | "raise" when options.canRaise => wager()
    | "raise" when options.canAllIn && player.chips <= 4 * PokerEngine.bigBlindAmount => AllIn
    | _ when options.canCheck => Check
    | "raise" | "call" when options.canCall => Call
    | _ => Fold
    };
  } else if (options.canAllIn && score >= 88 && player.chips <= PokerEngine.bigBlindAmount * 4) {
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
