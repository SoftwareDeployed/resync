open PokerTypes;

type status = {
  available: bool,
  model: string,
  opponentMode: string,
  showJevDecisions: bool,
  persistent: bool,
};

type room = {
  invite: string,
  host: bool,
  players: int,
  canDeal: bool,
  sittingOut: array(int),
  missedBlinds: int,
  blindChoice: string,
  faceUpSeats: array(int),
};
let solo: room = {
  invite: "", host: false, players: 0, canDeal: false, sittingOut: [||], faceUpSeats: [||],
  missedBlinds: 0, blindChoice: "active",
};

/* Observers receive only the turn duration. A private turn identifier is
   required for both the alert tone and a request to extend the clock. */
type clock = {
  turn: int,
  receivedAt: float,
  remainingMs: int,
  regularMs: int,
  bankMs: int,
  reservedMs: int,
  refillMs: int,
};

[@melange_only]
[@mel.scope "performance"] external now: unit => float = "now";
[@native_only]
let now = () => 0.0;

type probability = {
  action: string,
  value: float,
};

type decision = {
  model: string,
  modelChoice: string,
  timing: option((int, int)),
  adjustment: option(string),
  confidence: float,
  probabilities: array(probability),
};

type decisionEvent = {
  seat: int,
  handNumber: int,
  street: string,
  actionLabel: string,
  decision,
};

type jevDecision = {
  seat: int,
  handNumber: int,
  street,
  actionLabel: string,
  decision,
};

type rawCard = {
  rank: int,
  suit: string,
};

type rawPlayer = {
  id: int,
  name: string,
  chips: int,
  holeCards: array(rawCard),
  holeCardCount: int,
  folded: bool,
  allIn: bool,
  busted: bool,
  committed: int,
  streetCommitted: int,
  hasActed: bool,
  canRaise: bool,
  lastAction: string,
};

type rawGame = {
  players: array(rawPlayer),
  dealer: int,
  smallBlind: int,
  bigBlind: int,
  currentPlayer: int,
  currentBet: int,
  minRaise: int,
  street: string,
  board: array(rawCard),
  deck: array(rawCard),
  nextCard: int,
  handNumber: int,
  handOver: bool,
  awardedPot: int,
  deadPot: int,
  history: array(string),
  result: string,
  rngSeed: int,
};

type snapshot = {table: rawGame, room: room};

[@melange_only]
module Decode = {
  [@mel.scope ("Object", "prototype", "hasOwnProperty")]
  external hasOwn: (Js.Dict.t(Js.Json.t), string) => bool = "call";
  [@mel.scope "Number"] external safeInteger: float => bool = "isSafeInteger";
  /* int_of_float truncates to 32 bits, which could turn a bad seat or seed into zero. */
  external checkedInt: float => int = "%identity";
  let fail = Js.Exn.raiseError;

