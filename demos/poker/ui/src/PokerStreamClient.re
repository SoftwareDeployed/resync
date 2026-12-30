include PokerView;

[@melange_only]
module Session = PokerSession.Session;

type t = {
  sendJson: Js.Json.t => unit,
  close: unit => unit,
};

[@melange_only]
module Browser = {
  external setTimeout: (unit => unit, int) => int = "setTimeout";
  external clearTimeout: int => unit = "clearTimeout";
};

[@melange_only]
module Remote = {
  type pending = {
    id: int,
    summary: PokerArchive.summary,
    reply: result(PokerArchive.hand, unit) => unit,
    timer: int,
  };

  /* One review at a time. Request IDs keep increasing across table resets;
     the generation also invalidates reads held by a previous render. */
  let create = (ready, send, publish, reconstruct) => {
    let generation = ref(0);
    let serial = ref(0);
    let pending = ref(None: option(pending));
    let cancel = id => switch (pending^) {
    | Some(request) when request.id == id =>
      Browser.clearTimeout(request.timer);
      pending := None;
    | _ => ()
    };
    let failPending = () => switch (pending^) {
    | Some(request) => cancel(request.id); request.reply(Error())
    | None => ()
    };
    let archive = summaries => {
      let scope = generation^;
      let read: PokerArchive.read = (number, reply) => {
        switch (Array.find_opt((hand: PokerArchive.summary) => hand.number == number, summaries)) {
        | Some(summary) when scope == generation^ && ready() =>
          failPending();
          serial := serial^ + 1;
          let id = serial^;
          let timer = Browser.setTimeout(() => {
            cancel(id);
            reply(Error());
          }, 15000);
          pending := Some({id, summary, timer, reply});
          try {
            send(PokerIntent.replay(number, id));
          } {
          | _ => failPending()
          };
          () => cancel(id);
        | _ => reply(Error()); () => ()
        };
      };
      publish(({summaries, read}: PokerArchive.source));
    };
    let reset = () => {
      generation := generation^ + 1;
      failPending();
      archive([||]);
    };
    let receive = (id, number, events) => switch (pending^) {
    | Some(request) when request.id == id =>
      cancel(id);
      let result = try {
        /* Keep the authorized summary (including its diagnostic UUID) while
           using only the table-scoped hand number as the replay selector. */
        if (request.summary.number != number) {
          Error();
        } else {
          switch (reconstruct(events())) {
          | Ok((hand: PokerArchive.hand)) when hand.summary.number == number =>
            Ok({...hand, summary: request.summary})
          | _ => Error()
          };
        };
      } {
      | _ => Error()
      };
      request.reply(result);
    | _ => ()
    };
    (archive, receive, reset, failPending);
  };
};

