open PokerTypes;

type status = {
  available: bool,
  model: string,
  opponentMode: string,
  showJevDecisions: bool,
};

type room = {
  invite: string,
  host: bool,
  players: int,
  canDeal: bool,
  sittingOut: array(int),
  faceUpSeats: array(int),
};
let solo: room = {
  invite: "", host: false, players: 0, canDeal: false, sittingOut: [||], faceUpSeats: [||],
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
  history: array(string),
  result: string,
  rngSeed: int,
};

type snapshot = {table: rawGame, room: room};

type t = {
  sendJson: string => unit,
  close: unit => unit,
};

let jsonObject = fields => {
  let dict = Js.Dict.empty();
  fields->Js.Array.forEach(~f=((key, value)) => Js.Dict.set(dict, key, value));
  Js.Json.object_(dict);
};

let intent = (kind, fields) =>
  jsonObject(
    Js.Array.concat(
      ~other=fields,
      [|("version", Js.Json.number(1.0)), ("type", Js.Json.string(kind))|],
    ),
  )->Js.Json.stringify;

[@melange_only]
module Browser = {
  type socket;
  type event;
  type historyState;
  [@mel.new] external connect: string => socket = "WebSocket";
  [@mel.get] external readyState: socket => int = "readyState";
  [@mel.scope "WebSocket"] external openState: int = "OPEN";
  [@mel.send] external send: (socket, string) => unit = "send";
  [@mel.send] external close: socket => unit = "close";
  [@mel.set] external onOpen: (socket, unit => unit) => unit = "onopen";
  [@mel.set] external onMessage: (socket, event => unit) => unit = "onmessage";
  [@mel.set] external onError: (socket, unit => unit) => unit = "onerror";
  [@mel.set] external onClose: (socket, event => unit) => unit = "onclose";
  [@mel.get] external code: event => int = "code";
  [@mel.get] external data: event => Js.Json.t = "data";
  [@mel.scope "location"] external protocol: string = "protocol";
  [@mel.scope "location"] external host: string = "host";
  [@mel.scope "location"] external origin: string = "origin";
  [@mel.scope "location"] external pathname: string = "pathname";
  [@mel.scope "location"] external search: string = "search";
  [@mel.scope "location"] external hash: string = "hash";
  [@mel.scope "history"] external state: historyState = "state";
  [@mel.scope "history"] external replaceState: (historyState, string, string) => unit = "replaceState";
  [@mel.scope "window"] external listen: (string, unit => unit) => unit = "addEventListener";
  [@mel.scope "window"] external unlisten: (string, unit => unit) => unit = "removeEventListener";
};

