open PokerTypes;

type t = {
  percent: array(float),
  labels: array(string),
  estimated: bool,
  unknown: bool,
};

/* Allocate whole tenths together so even three-way chops display 100.0%.
   Keep the unrounded shares for calculations. Break equal remainders by seat. */
let displayTenths = percent => {
  let scaled = percent->Js.Array.map(~f=p => p *. 10.);
  let tenths = scaled->Js.Array.map(~f=int_of_float);
  let remaining = 1000 - Array.fold_left((+), 0, tenths);
  for (_unit in 1 to remaining) {
    let best = ref(0);
    let remainder = i => scaled[i] -. float_of_int(tenths[i]);
    for (i in 1 to Array.length(tenths) - 1) {
      if (remainder(i) > remainder(best^)) {best := i;};
    };
    tenths[best^] = tenths[best^] + 1;
  };
  tenths;
};

let labels = percent =>
  displayTenths(percent)->Js.Array.map(~f=n =>
    string_of_int(n / 10) ++ "." ++ string_of_int(n mod 10) ++ "%"
  );

let suitIndex = suit =>
  switch (suit) {
  | Clubs => 0
  | Diamonds => 1
  | Hearts => 2
  | Spades => 3
  };

/* PokerHand's category followed by up to five base-16 tiebreak digits.
   Within each category the number of digits is fixed. */
let categoryUnit = 16 * 16 * 16 * 16 * 16;

let kickers = (counts, prefix, wanted) => {
  let result = ref(prefix);
  let left = ref(wanted);
  for (rank in 14 downto 2) {
    if (left^ > 0 && counts[rank] > 0) {
      result := result^ * 16 + rank;
      left := left^ - 1;
    };
  };
  result^;
};

/* Reuse scratch space for the entire calculation. Count seven cards once
   rather than allocating and sorting all 21 five-card combinations. */
let makeScorer = () => {
  let counts = Array.make(15, 0);
  let suits = Array.make(4, 0);
  (cards: array(card)) => {
    for (rank in 2 to 14) {counts[rank] = 0;};
    for (suit in 0 to 3) {suits[suit] = 0;};
    let flush = ref(-1);
    for (i in 0 to 6) {
      let {rank, suit} = cards[i];
      let index = suitIndex(suit);
      counts[rank] = counts[rank] + 1;
      suits[index] = suits[index] + 1;
      if (suits[index] == 5) {flush := index;};
    };
    if (flush^ >= 0) {
      /* At most two off-suit cards: no quads or full house possible. */
      for (rank in 2 to 14) {counts[rank] = 0;};
      for (i in 0 to 6) {
        if (suitIndex(cards[i].suit) == flush^) {counts[cards[i].rank] = 1;};
      };
      let high = PokerHand.straightHigh(counts);
      high > 0 ? 8 * categoryUnit + high : 5 * categoryUnit + kickers(counts, 0, 5);
    } else {
      let four = ref(0);
      let trips = ref(0);
      let pair = ref(0);
      let second = ref(0);
      for (rank in 14 downto 2) {
        switch (counts[rank]) {
        | 4 => four := rank
        | 3 when trips^ == 0 => trips := rank
        | 3 | 2 =>
          /* A second set of trips can supply the pair in a full house. */
          if (pair^ == 0) {pair := rank;} else if (second^ == 0) {second := rank;}
        | _ => ()
        };
      };
      if (four^ > 0) {
        counts[four^] = 0;
        7 * categoryUnit + kickers(counts, four^, 1);
      } else if (trips^ > 0 && pair^ > 0) {
        6 * categoryUnit + trips^ * 16 + pair^;
      } else {
        let high = PokerHand.straightHigh(counts);
        if (high > 0) {
          4 * categoryUnit + high;
        } else if (trips^ > 0) {
          counts[trips^] = 0;
          3 * categoryUnit + kickers(counts, trips^, 2);
        } else if (second^ > 0) {
          counts[pair^] = 0;
          counts[second^] = 0;
          2 * categoryUnit + kickers(counts, pair^ * 16 + second^, 1);
        } else if (pair^ > 0) {
          counts[pair^] = 0;
          categoryUnit + kickers(counts, pair^, 3);
        } else {
          kickers(counts, 0, 5);
        };
      };
    };
  };
};