[@melange_only]
let rawConnect = (path, onOpen, onState, onClock, onStatus, onThinking, onDecision, onServerError, onDisconnected, onArchive, reconstruct): t => {
  let transport: ref(option(RealtimeClient.Socket.stream_handle)) = ref(None);
  let ready = () =>
    switch (transport^) {
    | Some(stream) => stream.ready()
    | None => false
    };
  let send = text =>
    switch (transport^) {
    | Some(stream) => stream.sendText(Js.Json.stringify(text))
    | None => ()
    };
  let (archive, receive, reset, failPending) = Remote.create(ready, send, onArchive, reconstruct);
  let first = ref(true);
  let persistent = ref(false);
  let attached = ref(false);
  let enabled = ref(false);
  let sendJson = text => if (enabled^) {send(text)};
  let joinInvite = () => if (ready()) {
    Session.takeInvite(~attached=attached^, ~join=code => send(PokerIntent.join(code)), ~onServerError);
  };
  let enable = () => if (!enabled^) {
    enabled := true;
    onOpen();
    /* A same-page invite must not race an outstanding restore either. */
    Session.listen(joinInvite);
    joinInvite();
  };
  let cleanup = () => {
    Session.unlisten(joinInvite);
    transport := None;
    failPending();
  };
  let negotiate = (status: status) => {
    if (first^) {
      first := false;
      persistent := status.persistent;
      if (persistent^) {reset()};
      /* The opening lobby snapshot may arrive while restoring. Only a
         session reply may replace or clear the stored credential. */
      switch (persistent^ && !Session.invited() ? Session.load() : None) {
      | Some(token) => send(PokerIntent.restore(token))
      | None => enable()
      };
    };
    onStatus({...status, persistent: persistent^});
  };
  let close = () =>
    switch (transport^) {
    | Some(stream) =>
      cleanup();
      stream.close();
    | None => ()
    };
  let onFrame = payload => {
    try {
      switch (Decode.message(payload)) {
      | State(snapshot, clock) =>
        /* Ignore the fresh socket's placeholder lobby while restore
           is in flight. Only the authenticated snapshot is playable. */
        if (enabled^ || attached^) {
          onState(snapshot);
          onClock(clock);
          if (attached^) {enable()};
        };
      | Clock(clock) => onClock(clock)
      | Status(status) => negotiate(status)
      | Session(token) =>
        if (persistent^) {
          Session.save(token);
          attached := token != None;
          reset();
          if (!attached^) {enable()};
        };
      | Archive(hands) => if (attached^) {archive(hands)}
      | Replay(id, number, events) => receive(id, number, events)
      | Thinking(seat) => onThinking(seat)
      | JevDecision(decision) => onDecision(decision)
      | ServerError(message) =>
        if (persistent^ && !enabled^) {
          /* A rejected attach is not a revocation. Keep the only
             credential in this tab and allow a later reload. */
          close();
          onDisconnected(message ++ " Reload to retry.");
        } else {
          onServerError(message);
        }
      };
    } {
    | _ =>
      /* JSON parser exceptions can contain part of the credential. */
      onServerError("Table stream parse error: invalid message");
    }
  };
  let onDisconnect = code => {
    cleanup();
    onDisconnected(code == 4001
      ? "Disconnected after 10 minutes of inactivity. Reload to play again."
      : "Disconnected from the table. Reload to reconnect.");
  };
  try {
    transport := Some(RealtimeClient.Socket.openStream(~eventUrl=path, ~onFrame, ~onDisconnect));
  } {
  | _ => onDisconnected("Unable to connect to the table stream. Reload to retry.")
  };
  {sendJson, close};
};

[@native_only]
let rawConnect = (_path, _onOpen, _onState, _onClock, _onStatus, _onThinking, _onDecision, _onServerError, _onDisconnected, _onArchive, _reconstruct) => {
  {sendJson: _ => (), close: () => ()};
};

let connect = (~onOpen, ~onState, ~onClock, ~onStatus, ~onThinking, ~onDecision, ~onServerError, ~onDisconnected, ~onArchive) =>
  rawConnect(
    RouteHandles.Stream.href(),
    onOpen,
    (raw: snapshot) => onState(gameOfRaw(raw.table), raw.room),
    onClock,
    onStatus,
    onThinking,
    raw => onDecision(decisionOfRaw(raw)),
    onServerError,
    onDisconnected,
    onArchive,
    reconstruct,
  );

let host = connection => connection.sendJson(PokerIntent.host());
let leave = connection => connection.sendJson(PokerIntent.leave());
let deal = connection => connection.sendJson(PokerIntent.deal());
let resume = connection => connection.sendJson(PokerIntent.resume());
let returnToPlay = (connection, ~post) => connection.sendJson(PokerIntent.returnToPlay(~post));
let requestTime = (connection, turn) => connection.sendJson(PokerIntent.requestTime(turn));
let restart = connection => connection.sendJson(PokerIntent.restart());
let selectMode = (connection, mode) => connection.sendJson(PokerIntent.selectMode(mode));
let act = (connection, action) => connection.sendJson(PokerIntent.act(action));
