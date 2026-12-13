/* Cloudflare and Fetch bindings. No globals are evaluated at import time,
   so the same module can also be loaded by an offline build or test. */
type env;
type context;
type namespace;
type stub;
type id;
type socket;
type autoResponse;
type request;
type response;
type headers;
type signal;

[@mel.get] external realtime: env => namespace = "REALTIME";
[@mel.get] external containers: env => namespace = "DEMOS";
[@mel.get_index] external variable: (env, string) => Js.Json.t = "";
[@mel.get] external objectId: context => id = "id";
[@mel.send] external equals: (id, id) => bool = "equals";
[@mel.send] external idFromName: (namespace, string) => id = "idFromName";
[@mel.send] external getByName: (namespace, string) => stub = "getByName";
[@mel.send] external refresh: (stub, string) => Js.Promise.t(int) = "refresh";
[@mel.send] external fetch: (stub, request) => Js.Promise.t(response) = "fetch";

[@mel.new] external pair: unit => (socket, socket) = "WebSocketPair";
[@mel.send] external accept: (context, socket) => unit = "acceptWebSocket";
[@mel.send] external peers: context => array(socket) = "getWebSockets";
[@mel.new] external autoResponse: (string, string) => autoResponse = "WebSocketRequestResponsePair";
[@mel.send] external setAutoResponse: (context, autoResponse) => unit = "setWebSocketAutoResponse";
[@mel.send] external attach: (socket, array(string)) => unit = "serializeAttachment";
[@mel.send] external attachment: socket => Js.Nullable.t(array(string)) = "deserializeAttachment";
[@mel.get] external readyState: socket => int = "readyState";
[@mel.send] external send: (socket, string) => unit = "send";
[@mel.send] external close: (socket, int, string) => unit = "close";

[@mel.get] external method_: request => string = "method";
[@mel.get] external url: request => string = "url";
[@mel.get] external headers: request => headers = "headers";
[@mel.send] external header: (headers, string) => Js.Null.t(string) = "get";
[@mel.get] external status: response => int = "status";
[@mel.send] external json: response => Js.Promise.t(Js.Json.t) = "json";
[@mel.scope "AbortSignal"] external timeout: int => signal = "timeout";
[@mel.new] external post: (string, {.
  "method": string, "redirect": string, "signal": signal,
  "headers": {. "content-type": string, "x-resync-edge-token": string},
  "body": string,
}) => request = "Request";
[@mel.new] external empty: (Js.Null.t(string), {. "status": int}) => response = "Response";
[@mel.new] external upgrade: (Js.Null.t(string), {. "status": int, "webSocket": socket}) => response = "Response";
