/* A real loopback upgrade, not a Playwright WebSocket route. The test can
   inspect the traffic or inject delayed/malformed responses over HTTP. */
open Lwt.Syntax;

let upgrades = ref(0);
let probes = ref(0);
let openings = ref(0);
let frames = ref([]);
let sockets = Hashtbl.create(4);

let accept = socket => {
  incr(upgrades);
  let id = upgrades^;
  Hashtbl.add(sockets, id, socket);
  let rec read = () => {
    let* message = Dream.receive(socket);
    switch (message) {
    | None => Lwt.return_unit
    | Some(frame) =>
      frames := [`Assoc([("id", `Int(id)), ("frame", Yojson.Safe.from_string(frame))]), ...frames^];
      read();
    };
  };
  Lwt.finalize(read, () => {
    Hashtbl.remove(sockets, id);
    Lwt.return_unit;
  });
};

let () = Dream.run(~interface="127.0.0.1", ~port=8096, ~greeting=false, req =>
  switch (Dream.target(req)) {
  | "/_events" => Dream.websocket(accept)
  | "/stall/_events" =>
    incr(openings);
    let* () = Lwt_unix.sleep(30.);
    Dream.respond(~code=503, "")
  | "/retry/readyz" => incr(probes); Dream.respond(~code=503, "")
  | "/readyz" | "/stall/readyz" => Dream.respond("ok")
  | "/stats" => Dream.json(Yojson.Safe.to_string(`Assoc([
      ("upgrades", `Int(upgrades^)), ("active", `Int(Hashtbl.length(sockets))),
      ("probes", `Int(probes^)), ("openings", `Int(openings^)),
      ("frames", `List(List.rev(frames^))),
    ])))
  | "/send" when Dream.method(req) == `POST =>
    let* data = Dream.body(req);
    let json = Yojson.Safe.from_string(data);
    let socket = Hashtbl.find(sockets, Yojson.Safe.Util.(json |> member("id") |> to_int));
    let* () = switch (Yojson.Safe.Util.member("frame", json)) {
    | `String(frame) => Dream.send(socket, frame)
    | _ => Dream.close_websocket(socket)
    };
    Dream.respond("ok")
  | _ => Dream.html("<!doctype html><body></body>")
  }
);
