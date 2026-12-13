/* One reader is scoped to one game and one authorized viewer. Hand numbers
   are selectors inside that scope, never credentials or global database IDs.
   A frame deliberately cannot hold an engine snapshot or any hole cards. */
type jev = {
  seat: int, number: int, street: PokerTypes.street,
  model: string, choice: string, adjustment: option(string),
};
type seat = {name: string, chips: int, folded: bool, busted: bool, lastAction: string};
type frame = {
  street: PokerTypes.street,
  board: array(PokerTypes.card),
  players: array(seat),
  currentPlayer: option(int),
  label: string,
  pot: int,
  decision: option(jev),
};
type summary = {number: int, result: string, pot: int, uuid: option(string)};
type hand = {
  summary,
  frames: array(frame),
  /* Only a viewer's own cards and cards that were actually shown. */
  pockets: array(option((PokerTypes.card, PokerTypes.card))),
};

/* Do not require every detail to be loaded just to draw the list. A read
   can complete asynchronously and returns a cancellation function. */
type read = (int, result(hand, unit) => unit) => (unit => unit);
type source = {summaries: array(summary), read};

let memory = (hands: array(hand)): source => {
  summaries: hands->Js.Array.map(~f=h => h.summary),
  read: (number, reply) => {
    let hand = Array.find_opt(h => h.summary.number == number, hands);
    reply(switch (hand) {
      | Some(h) => Ok(h)
      | None => Error()
    });
    () => ();
  },
};

let equity = (hand, step) => {
  let frame = hand.frames[step];
  let active = frame.players->Js.Array.map(~f=p => !p.folded && !p.busted);
  let hands = Array.init(Array.length(active), i =>
    switch (hand.pockets[i]) {
    | Some((first, second)) when active[i] => [|first, second|]
    | _ => [||]
    }
  );
  PokerEquity.calculate(~board=frame.board, ~hands, ~active, ());
};
