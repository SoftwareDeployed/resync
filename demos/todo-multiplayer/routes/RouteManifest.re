open RouteManifestGen;

generate(~app="todo-multiplayer", [
  provider(Health),
  provider(Assets),
  provider(Realtime),
  page("Home", "/", ()),
  page("List", "/:listId", ~params=[("listId", "Uuid")], ()),
]);
