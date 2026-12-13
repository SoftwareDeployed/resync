/* Only platform entrypoints and server-side configuration selectors. */
type t;
type app;

let make: (array(app), Workers.context, Workers.env) => t;
let cloudflareEnabled: Workers.env => bool;
let edgeToken: (app, Workers.env) => option(string);
let upgradeSocket: (t, Workers.request) => Workers.response;
let webSocketMessage: (t, Workers.socket, Js.Json.t) => Js.Promise.t(unit);
let webSocketClose: (Workers.socket, int) => unit;
let webSocketError: Workers.socket => unit;
let refresh: (t, Js.Undefined.t(string)) => Js.Promise.t(int);
let committed: (array(app), Workers.env, Js.Json.t, Js.Json.t) => Js.Promise.t(int);