  let object_ = (label, value) =>
    switch (Js.Json.decodeObject(value)) {
    | Some(dict) => (label, dict)
    | None => fail(label ++ " must be an object")
    };
  let required = ((label, dict), name) => {
    if (!hasOwn(dict, name)) {
      fail(label ++ " is missing " ++ name);
    };
    Js.Dict.unsafeGet(dict, name);
  };
  let field = ((label, _) as data, name, decode) =>
    decode(label ++ "." ++ name, required(data, name));
  let integer = (minimum, label, value) =>
    switch (Js.Json.decodeNumber(value)) {
    | Some(n) when safeInteger(n) && n >= float_of_int(minimum) => checkedInt(n)
    | _ => fail(label ++ " must be an integer >= " ++ string_of_int(minimum))
    };
  let boolean = (label, value) =>
    switch (Js.Json.decodeBoolean(value)) {
    | Some(b) => b
    | None => fail(label ++ " must be a boolean")
    };
  let text = (maximum, label, value) =>
    switch (Js.Json.decodeString(value)) {
    | Some(s) when String.length(s) <= maximum => s
    | _ => fail(label ++ " must be a string of at most " ++ string_of_int(maximum) ++ " characters")
    };
  let array = (decode, label, value) =>
    switch (Js.Json.decodeArray(value)) {
    | None => fail(label ++ " must be an array")
    | Some(items) => items->Js.Array.mapi(~f=(item, index) =>
        decode(label ++ "[" ++ string_of_int(index) ++ "]", item))
    };
  let suit = (label, value) => {
    let name = text(8, label, value);
    switch (name) {
    | "clubs" | "diamonds" | "hearts" | "spades" => name
    | _ => fail(label ++ " has an unknown suit")
    };
  };
  let street = (label, value) => {
    let name = text(8, label, value);
    switch (name) {
    | "lobby" | "preflop" | "flop" | "turn" | "river" | "showdown" => name
    | _ => fail(label ++ " has an unknown street")
    };
  };
  let card = (label, value): rawCard => {
    let data = object_(label, value);
    let rank = field(data, "rank", integer(2));
    let suit = field(data, "suit", suit);
    if (rank > 14) {
      fail(label ++ ".rank must be at most 14");
    };
    {rank, suit};
  };
  let seat = (label, value) => {
    let result = integer(0, label, value);
    if (result > 5) {
      fail(label ++ " must be a seat from 0 to 5");
    };
    result;
  };
  let player = (label, value): rawPlayer => {
    let data = object_(label, value);
    let holeCards = field(data, "holeCards", array(card));
    let holeCardCount = field(data, "holeCardCount", integer(0));
    let visible = Array.length(holeCards);
    if (holeCardCount > 2 || visible != 0 && visible != holeCardCount) {
      fail(label ++ " has inconsistent hidden card data");
    };
    {
      id: field(data, "id", seat),
      name: field(data, "name", text(32)),
      chips: field(data, "chips", integer(0)),
      holeCards,
      holeCardCount,
      folded: field(data, "folded", boolean),
      allIn: field(data, "allIn", boolean),
      busted: field(data, "busted", boolean),
      committed: field(data, "committed", integer(0)),
      streetCommitted: field(data, "streetCommitted", integer(0)),
      hasActed: field(data, "hasActed", boolean),
      canRaise: field(data, "canRaise", boolean),
      lastAction: field(data, "lastAction", text(80)),
    };
  };
  let game = value: rawGame => {
    let data = object_("state.game", value);
    let players = field(data, "players", array(player));
    if (Array.length(players) != 6) {
      fail("state.game.players must contain six seats");
    };
    let current = required(data, "currentPlayer");
    let deck = field(data, "deck", array(card));
    let nextCard = field(data, "nextCard", integer(0));
    let rngSeed = field(data, "rngSeed", integer(0));
    if (Array.length(deck) != 0 || nextCard != 0 || rngSeed != 0) {
      fail("state.game exposed private deck or RNG state");
    };
    let board = field(data, "board", array(card));
    if (Array.length(board) > 5) {
      fail("state.game.board has too many cards");
    };
    {
      players,
      dealer: field(data, "dealer", seat),
      smallBlind: field(data, "smallBlind", seat),
      bigBlind: field(data, "bigBlind", seat),
      currentPlayer: switch (Js.Json.decodeNull(current)) {
        | Some(_) => -1
        | None => seat("state.game.currentPlayer", current)
      },
      currentBet: field(data, "currentBet", integer(0)),
      minRaise: field(data, "minRaise", integer(0)),
      street: field(data, "street", street),
      board,
      deck,
      nextCard,
      handNumber: field(data, "handNumber", integer(0)),
      handOver: field(data, "handOver", boolean),
      deadPot: hasOwn(snd(data), "deadPot") ? field(data, "deadPot", integer(0)) : 0,
      awardedPot: hasOwn(snd(data), "awardedPot") ? field(data, "awardedPot", integer(0)) : 0,
      history: field(data, "history", array(text(180))),
      result: field(data, "result", text(512)),
      rngSeed,
    };
  };

