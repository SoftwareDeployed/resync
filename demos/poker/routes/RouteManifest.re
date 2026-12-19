open RouteManifestGen;

generate(~app="poker", [
  provider(Health),
  provider(Assets),
  bind("Status", Get, "/api/poker/jev/status", ()),
  bind("Stream", WebSocket, "/api/poker/stream", ()),
  page("Home", "/", ()),
]);
