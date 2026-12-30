open RouteManifestGen;

generate(~app="poker", [
  provider(Health),
  provider(Realtime),
  provider(Assets),
  bind("Status", Get, "/api/poker/jev/status", ()),
  page("Home", "/", ()),
]);