  let probability = (label, value) =>
    switch (Js.Json.decodeNumber(value)) {
    | Some(n) when n >= 0.0 && n <= 1.0 => n
    | _ => fail(label ++ " must be a probability")
    };
  let probabilities = (label, value) => {
    let (_, data) = object_(label, value);
    let entries = Js.Dict.entries(data);
    if (Array.length(entries) == 0) {
      fail(label ++ " must not be empty");
    };
    entries->Js.Array.map(~f=((action, number)) => {
      if (String.length(action) == 0 || String.length(action) > 16) {
        fail(label ++ " has an invalid action name");
      };
      {action, value: probability(label ++ "." ++ action, number)};
    });
  };
  let model = (label, value) => {
    let result = text(128, label, value);
    if (result == "") {
      fail(label ++ " must not be empty");
    };
    result;
  };
  let clock = dict =>
    if (!hasOwn(dict, "clock") || Js.Json.test(Js.Dict.unsafeGet(dict, "clock"), Js.Json.Null)) {
      None;
    } else {
      let ((_, fields) as data) = object_("clock", Js.Dict.unsafeGet(dict, "clock"));
      let own = hasOwn(fields, "turn");
      let ms = name => own ? field(data, name, integer(0)) : 0;
      Some({
        turn: own ? field(data, "turn", integer(1)) : 0,
        receivedAt: now(),
        remainingMs: field(data, "remainingMs", integer(0)),
        regularMs: ms("regularMs"), bankMs: ms("bankMs"),
        reservedMs: ms("reservedMs"), refillMs: ms("refillMs"),
      });
    };
  let room = (message, table: rawGame): room => {
    let sittingOut = hasOwn(message, "sittingOut")
      ? array(seat, "sittingOut", Js.Dict.unsafeGet(message, "sittingOut")) : [||];
    /* Only real cards from a server frame are visible. Never treat the
       local card-back placeholders as known cards for equity or replay. */
    let faceUpSeats =
      table.players
      ->Js.Array.filter(~f=(p: rawPlayer) => Array.length(p.holeCards) == 2)
      ->Js.Array.map(~f=(p: rawPlayer) => p.id);
    if (hasOwn(message, "room")) {
      let data = object_("room", Js.Dict.unsafeGet(message, "room"));
      let code = field(data, "code", text(24));
      let players = field(data, "players", integer(1));
      if (!PokerSession.Session.validInvite(code) || players > 6) {
        fail("Invalid private table");
      };
      let (missedBlinds, blindChoice) = if (hasOwn(message, "blind")) {
        let blind = object_("blind", Js.Dict.unsafeGet(message, "blind"));
        let choice = field(blind, "choice", text(6));
        let owed = field(blind, "owed", integer(0));
        if (owed > PokerEngine.smallBlindAmount + PokerEngine.bigBlindAmount
            || !Array.exists(c => c == choice, [|"away", "wait", "post", "active"|])) {
          fail("Invalid missed blinds");
        };
        (owed, choice);
      } else {(0, "active")};
      {
        missedBlinds,
        blindChoice,
        invite: PokerSession.Session.inviteUrl(code),
        host: field(data, "host", boolean),
        players,
        canDeal: field(data, "canDeal", boolean),
        sittingOut,
        faceUpSeats,
      };
    } else {
      {...solo, sittingOut, faceUpSeats};
    };
  };
  let status = data: status => {
    let opponentMode = field(data, "opponentMode", text(8));
    if (opponentMode != "jev" && opponentMode != "local") {
      fail("status.opponentMode is unknown");
    };
    {
      persistent: hasOwn(snd(data), "persistent") && field(data, "persistent", boolean),
      available: field(data, "available", boolean),
      model: field(data, "model", model),
      opponentMode,
      showJevDecisions:
        !hasOwn(snd(data), "showJevDecisions") || field(data, "showJevDecisions", boolean),
    };
  };
  let jevDecision = data: decisionEvent => {
    let decision = field(data, "decision", object_);
    let adjustment =
      switch (field(decision, "source", text(12))) {
      | "model" => None
      | "policy" => Some(field(decision, "adjustment", text(64)))
      | _ => fail("Unknown Jev decision source")
      };
    {
      seat: field(data, "seat", seat),
      handNumber: field(data, "handNumber", integer(1)),
      street: field(data, "street", street),
      actionLabel: field(data, "actionLabel", text(80)),
      decision: {
        model: field(decision, "model", model),
        timing: hasOwn(snd(data), "requestMs") && hasOwn(snd(data), "pacingMs")
          ? Some((field(data, "requestMs", integer(0)), field(data, "pacingMs", integer(0))))
          : None,
        modelChoice:
          if (hasOwn(snd(decision), "modelChoice")) {
            field(decision, "modelChoice", text(16));
          } else if (adjustment == None) {
            /* Original v1 model events always played the unmodified choice. */
            field(field(decision, "action", object_), "kind", text(16));
          } else {
            fail("Missing original Jev choice");
          },
        adjustment,
        confidence: field(decision, "confidence", probability),
        probabilities: field(decision, "probabilities", probabilities),
      },
    };
  };