let compute = (~board: array(card), ~hands: array(array(card)), ~active: array(bool), ()): option(t) => {
  let seats = Array.length(hands);
  let street = Array.length(board);
  if (Array.length(active) != seats || (street != 0 && street != 3 && street != 4 && street != 5)) {
    None;
  } else {
    let valid = ref(true);
    let seen = Array.make(52, false);
    let id = card => (card.rank - 2) * 4 + suitIndex(card.suit);
    let mark = card => {
      if (card.rank < 2 || card.rank > 14 || seen[id(card)]) {
        valid := false;
      } else {
        seen[id(card)] = true;
      };
    };
    board->Js.Array.forEach(~f=mark);
    let players = ref(0);
    let missing = ref(0);
    let offsets = Array.make(seats, 0);
    for (seat in 0 to seats - 1) {
      let count = Array.length(hands[seat]);
      if (count != 0 && count != 2) {valid := false;};
      hands[seat]->Js.Array.forEach(~f=mark);
      if (active[seat]) {
        players := players^ + 1;
        if (count == 0) {
          offsets[seat] = 5 - street + missing^;
          missing := missing^ + 2;
        };
      };
    };
    /* Construct the unseen pool solely from supplied cards, including any
       known dead cards. Never inspect a game's stock, cursor or RNG. */
    let pool = PokerEngine.freshDeck()->Js.Array.filter(~f=card => !seen[id(card)]);
    let size = Array.length(pool);
    let draws = 5 - street + missing^;
    if (!valid^ || players^ < 2 || draws > size) {
      None;
    } else {
      let unknown = missing^ > 0;
      let estimated = unknown || (street == 0 && players^ > 2);
      let score = makeScorer();
      let cards = Array.make(7, {rank: 2, suit: Clubs});
      for (i in 0 to street - 1) {cards[i] = board[i];};
      let winners = Array.make(seats, 0);
      let shares = Array.make(seats, 0.);
      let trials = ref(0);
      let showdown = () => {
        let best = ref(-1);
        let ties = ref(0);
        for (seat in 0 to seats - 1) {
          if (active[seat]) {
            let hand = hands[seat];
            if (Array.length(hand) == 0) {
              cards[5] = pool[offsets[seat]];
              cards[6] = pool[offsets[seat] + 1];
            } else {
              cards[5] = hand[0];
              cards[6] = hand[1];
            };
            let value = score(cards);
            if (value > best^) {
              best := value;
              ties := 0;
            };
            if (value == best^) {
              winners[ties^] = seat;
              ties := ties^ + 1;
            };
          };
        };
        let share = 1. /. float_of_int(ties^);
        for (i in 0 to ties^ - 1) {
          let seat = winners[i];
          shares[seat] = shares[seat] +. share;
        };
        trials := trials^ + 1;
      };
      if (estimated) {
        /* Partial Fisher-Yates; each trial starts from a permutation, so
           no reset is needed. Fixed local seed keeps SSR and JS repeatable. */
        let seed = ref(739391);
        for (_trial in 1 to 4096) {
          for (i in 0 to draws - 1) {
            let (next, random) = PokerEngine.nextRandom(seed^);
            seed := next;
            let j = i + random mod (size - i);
            let held = pool[i];
            pool[i] = pool[j];
            pool[j] = held;
          };
          for (i in street to 4) {cards[i] = pool[i - street];};
          showdown();
        };
      } else {
        /* Unordered runouts: C(48,5) heads-up, C(45,2) on the flop. */
        let rec enumerate = (slot, start) =>
          if (slot == 5) {
            showdown();
          } else {
            for (i in start to size - (5 - slot)) {
              cards[slot] = pool[i];
              enumerate(slot + 1, i + 1);
            };
          };
        enumerate(street, 0);
      };
      let percent = shares->Js.Array.map(~f=share => 100. *. share /. float_of_int(trials^));
      Some({percent, labels: labels(percent), unknown, estimated});
    };
  };
};

/* Replays traverse several preflop actions with identical cards. Only
   cache the most recent exact heads-up result, never a game's deck. */
let calculate = {
  let last = ref(None);
  (~board, ~hands, ~active, ()) =>
    if (Array.length(board) != 0) {
      compute(~board, ~hands, ~active, ());
    } else {
      switch (last^) {
      | Some((known, seats, odds)) when hands == known && active == seats => Some(odds)
      | _ =>
        let result = compute(~board, ~hands, ~active, ());
        switch (result) {
        | Some(odds) when !odds.estimated =>
          last := Some((Array.map(Array.copy, hands), Array.copy(active), odds))
        | _ => ()
        };
        result;
      };
    };
};
