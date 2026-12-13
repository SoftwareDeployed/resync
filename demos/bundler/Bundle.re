/* Dune supplies the Melange entry point, the SSR manifest and the build mode.
   Keep the Tailwind integration here: esbuild's CLI cannot load plugins. */
type plugin;
type options = {
  entryPoints: array(string),
  inject: array(string),
  outdir: string,
  bundle: bool,
  platform: string,
  format: string,
  publicPath: string,
  loader: Js.Dict.t(string),
  plugins: array(plugin),
  treeShaking: bool,
  minify: bool,
  define: Js.Dict.t(string),
};

[@mel.module "esbuild"] external build: options => Js.Promise.t(unit) = "build";
[@mel.module "esbuild-plugin-tailwindcss"] external tailwind: unit => plugin = "tailwindPlugin";
[@mel.scope "process"] external argv: array(string) = "argv";
[@mel.scope "process"] external exit: int => unit = "exit";

let () = {
  let entry = argv[2];
  let env = argv[3];
  let dev = env == "development";
  let plugins =
    switch (argv[4]) {
    | "tailwind" => [|tailwind()|]
    | "css" => [||]
    | _ => Js.Exn.raiseError("Expected tailwind or css")
    };
  build({
    entryPoints: [|entry|],
    inject: [|"./bootstrap.js"|],
    outdir: ".",
    bundle: true,
    platform: "browser",
    format: "esm",
    publicPath: "/static/",
    loader: Js.Dict.fromArray([|
      (".woff", "dataurl"), (".woff2", "dataurl"), (".ttf", "dataurl"),
      (".eot", "dataurl"), (".svg", "file"),
    |]),
    plugins,
    treeShaking: !dev,
    minify: !dev,
    define: Js.Dict.fromArray([|
      ("process.env.NODE_ENV", Js.Json.stringify(Js.Json.string(env))),
      ("__DEV__", string_of_bool(dev)),
    |]),
  })
  |> Js.Promise.catch(error => {
       Js.log(error);
       exit(1);
       Js.Promise.resolve();
     })
  |> ignore;
};