[@melange_only]
module Decode = {
  [@mel.scope ("Object", "prototype", "hasOwnProperty")]
  external hasOwn: (Js.Dict.t(Js.Json.t), string) => bool = "call";
  [@mel.scope "Number"] external safeInteger: float => bool = "isSafeInteger";
  /* int_of_float truncates to 32 bits, which could turn a bad seat or seed into zero. */
  external checkedInt: float => int = "%identity";
  let fail = Js.Exn.raiseError;
  let invitePattern = Js.Re.fromString("^[a-zA-Z0-9_-]{24}$");
  let validInvite = code => invitePattern->Js.Re.test(~str=code);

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
      if (!validInvite(code) || players > 6) {
        fail("Invalid private table");
      };
      {
        invite: Browser.origin ++ Browser.pathname ++ "#table=" ++ code,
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

  type message =
    | State(snapshot, option(clock))
    | Clock(option(clock))
    | Status(status)
    | Thinking(int)
    | JevDecision(decisionEvent)
    | ServerError(string);

  let message = payload => {
    let ((_, dict) as envelope) = object_("stream message", Js.Json.parseExn(payload));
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

[@melange_only]
let rawConnect = (path, onOpen, onState, onClock, onStatus, onThinking, onDecision, onServerError, onDisconnected): t => {
  let closed = ref(false);
  let disconnectReported = ref(false);
  let disconnected = message =>
    if (!disconnectReported^) {
      disconnectReported := true;
      onDisconnected(message);
    };
  let socket =
    try {
      let protocol = Browser.protocol == "https:" ? "wss://" : "ws://";
      Some(Browser.connect(protocol ++ Browser.host ++ path));
    } {
    | _ => None
    };
  switch (socket) {
  | None =>
    disconnected("Unable to connect to the table stream. Reload to retry.");
    {sendJson: _ => (), close: () => closed := true};
  | Some(socket) =>
    let ready = () => !closed^ && Browser.readyState(socket) == Browser.openState;
    let sendJson = text => if (ready()) {Browser.send(socket, text)};
    let joinInvite = () => {
      /* Keep the capability out of request URLs, access logs and referrers. */
      if (ready() && Js.String.startsWith(~prefix="#table=", Browser.hash)) {
        let code = Js.String.slice(~start=7, Browser.hash);
        Browser.replaceState(Browser.state, "", Browser.pathname ++ Browser.search);
        if (Decode.validInvite(code)) {
          sendJson(intent("join", [|("code", Js.Json.string(code))|]));
        } else {
          onServerError("Invalid table link. Ask the host for a new invite.");
        };
      };
    };
    let cleanup = () => {
      Browser.unlisten("hashchange", joinInvite);
      closed := true;
    };
    Browser.onOpen(socket, () => {
      if (!closed^) {
        onOpen();
        /* An invite followed from the same lobby only changes the hash. */
        Browser.listen("hashchange", joinInvite);
        joinInvite();
      };
    });
    Browser.onMessage(socket, event => {
      if (!closed^) {
        switch (Browser.data(event)->Js.Json.decodeString) {
        | None => ()
        | Some(payload) =>
          try {
            switch (Decode.message(payload)) {
            | State(snapshot, clock) => onState(snapshot); onClock(clock)
            | Clock(clock) => onClock(clock)
            | Status(status) => onStatus(status)
            | Thinking(seat) => onThinking(seat)
            | JevDecision(decision) => onDecision(decision)
            | ServerError(message) => onServerError(message)
            };
          } {
          | error =>
            let reason = switch (Js.Exn.asJsExn(error)) {
            | Some(err) => Js.Exn.message(err)
            | None => None
            };
            let detail = switch (reason) {
            | Some(message) when message != "" => message
            | _ => "invalid message"
            };
            onServerError("Table stream parse error: " ++ detail);
          }
        };
      };
    });
    Browser.onError(socket, () => disconnected("Table stream error. Reload to reconnect."));
    Browser.onClose(socket, event => {
      cleanup();
      disconnected(Browser.code(event) == 4001
        ? "Disconnected after 10 minutes of inactivity. Reload to play again."
        : "Disconnected from the table. Reload to reconnect.");
    });
    let close = () => {
      cleanup();
      disconnectReported := true;
      try (Browser.close(socket)) {
      | _ => ()
      };
    };
    {sendJson, close};
  };
};

[@native_only]
let rawConnect = (_path, _onOpen, _onState, _onClock, _onStatus, _onThinking, _onDecision, _onServerError, _onDisconnected) => {
  {sendJson: _ => (), close: () => ()};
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

let connect = (~onOpen, ~onState, ~onClock, ~onStatus, ~onThinking, ~onDecision, ~onServerError, ~onDisconnected) =>
  rawConnect(
    UniversalRouter.publicPath("/api/poker/stream"),
    onOpen,
    (raw: snapshot) => onState(gameOfRaw(raw.table), raw.room),
    onClock,
    onStatus,
    onThinking,
    raw => onDecision(decisionOfRaw(raw)),
    onServerError,
    onDisconnected,
  );

let host = connection => connection.sendJson(intent("host", [||]));
let leave = connection => connection.sendJson(intent("leave", [||]));
let deal = connection => connection.sendJson(intent("deal", [||]));
let resume = connection => connection.sendJson(intent("resume", [||]));
let requestTime = (connection, turn) =>
  connection.sendJson(intent("time", [|("turn", Js.Json.number(float_of_int(turn)))|]));
let restart = connection => connection.sendJson(intent("restart", [||]));
let selectMode = (connection, mode) =>
  connection.sendJson(intent("mode", [|("mode", Js.Json.string(mode))|]));

let act = (connection, action) => {
  let (kind, amount) =
    switch (action) {
    | Fold => ("fold", None)
    | Check => ("check", None)
    | Call => ("call", None)
    | Bet(amount) => ("bet", Some(amount))
    | RaiseTo(amount) => ("raise", Some(amount))
    | AllIn => ("all_in", None)
    };
  let fields =
    switch (amount) {
    | Some(value) => [|("kind", Js.Json.string(kind)), ("amount", Js.Json.number(float_of_int(value)))|]
    | None => [|("kind", Js.Json.string(kind))|]
    };
  connection.sendJson(intent("action", [|("action", jsonObject(fields))|]));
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
