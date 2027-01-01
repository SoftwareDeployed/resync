/* Real loopback upgrades using the WebSocket server bundled with Playwright.
   Separate the test peer from Dream's receive loop: bursts of adjacent frames
   must be observable even when the last frame is immediately followed by close. */
open Melange_json.Primitives;
type server;
type request;
type response;
type tcp;
type buffer;
type peer;
type wsServer;
[@mel.module "node:http"] external createServer: ((request, response) => unit) => server = "createServer";
[@mel.module "playwright-core/lib/utilsBundle"] [@mel.new]
external wsServer: {. "noServer": bool} => wsServer = "wsServer";
[@mel.send] external upgrade: (wsServer, request, tcp, buffer, peer => unit) => unit = "handleUpgrade";
[@mel.get] external url: request => string = "url";
[@mel.send] external onData: (request, string, buffer => unit) => unit = "on";
[@mel.send] external onEnd: (request, string, unit => unit) => unit = "on";
[@mel.send] external onMessage: (peer, string, buffer => unit) => unit = "on";
[@mel.send] external onClose: (peer, string, unit => unit) => unit = "on";
[@mel.send] external toString: buffer => string = "toString";
[@mel.send] external writeHead: (response, int, {. "Content-Type": string}) => unit = "writeHead";
[@mel.send] external finish: (response, string) => unit = "end";
[@mel.send] external onUpgrade: (server, string, (request, tcp, buffer) => unit) => unit = "on";
[@mel.send] external listen: (server, int, string, unit => unit) => unit = "listen";
[@mel.send] external stop: server => unit = "close";
[@mel.send] external send: (peer, string) => unit = "send";
[@mel.send] external close: peer => unit = "close";
[@mel.send] external closeWith: (peer, int) => unit = "close";
[@mel.send] external terminate: peer => unit = "terminate";
[@mel.send] external destroy: tcp => unit = "destroy";

let start = () => {
  let upgrades = ref(0);
  let probes = ref(0);
  let openings = ref(0);
  let frames = ref([||]);
  let sockets = Hashtbl.create(4);
  let committed = Hashtbl.create(4);
  let stalled = ref([||]);
  let accept = peer => {
    incr(upgrades);
    let id = upgrades^;
    Hashtbl.add(sockets, id, peer);
    onClose(peer, "close", () => Hashtbl.remove(sockets, id));
    onMessage(peer, "message", data => {
      let frame = StoreJson.parse(toString(data));
      let field = name => StoreJson.field(frame, name);
      if (field("type") == Some(string_to_json("mutation"))) {
        /* Simulate committing once before losing a reply. */
        Hashtbl.replace(committed, (field("channel"), field("actionId")), field("action"));
      };
      let record = StoreJson.Object.make(dict => {
        StoreJson.Object.setInt(dict, "id", id);
        StoreJson.Object.setJson(dict, "frame", frame);
      });
      frames := (frames^)->Js.Array.concat(~other=[|record|]);
    });
  };
  let server = createServer((req, res) => switch (url(req)) {
  | "/retry/readyz" =>
    incr(probes);
    writeHead(res, 503, {"Content-Type": "text/plain"});
    finish(res, "retry");
  | "/stats" =>
    let stats = StoreJson.Object.make(dict => {
      StoreJson.Object.setInt(dict, "upgrades", upgrades^);
      StoreJson.Object.setInt(dict, "active", Hashtbl.length(sockets));
      StoreJson.Object.setInt(dict, "commits", Hashtbl.length(committed));
      StoreJson.Object.setInt(dict, "openings", openings^);
      StoreJson.Object.setInt(dict, "probes", probes^);
      StoreJson.Object.setJson(dict, "frames", array_to_json(x => x, frames^));
    });
    finish(res, StoreJson.stringify(x => x, stats));
  | "/send" =>
    let body = ref("");
    onData(req, "data", chunk => body := body^ ++ toString(chunk));
    onEnd(req, "end", () => {
      let json = StoreJson.parse(body^);
      let id = StoreJson.requiredField(~json, ~fieldName="id", ~decode=int_of_json);
      switch (Hashtbl.find_opt(sockets, id), StoreJson.field(json, "frame")) {
      | (Some(peer), Some(frame)) => send(peer, string_of_json(frame))
      | (Some(peer), None) =>
        switch (Option.bind(StoreJson.field(json, "code"), StoreJson.tryDecode(int_of_json))) {
        /* No peer can send this one. It is what a page sees if the network fails. */
        | Some(1006) => terminate(peer)
        | Some(code) => closeWith(peer, code)
        | None => close(peer)
        }
      | (None, _) => ()
      };
      finish(res, "ok");
    });
  | _ =>
    writeHead(res, 200, {"Content-Type": "text/html"});
    finish(res, "<!doctype html><body></body>");
  });
  let ws = wsServer({"noServer": true});
  onUpgrade(server, "upgrade", (request, socket, head) =>
    if (url(request) == "/stall/_events") {
      incr(openings);
      stalled := (stalled^)->Js.Array.concat(~other=[|socket|]);
    } else {
      upgrade(ws, request, socket, head, accept);
    }
  );
  let cleanup = () => {
    Hashtbl.iter((_, peer) => close(peer), sockets);
    (stalled^)->Js.Array.forEach(~f=destroy);
    stop(server);
  };
  Js.Promise.make((~resolve, ~reject as _) =>
    listen(server, 8096, "127.0.0.1", () => resolve(. cleanup))
  );
};