  let uuidPattern = Js.Re.fromString("^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$");
  let summary = (label, value): PokerArchive.summary => {
    let data = object_(label, value);
    let uuid = if (hasOwn(snd(data), "uuid")) {
      let id = field(data, "uuid", text(36));
      if (!uuidPattern->Js.Re.test(~str=id)) {fail("Invalid hand UUID")};
      Some(id);
    } else {None};
    {
      uuid,
      number: field(data, "number", integer(1)),
      pot: field(data, "pot", integer(0)),
      result: field(data, "result", text(512)),
    };
  };

  let replayEvent = (number, label, value) => {
    let ((_, dict) as data) = object_(label, value);
    let table = game(required(data, "game"));
    if (table.handNumber != number || table.street == "lobby") {
      fail("Invalid replay hand");
    };
    let decision = if (hasOwn(dict, "decision")) {
      let event = field(data, "decision", object_);
      if (field(event, "version", integer(1)) != 1 || field(event, "type", text(16)) != "jevDecision") {
        fail("Invalid replay decision");
      };
      let decoded = jevDecision(event);
      if (decoded.handNumber != number) {fail("Wrong decision hand")};
      Some(decoded);
    } else {None};
    ({table, room: room(dict, table)}, decision);
  };

  type message =
    | Session(option(string))
    | Archive(array(PokerArchive.summary))
    | Replay(int, int, unit => array((snapshot, option(decisionEvent))))
    | State(snapshot, option(clock))
    | Clock(option(clock))
    | Status(status)
    | Thinking(int)
    | JevDecision(decisionEvent)
    | ServerError(string);

  let message = payload => {
    let ((_, dict) as envelope) = object_("stream message", payload);
    if (field(envelope, "version", integer(1)) != 1) {
      fail("Unsupported poker stream protocol version");
    };
    let kind = field(envelope, "type", text(16));
    let data = (kind, dict);
    switch (kind) {
    | "state" =>
      let table = game(required(envelope, "game"));
      State({table, room: room(dict, table)}, clock(dict));
    | "clock" => Clock(clock(dict))
    | "status" => Status(status(data))
    | "session" =>
      let token = required(data, "token");
      if (Js.Json.test(token, Js.Json.Null)) {
        Session(None);
      } else {
        let token = text(43, "session.token", token);
        if (!PokerSession.Session.validToken(token)) {fail("Invalid session token")};
        Session(Some(token));
      };
    | "archive" => Archive(field(data, "hands", array(summary)))
    | "replay" =>
      let id = field(data, "requestId", integer(1));
      let number = field(data, "number", integer(1));
      /* Do not process frames from canceled or superseded reads. */
      Replay(id, number, () => field(data, "events", array(replayEvent(number))));
    | "thinking" =>
      ignore(field(data, "street", street));
      ignore(field(data, "model", model));
      ignore(field(data, "handNumber", integer(1)));
      Thinking(field(data, "seat", seat));
    | "jevDecision" => JevDecision(jevDecision(data))
    | "error" => ServerError(field(data, "message", text(512)))
    | _ => fail("Unknown poker stream message type: " ++ kind)
    };
  };
};

