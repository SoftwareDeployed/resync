/* Writes the icons of lucide-react as components. With --check, it only says whether
   they are up to date. It runs in the folder of this package. */
let target = "js/LucideGeneratedIcons.re";
let folder = "../../../node_modules/lucide-react/dist/esm/icons/";

/* A tag with its attributes. One of them is the key for React. */
type part = (string, Js.Dict.t(string));
type data = {node: array(part)};
type icon;
/* A file that only gives an icon another name has no data. */
[@mel.get] external dataOf: icon => option(data) = "__iconData";
external load: string => Js.Promise.t(icon) = "import";

[@mel.module "node:url"] external toUrl: string => {. "href": string} = "pathToFileURL";
[@mel.module "node:fs"] external list: string => array(string) = "readdirSync";
[@mel.module "node:fs"] external read: (string, string) => string = "readFileSync";
[@mel.module "node:fs"] external write: (string, string) => unit = "writeFileSync";
[@mel.scope "process"] external arguments: array(string) = "argv";
[@mel.scope "process"] external exit: int => unit = "exit";

let quoted = text => Js.Json.stringify(Js.Json.string(text));
let joined = texts => Js.Array.join(~sep="", texts);

/* What LucideIconTypes has. */
let tags = [|"circle", "ellipse", "line", "path", "polygon", "polyline", "rect"|];
let attributes = [|
  "cx", "cy", "d", "fill", "height", "points", "r", "rx", "ry", "width", "x", "x1",
  "x2", "y", "y1", "y2",
|];
let typed = (known, name) =>
  known->Js.Array.includes(~value=name)
    ? "LucideIconTypes." ++ String.capitalize_ascii(name)
    : Js.Exn.raiseError("LucideIconTypes has no " ++ name);

let partText = ((tag, values), i) => {
  let key =
    Js.Dict.get(values, "key")
    ->Option.value(~default=tag ++ "-" ++ string_of_int(i));
  let lines =
    Js.Dict.entries(values)
    ->Js.Array.filter(~f=((name, _)) => name != "key")
    ->Js.Array.map(~f=((name, value)) =>
        "        " ++ typed(attributes, name) ++ "(" ++ quoted(value) ++ "),\n"
      );
  {|    {
      key: |} ++ quoted(key) ++ {|,
      tag: |} ++ typed(tags, tag) ++ {|,
      attrs: [|
|} ++ joined(lines) ++ {|      |],
    },
|};
};

/* a-arrow-down becomes IconAArrowDown. */
let moduleName = name =>
  "Icon"
  ++ joined(
       Js.String.split(~sep="-", name)->Js.Array.map(~f=String.capitalize_ascii),
     );

let iconText = ((name, parts)) =>
  "module " ++ moduleName(name) ++ {| = {
  let iconNode: LucideIconTypes.iconNode = [|
|} ++ joined(parts->Js.Array.mapi(~f=partText)) ++ {|  |];

  [@react.component]
  let make = (
    ~absoluteStrokeWidth=?,
    ~ariaLabel=?,
    ~className=?,
    ~color=?,
    ~size=?,
    ~strokeWidth=?,
    ~title=?,
  ) =>
    LucideIconRenderer.render(
      ~name=|} ++ quoted(name) ++ {|,
      ~absoluteStrokeWidth?,
      ~ariaLabel?,
      ~className?,
      ~color?,
      ~size?,
      ~strokeWidth?,
      ~title?,
      iconNode,
    );
};
|};

let names =
  list(folder)
  ->Js.Array.filter(~f=file => Js.String.endsWith(~suffix=".mjs", file))
  ->Js.Array.map(~f=file => Js.String.slice(~start=0, ~end_=-4, file))
  ->Js.Array.sortInPlace;

let finish = files => {
  let icons =
    files
    ->Js.Array.mapi(~f=(file, i) => (names[i], dataOf(file)))
    ->Belt.Array.keepMap(((name, data)) => Option.map(({node}) => (name, node), data));
  if (Array.length(icons) == 0) {
    Js.Exn.raiseError("No file has data, so lucide-react has changed");
  };
  let modules = icons->Js.Array.map(~f=((name, _)) => moduleName(name));
  modules->Js.Array.forEachi(~f=(name, i) =>
    if (Js.Array.indexOf(~value=name, modules) != i) {
      Js.Exn.raiseError("Two icons become " ++ name);
    }
  );
  let text = Js.Array.join(~sep="\n", icons->Js.Array.map(~f=iconText));
  if (!(arguments->Js.Array.includes(~value="--check"))) {
    write(target, text);
  } else if (read(target, "utf8") != text) {
    Js.Console.error(target ++ " is out of date. Run pnpm run generate.");
    exit(1);
  };
  Js.Promise.resolve();
};

names->Js.Array.map(~f=name => load(toUrl(folder ++ name ++ ".mjs")##href))
|> Js.Promise.all
|> Js.Promise.then_(finish)
|> ignore;
