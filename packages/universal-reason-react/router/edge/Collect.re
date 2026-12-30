/* Bridge for demos whose native handlers have not yet moved to generated
   registries. Keep this inventory out of the deployment adapter. */
open RouteManifestGen;

let home = page("Home", "/", ~component="HomePage", ());
let legacy = (app, resources) => {
  let nodes = [provider(Health), provider(Assets), home, ...resources];
  let out = compile(~app, nodes);
  Yojson.Safe.from_string(out.json);
};

let events = provider(Realtime);
let () = {
  let chat = Yojson.Safe.from_file(Sys.argv[1]);
  let revision = Sys.argv[2];
  let manifests = [
    chat,
    legacy("poker", [
      http("Status", Get, "/api/poker/jev/status", ~handler="Poker.status", ()),
      http("Stream", WebSocket, "/api/poker/stream", ~handler="Poker.stream", ()),
    ]),
    legacy("todo", []),
    legacy("todo-multiplayer", [
      events,
      page("List", "/:listId", ~params=[("listId", "Uuid")], ~component="ListPage", ()),
    ]),
    legacy("video-chat", [
      events,
      page("Room", "/room/:roomId", ~params=[("roomId", "Segment")], ~component="RoomPage", ()),
    ]),
    legacy("ecommerce", [
      events,
      page("Item", "/item/:id", ~params=[("id", "Segment")], ~component="ItemPage", ()),
      page("Cart", "/cart", ~component="CartPage", ()),
      page("Order", "/order/:id", ~params=[("id", "Uuid")], ~component="OrderPage", ()),
      http("Checkout", Post, "/api/checkout", ~handler="Shop.checkout", ()),
    ]),
  ];
  let project = manifest => {
    open Yojson.Safe.Util;
    let app = manifest |> member("app") |> to_string;
    if (member("version", manifest) != `Int(1)) {invalid_arg("Manifest version: " ++ app);};
    let annotate = entry => {
      let capability = switch (app, member("id", entry), member("kind", entry)) {
      | ("ecommerce", `String("Checkout"), _) => "refresh"
      | (_, _, `String("websocket")) => "socket"
      | _ => "http"
      };
      `Assoc([("capability", `String(capability)), ...to_assoc(entry)]);
    };
    (app, `List(manifest |> member("routes") |> to_list |> List.map(annotate)));
  };
  Yojson.Safe.to_file("routes.json", `Assoc([
    ("version", `Int(1)), ("revision", `String(revision)),
    ("apps", `Assoc(List.map(project, manifests))),
  ]));
};
