/* Installed before hydration. Keep the real socket, observe its close code
   and allow deterministic fixtures without modifying server game state. */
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
[@mel.get] external data: event => string = "data";
[@mel.get] external code: event => int = "code";
[@mel.new] external closeEvent: (string, {. "code": int}) => event = "CloseEvent";
[@mel.new] external message: (string, {. "data": string}) => event = "MessageEvent";
[@mel.set] external setIdle: (global, unit => unit) => unit = "pokerIdle";
[@mel.set] external setBust: (global, unit => unit) => unit = "pokerBust";
[@mel.set] external setCode: (global, int) => unit = "pokerCloseCode";

let watch = (target, args) => {
  let socket = construct(target, args);
  let latest = ref(None);
  listen(socket, "close", event => setCode(window, code(event)));
  listen(socket, "message", event => {
    let payload = Js.Json.parseExn(data(event));
    switch (Js.Json.decodeObject(payload)) {
    | Some(dict) when Js.Dict.get(dict, "type") == Some(Js.Json.string("state")) =>
      latest := Some(dict)
    | _ => ()
    };
  });
  setIdle(window, () => ignore(dispatch(socket, closeEvent("close", {"code": 4001}))));
  setBust(window, () => {
    let state = Option.get(latest^);
    let game = Js.Dict.unsafeGet(state, "game")->Js.Json.decodeObject->Option.get;
    let players = Js.Dict.unsafeGet(game, "players")->Js.Json.decodeArray->Option.get;
    let hero = players[0]->Js.Json.decodeObject->Option.get;
    Js.Dict.set(hero, "chips", Js.Json.number(0.0));
    Js.Dict.set(hero, "busted", Js.Json.boolean(true));
    Js.Dict.set(game, "handOver", Js.Json.boolean(true));
    Js.Dict.set(game, "currentPlayer", Js.Json.null);
    Js.Dict.set(game, "street", Js.Json.string("showdown"));
    let text = Js.Json.stringify(Js.Json.object_(state));
    ignore(dispatch(socket, message("message", {"data": text})));
  });
  socket;
};

install(window, proxy(websocket(window), intercept(~construct=watch, ())));
