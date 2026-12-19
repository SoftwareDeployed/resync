/* Consume only public projections. Adding a demo requires its generated
   artifact, not a duplicate inventory of paths or handlers. */
let () = {
  let revision = Sys.argv[1];
  let manifests = Array.sub(Sys.argv, 2, Array.length(Sys.argv) - 2)
    |> Array.to_list |> List.map(Yojson.Safe.from_file);
  let project = manifest => {
    open Yojson.Safe.Util;
    let app = manifest |> member("app") |> to_string;
    if (member("version", manifest) != `Int(1)) {invalid_arg("Manifest version: " ++ app);};
    (app, member("routes", manifest));
  };
  Yojson.Safe.to_file("routes.json", `Assoc([
    ("version", `Int(1)), ("revision", `String(revision)),
    ("apps", `Assoc(List.map(project, manifests))),
  ]));
};
