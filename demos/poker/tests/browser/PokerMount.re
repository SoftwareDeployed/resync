/* A loopback edge for one browser context. Keep the browser's Host and
   Origin; never interpret or record WebSocket data. */
open Js.Promise;
let prefix = "/demos/poker";
let loopback = "127.0.0.1";
type server;
type request;
type headers;
type response;
type upstream;
type socket;
type buffer;
[@mel.module "node:http"] external create: ((request, response) => unit) => server = "createServer";
[@mel.get] external requestMethod: request => string = "method";
[@mel.get] external url: request => string = "url";
[@mel.get] external headers: request => headers = "headers";
[@mel.get] external raw: request => array(string) = "rawHeaders";
[@mel.get] external status: request => int = "statusCode";
[@mel.module "node:http"] external get: (string, {. "headers": headers}, request => unit) => upstream = "get";
[@mel.send] external rejectMethod: (response, int) => unit = "writeHead";
[@mel.send] external writeHead: (response, int, headers) => unit = "writeHead";
[@mel.send] external finish: response => unit = "end";
[@mel.send] external pipeResponse: (request, response) => unit = "pipe";
[@mel.send] external upgrade: (server, string, (request, socket, buffer) => unit) => unit = "on";
[@mel.module "node:net"] external connect: (int, string) => socket = "connect";
[@mel.send] external endSocket: (socket, string) => unit = "end";
[@mel.send] external write: (socket, string) => unit = "write";
[@mel.send] external writeHeadBytes: (socket, buffer) => unit = "write";
[@mel.send] external pipe: (socket, socket) => unit = "pipe";
[@mel.send] external once: ('a, string, unit => unit) => unit = "once";
[@mel.send] external destroy: 'a => unit = "destroy";
[@mel.send] external listen: (server, int, string, unit => unit) => unit = "listen";
[@mel.send] external address: server => {. "port": int} = "address";
[@mel.send] external close: (server, unit => unit) => unit = "close";

type t = {
  server,
  base: string,
  mutable refused: list(string),
  mutable paths: list(string),
  mutable upgrades: list(string),
  mutable sockets: list(socket),
  mutable outside: bool,
};

let start = () => make((~resolve, ~reject) => {
  let state = ref(None);
  let strip = req => {
    let edge = Option.get(state^);
    let path = url(req);
    if (String.starts_with(path, ~prefix=prefix ++ "/")) {
      Some(String.sub(path, String.length(prefix), String.length(path) - String.length(prefix)));
    } else {
      edge.outside = true;
      None;
    };
  };
  let server = create((req, response) => switch (strip(req)) {
  | None => finish(response)
  | Some(_) when requestMethod(req) != "GET" =>
    let edge = Option.get(state^);
    edge.refused = [requestMethod(req), ...edge.refused];
    rejectMethod(response, 405);
    finish(response)
  | Some(path) =>
    let edge = Option.get(state^);
    edge.paths = [path, ...edge.paths];
    let upstream = get(PokerTestServer.baseUrl ++ path, {"headers": headers(req)}, reply => {
      writeHead(response, status(reply), headers(reply));
      pipeResponse(reply, response);
    });
    once(upstream, "error", () => destroy(response));
  });
  upgrade(server, "upgrade", (req, browser, head) => switch (strip(req)) {
  | None => destroy(browser)
  | Some(_) when requestMethod(req) != "GET" =>
    let edge = Option.get(state^);
    edge.refused = [requestMethod(req), ...edge.refused];
    endSocket(browser, "HTTP/1.1 405 Method Not Allowed\r\nConnection: close\r\n\r\n")
  | Some(path) =>
    let edge = Option.get(state^);
    let dream = connect(PokerTestServer.port, loopback);
    edge.sockets = [browser, dream, ...edge.sockets];
    edge.upgrades = [path, ...edge.upgrades];
    let link = (a, b) => {
      once(a, "error", () => destroy(a));
      once(a, "close", () => destroy(b));
    };
    link(browser, dream);
    link(dream, browser);
    write(dream, "GET " ++ path ++ " HTTP/1.1\r\n");
    Array.iteri((i, field) => write(dream, field ++ (i mod 2 == 0 ? ": " : "\r\n")), raw(req));
    write(dream, "\r\n");
    writeHeadBytes(dream, head);
    pipe(browser, dream);
    pipe(dream, browser);
  });
  once(server, "error", () => reject(. Failure("Cannot bind poker test proxy")));
  listen(server, 0, loopback, () => {
    let base = "http://" ++ loopback ++ ":" ++ string_of_int(address(server)##port) ++ prefix ++ "/";
    let edge = {server, base, refused: [], paths: [], upgrades: [], sockets: [], outside: false};
    state := Some(edge);
    resolve(. edge);
  });
});

let stop = edge => make((~resolve, ~reject as _) => {
  List.iter(destroy, edge.sockets);
  let done_ = ();
  close(edge.server, () => resolve(. done_));
});
