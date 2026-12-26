/* A real WebSocket, intercepted before hydration. Synthetic deliveries use
   the current channel but never copy a credential into a fixture. */
type socket;
type constructor;
type handler;
type event;
type global;
external window: global = "window";
[@mel.get] external websocket: global => constructor = "WebSocket";
[@mel.set] external install: (global, constructor) => unit = "WebSocket";
[@mel.new] external proxy: (constructor, handler) => constructor = "Proxy";
[@mel.obj] external intercept:
  (~construct: (constructor, array(string)) => socket, unit) => handler = "";
[@mel.scope "Reflect"] external construct: (constructor, array(string)) => socket = "construct";
[@mel.send] external listen: (socket, string, event => unit) => unit = "addEventListener";
[@mel.send] external dispatch: (socket, event) => bool = "dispatchEvent";
[@mel.send] external stop: event => unit = "stopImmediatePropagation";
[@mel.send] external close: socket => unit = "close";
[@mel.scope "location"] external search: string = "search";
[@mel.get] external data: event => string = "data";
[@mel.get] external code: event => int = "code";
[@mel.new] external closeEvent: (string, {. "code": int}) => event = "CloseEvent";
[@mel.new] external message: (string, {. "data": string}) => event = "MessageEvent";
[@mel.set] external setIdle: (global, unit => unit) => unit = "pokerIdle";
[@mel.set] external setBust: (global, unit => unit) => unit = "pokerBust";
[@mel.set] external setCode: (global, int) => unit = "pokerCloseCode";
[@mel.set] external setFixture: (global, string => unit) => unit = "pokerFixture";
[@mel.scope "crypto"] external uuid: unit => string = "randomUUID";
let obj = value => value->Js.Json.decodeObject->Option.get;
let get = (dict, key) => Js.Dict.unsafeGet(dict, key);
let str = Js.Json.string;
let num = Js.Json.number;
let json = fields => fields->Js.Dict.fromArray->Js.Json.object_;
type element;
[@mel.scope "document"] external root: element = "documentElement";
[@mel.send] external clone: (element, bool) => element = "cloneNode";
[@mel.send] external query: (element, string) => Js.Null.t(element) = "querySelector";
[@mel.send] external remove: element => unit = "remove";
[@mel.get] external markup: element => string = "outerHTML";
[@mel.get] external value: element => string = "value";
[@mel.scope "sessionStorage"] external getItem: string => Js.Null.t(string) = "getItem";
[@mel.scope "location"] external hash: string = "hash";
external sessionStorage: Js.Json.t = "sessionStorage";
external localStorage: Js.Json.t = "localStorage";
[@mel.scope "indexedDB"] external databases: unit => Js.Promise.t(array(Js.Json.t)) = "databases";
[@mel.get] external broadcast: global => constructor = "BroadcastChannel";
[@mel.set] external installBroadcast: (global, constructor) => unit = "BroadcastChannel";
[@mel.set] external setPrivacy: (global, string => Js.Promise.t(bool)) => unit = "pokerPrivacy";
/* The application only exposes whether its private serialization is
   exactly null, never the serialized value, even on failure. */
[@mel.set] external setAudit: (global, bool => unit) => unit = "pokerAuditSnapshot";
[@mel.set] external setLoaded: (global, unit => unit) => unit = "pokerStatusLoaded";
[@mel.set] external setCount: (global, int) => unit = "pokerQueryResults";
let snapshots = ref(0);
let redacted = ref(true);
let results = ref(0);
setAudit(window, valid => {incr(snapshots); redacted := redacted^ && valid});
setLoaded(window, () => {incr(results); setCount(window, results^)});
let broadcasts = ref(0);
let credential = ref(None);
let holding = ref(search == "?hold");
let queued = ref([||]);
[@mel.set] external setHeld: (global, bool) => unit = "pokerHeld";
installBroadcast(window, proxy(broadcast(window), intercept(~construct=(target, args) => {
  incr(broadcasts);
  construct(target, args);
}, ())));

/* The only exception is the one tab-local restore credential. Neither
   capability belongs in SSR data, the query cache, IDB or cross-tab traffic. */
setPrivacy(window, request => {
  let persisted = Js.String.startsWith(~prefix="!", request);
  let expected = persisted ? Js.String.slice(~start=1, request) : request;
  let tree = clone(root, true);
  let invite = query(tree, "#table-invite")->Js.Null.toOption;
  let share = Option.map(value, invite);
  Option.iter(remove, invite);
  let token = getItem("poker.session.v1")->Js.Null.toOption;
  let tab = Js.Json.stringify(sessionStorage);
  let body = markup(tree) ++ Js.Json.stringify(localStorage);
  let code = Js.String.slice(~start=(-24), expected);
  let clean = needle => !Js.String.includes(~search=needle, body);
  let valid = credential^ == token && (!persisted || token != None) && switch (token) {
  | Some(secret) => clean(secret) && Array.length(Js.String.split(~sep=secret, tab)) == 2
  | None => true
  };
  databases() |> Js.Promise.then_(dbs => Js.Promise.resolve(
    valid && (getItem("poker.transport")->Js.Null.toOption != Some("resync") || (snapshots^ > 0 && redacted^))
    && broadcasts^ == 0 && Array.length(dbs) == 0 && hash == ""
    && clean(code) && !Js.String.includes(~search=code, tab)
    && (expected == code ? share == None : share == Some(expected))
  ));
});