let suitOfString =
  fun
  | "diamonds" => Diamonds
  | "hearts" => Hearts
  | "spades" => Spades
  | _ => Clubs;

let streetOfString =
  fun
  | "preflop" => Preflop
  | "flop" => Flop
  | "turn" => Turn
  | "river" => River
  | "showdown" => Showdown
  | _ => Lobby;

let cardOfRaw = (card: rawCard): card => {rank: card.rank, suit: suitOfString(card.suit)};

let playerOfRaw = (player: rawPlayer): player => {
  let visibleCards = player.holeCards->Js.Array.map(~f=cardOfRaw);
  /* Empty hidden holeCards plus a count represents card backs only. These
     generic local placeholders are not in faceUpSeats and contain no card
     information from the server. */
  let holeCards =
    if (Array.length(visibleCards) == 0 && player.holeCardCount > 0) {
      Array.init(player.holeCardCount, _ => ({rank: 2, suit: Clubs} : card));
    } else {
      visibleCards;
    };
  {
    id: player.id,
    name: player.name,
    chips: player.chips,
    holeCards,
    folded: player.folded,
    allIn: player.allIn,
    busted: player.busted,
    committed: player.committed,
    streetCommitted: player.streetCommitted,
    hasActed: player.hasActed,
    canRaise: player.canRaise,
    lastAction: player.lastAction,
  };
};

let gameOfRaw = (game: rawGame): game => {
  players: game.players->Js.Array.map(~f=playerOfRaw),
  dealer: game.dealer,
  smallBlind: game.smallBlind,
  bigBlind: game.bigBlind,
  currentPlayer: game.currentPlayer < 0 ? None : Some(game.currentPlayer),
  currentBet: game.currentBet,
  minRaise: game.minRaise,
  street: streetOfString(game.street),
  board: game.board->Js.Array.map(~f=cardOfRaw),
  deck: [||],
  nextCard: 0,
  handNumber: game.handNumber,
  handOver: game.handOver,
  awardedPot: game.awardedPot,
  deadPot: game.deadPot,
  history: game.history,
  result: game.result,
  rngSeed: 0,
};

let decisionOfRaw = (event: decisionEvent): jevDecision => {
  seat: event.seat,
  handNumber: event.handNumber,
  street: streetOfString(event.street),
  actionLabel: event.actionLabel,
  decision: event.decision,
};

let archiveDecision = (event: jevDecision): PokerArchive.jev => {
  seat: event.seat, number: event.handNumber, street: event.street,
  model: event.decision.model, choice: event.decision.modelChoice,
  adjustment: event.decision.adjustment,
};

let reconstruct = (events: array((snapshot, option(decisionEvent)))) => {
  let count = Array.length(events);
  if (count == 0 || !fst(events[count - 1]).table.handOver) {
    Error();
  } else {
    let history = ref(PokerHistory.empty);
    events->Js.Array.forEach(~f=((raw, decision)) => {
      let jev = switch (decision) {
      | Some(event) => Some(archiveDecision(decisionOfRaw(event)))
      | None => None
      };
      history := PokerHistory.record(~jev?, history^, gameOfRaw(raw.table), raw.room.faceUpSeats);
    });
    switch (history^.hands) {
    | [|hand|] => Ok(hand)
    | _ => Error()
    };
  };
};

let streetName = street =>
  switch (street) {
  | Preflop => "preflop"
  | Flop => "flop"
  | Turn => "turn"
  | River => "river"
  | Lobby => "lobby"
  | Showdown => "showdown"
  };
