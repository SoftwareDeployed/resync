open PokerTypes;

/* WebSocket recorder for the in-memory source. The pending action timeline
   has no private data, even if solo face-up debugging was switched on. */
type t = {
  number: int,
  log: array(string),
  pending: list(PokerArchive.frame),
  hands: array(PokerArchive.hand),
};
let empty = {number: 0, log: [||], pending: [], hands: [||]};

let liveEquity = (game: game, faces) =>
  if (PokerEngine.isRunout(game)) {
    let active = game.players->Js.Array.map(~f=PokerEngine.isContender);
    let hands = Array.init(Array.length(active), i =>
      active[i] && Array.mem(i, faces) ? game.players[i].holeCards : [||]
    );
    switch (PokerEquity.calculate(~board=game.board, ~hands, ~active, ())) {
    | Some(value) when !value.unknown => Some(value)
    | _ => None
    };
  } else {
    None;
  };

/* Review shown hands retrospectively, but apply FINAL permissions: nobody
   else's mucked cards can appear anywhere, including earlier streets. */
let complete = (game: game, faces, pending): PokerArchive.hand => {
  let pockets = Array.init(Array.length(game.players), i => {
    let p = game.players[i];
    switch (p.holeCards) {
    | [|a, b|] when Array.mem(i, faces) && (i == PokerEngine.humanIndex || PokerEngine.isContender(p)) =>
      Some((a, b))
    | _ => None
    };
  });
  let summary: PokerArchive.summary = {
    number: game.handNumber, result: game.result, pot: game.awardedPot, uuid: None,
  };
  {summary, pockets, frames: List.rev(pending)->Array.of_list};
};

/* The engine prepends entries and trims the live log. One state can include
   an action, a street change and forced folds for players sitting out. */
let added = (previous, current) => {
  let length = Array.length(current);
  let rec matches = (start, i) =>
    start + i == length || (i < Array.length(previous) && previous[i] == current[start + i]
      && matches(start, i + 1));
  let rec find = start => matches(start, 0) ? start : find(start + 1);
  find(max(0, length - Array.length(previous)));
};

/* The final check/call/fold and the new board or payout arrive together.
   Show that last action on the old board, before distributing winnings. */
let closingAction = (old: PokerArchive.frame, game: game, pot): PokerArchive.frame => {
  let players = Array.init(Array.length(old.players), i => {
    let p = old.players[i];
    let paid = old.currentPlayer == Some(i) ? pot - old.pot : 0;
    let folded = game.players[i].folded;
    {...p, folded, chips: p.chips - paid,
     lastAction: folded ? "Fold" : old.currentPlayer != Some(i) ? p.lastAction
       : paid > 0 ? "Call " ++ string_of_int(paid) : "Check"};
  });
  {...old, players, pot, currentPlayer: None};
};

let record = (~jev: option(PokerArchive.jev)=?, history: t, game: game, faces) => {
  if (game.handNumber == 0) {
    empty;
  } else if (Array.length(history.hands) > 0 && history.hands[0].summary.number == game.handNumber) {
    /* A return from sitting out or a departure can rebroadcast settlement. */
    history;
  } else {
    let pending = history.number == game.handNumber ? history.pending : [];
    let previous = switch (pending) {
    | [head, ..._] => Some(head)
    | [] => None
    };
    let count = pending == [] ? Array.length(game.history) : added(history.log, game.history);
    let pot = game.handOver ? game.awardedPot : PokerEngine.potTotal(game);
    let players = game.players->Js.Array.map(~f=(p: player): PokerArchive.seat =>
      {name: p.name, chips: p.chips, folded: p.folded, busted: p.busted, lastAction: p.lastAction}
    );
    let snapshot: PokerArchive.frame = {
      street: game.street, board: game.board, players, currentPlayer: game.currentPlayer,
      pot, label: "", decision: None,
    };
    let frames = ref(pending);
    for (i in count - 1 downto 0) {
      let view = switch (previous) {
      | Some(old) when i > 0 && (game.handOver || old.street != game.street) =>
        closingAction(old, game, pot)
      | _ => snapshot
      };
      /* The server sends a decision only for the immediately following
         action. Never attribute a street, a local fallback or a new hand. */
      let decision = switch (jev, previous) {
      | (Some(event), Some(old)) when i == count - 1
          && event.number == game.handNumber && event.street == old.street
          && old.currentPlayer == Some(event.seat) => Some(event)
      | _ => None
      };
      frames := [{...view, label: game.history[i], decision}, ...frames^];
    };
    if (game.handOver && frames^ != []) {
      let hand = complete(game, faces, frames^);
      {...empty, hands: Js.Array.concat(~other=history.hands, [|hand|])};
    } else {
      {number: game.handNumber, log: game.history, pending: frames^, hands: history.hands};
    };
  };
};
