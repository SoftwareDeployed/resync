open RouteManifestGen;

generate(~app="video-chat", [
  provider(Health),
  provider(Assets),
  provider(Realtime),
  page("Home", "/", ()),
  page("Room", "/room/:roomId", ~params=[("roomId", "Segment")], ()),
]);
