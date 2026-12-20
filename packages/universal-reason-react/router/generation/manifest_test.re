open RouteManifestGen;

let rejects = nodes =>
  switch (compile(~app="test", nodes)) {
  | exception Invalid_argument(_) => ()
  | _ => failwith("Accepted invalid route")
  };

let () = {
  let home = page("Home", "/", ~component="HomePage", ());
  let save = http("Save", Post, "/:id", ~params=[("id", "ItemId")],
    ~handler="Items.save", ~sameOrigin=true, ());
  let build = () => compile(~app="test", [
    provider(Health), home, group(~path="/items", ~middleware=["guard"], [save]),
  ]);
  let out = build();
  assert(out == build());
  open Yojson.Safe.Util;
  let routes = Yojson.Safe.from_string(out.json) |> member("routes") |> to_list;
  assert(List.map(member("path"), routes) == [`String("/readyz"), `String("/"), `String("/items/:id")]);
  let last = List.nth(routes, 2);
  assert(member("method", last) == `String("POST"));
  assert(member("origin", last) == `String("required"));
  assert(member("handler", last) == `Null);
  assert(member("middleware", last) == `Null);
  ignore(compile(~app="test", [provider(Assets), page("Thread", "/:id",
    ~params=[("id", "ItemId")], ~component="Page", ())]));
  rejects([http("Files", Static, "/assets/**", ~handler="Files.serve", ()),
    page("Shadowed", "/assets", ~component="Page", ())]);
  let restricted = bind("Reset", Post, "/api/test/reset", ~testOnly=true, ());
  let mixed = compile(~app="test", [home, restricted]);
  assert(mixed.json == compile(~app="test", [home]).json);
  rejects([restricted, bind("PublicReset", Post, "/api/test/reset", ())]);
  rejects([home, home]);
  rejects([save, http("Other", Post, "/:key", ~params=[("key", "Id")], ~handler="X.run", ())]);
  rejects([page("Missing", "/:id", ~component="Page", ())]);
  rejects([http("Bad", Post, "/", ~handler="not a handler", ())]);
  rejects([provider(Health), page("Probe", "/readyz", ~component="Page", ())]);
};