let watch = (target, args) => {
  let socket = construct(target, args);
  let latest = ref(None);
  let channel = ref(None);
  let dropping = ref(false);
  let prior = ref(None);
  let deliver = payload => ignore(dispatch(socket, message("message", {"data": Js.Json.stringify(payload)})));
  let rec observe = (event, payload) => {
    let dict = obj(payload);
    switch (get(dict, "type")->Js.Json.decodeString) {
    | Some("batch") => get(dict, "messages")->Js.Json.decodeArray->Option.get->Js.Array.forEach(~f=observe(event))
    | Some("state") => latest := Some(payload)
    | Some("session") => credential := Js.Json.decodeString(get(dict, "token"))
    | Some("snapshot") when get(dict, "channel") != str("poker-status") =>
      Option.iter(token => credential := Js.Json.decodeString(token), Js.Dict.get(dict, "credential"));
      channel := Some(get(dict, "channel"));
      latest := Some(payload)
    | Some("ack") when dropping^ && get(dict, "status") == str("ok") =>
      dropping := false;
      stop(event);
      close(socket)
    | _ => ()
    };
  };
  listen(socket, "close", event => setCode(window, code(event)));
  listen(socket, "message", event => {
    let frame = Js.Json.parseExn(data(event));
    observe(event, frame);
    if (holding^ && latest^ != None) {
      stop(event);
      queued := (queued^)->Js.Array.concat(~other=[|frame|]);
      setHeld(window, true);
    };
  });
  setIdle(window, () => switch (channel^) {
  | None => ignore(dispatch(socket, closeEvent("close", {"code": 4001})))
  | Some(channel) => deliver(json([|("type", str("error")), ("channel", channel), ("message", str("idle"))|]))
  });
  let snapshot = () => {
    obj(Option.get(latest^))->Js.Dict.entries
    ->Js.Array.filter(~f=((key, _)) => key != "credential")
    ->Js.Dict.fromArray;
  };
  setBust(window, () => {
    let frame = snapshot();
    let state = switch (channel^) {
    | None => frame
    | Some(_) => obj(get(obj(get(frame, "payload")), "state"))
    };
    let game = obj(get(state, "game"));
    let players = get(game, "players")->Js.Json.decodeArray->Option.get;
    let hero = obj(players[0]);
    Js.Dict.set(hero, "chips", num(0.0));
    Js.Dict.set(hero, "busted", Js.Json.boolean(true));
    Js.Dict.set(game, "handOver", Js.Json.boolean(true));
    Js.Dict.set(game, "currentPlayer", Js.Json.null);
    Js.Dict.set(game, "street", str("showdown"));
    deliver(Js.Json.object_(frame));
  });
  setFixture(window, fun
    | "hold" => {holding := true; setHeld(window, false)}
    | "drop" => dropping := true
    | "release" => {
      holding := false;
      (queued^)->Js.Array.forEach(~f=deliver);
      queued := [||];
    }
    | "remember" => prior := Some(snapshot())
    | "stale" => {
      /* Present the prior turn and its legal call, but preserve the current
         revision and debit. The second click still goes through the driver. */
      let frame = Option.get(prior^);
      let current = snapshot();
      let projection = obj(get(frame, "payload"));
      let latest = obj(get(current, "payload"));
      let hero = view => {
        let game = obj(get(obj(get(view, "state")), "game"));
        let players = get(game, "players")->Js.Json.decodeArray->Option.get;
        obj(players[0]);
      };
      Js.Dict.set(hero(projection), "chips", get(hero(latest), "chips"));
      Js.Dict.set(projection, "revision", get(latest, "revision"));
      Js.Dict.set(frame, "lastProcessed", get(current, "lastProcessed"));
      deliver(Js.Json.object_(frame));
    }
    | ("thinking" | "old-hand" | "old-street") as kind => {
      let frame = snapshot();
      let payload = obj(get(frame, "payload"));
      let game = obj(get(obj(get(payload, "state")), "game"));
      let status = obj(get(payload, "status"));
      Js.Dict.set(status, "available", Js.Json.boolean(true));
      Js.Dict.set(status, "opponentMode", str("jev"));
      Js.Dict.set(game, "currentPlayer", num(1.));
      deliver(Js.Json.object_(frame));
      deliver(json([|
        ("type", str("custom")), ("channel", Option.get(channel^)), ("eventId", str(uuid())),
        ("payload", json([|
          ("type", str("thinking")), ("version", num(1.)), ("model", str("fixture")),
          ("handNumber", kind == "old-hand" ? num(2.) : num(1.)), ("seat", num(1.)),
          ("street", kind == "old-street" ? str("river") : str("preflop")),
        |])),
      |]));
    }
    | "events" => {
      let frame = snapshot();
      let status = obj(get(obj(get(frame, "payload")), "status"));
      Js.Dict.set(status, "available", Js.Json.boolean(true));
      Js.Dict.set(status, "showJevDecisions", Js.Json.boolean(true));
      deliver(Js.Json.object_(frame));
      let decision = label => json([|
        ("type", str("custom")), ("channel", Option.get(channel^)), ("eventId", str(uuid())),
        ("payload", json([|
          ("type", str("jevDecision")), ("version", num(1.)), ("handNumber", num(1.)),
          ("seat", num(1.)), ("street", str("preflop")), ("actionLabel", str(label)),
          ("decision", json([|
            ("source", str("model")), ("model", str("fixture")), ("modelChoice", str("call")),
            ("confidence", num(1.)), ("probabilities", json([|("call", num(1.))|])),
          |])),
        |])),
      |]);
      let first = decision("First decision");
      let batch = messages => deliver(json([|("type", str("batch")), ("messages", Js.Json.array(messages))|]));
      batch([|first, first|]);
      batch([|first, decision("Second decision")|]);
    }
    | _ => failwith("Unknown fixture")
  );
  socket;
};
install(window, proxy(websocket(window), intercept(~construct=watch, ())));
