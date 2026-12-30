open RouteManifestGen;

generate(~app="todo", [
  provider(Health),
  provider(Assets),
  page("Home", "/", ()),
]);
