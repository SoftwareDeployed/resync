/* Stops the build at text that the browser would garble. Melange writes a plain
   string byte by byte, so a character outside ASCII turns into several others.
   In {js|...|js} it stays as it is. */
[@mel.scope "process"] external argv: array(string) = "argv";
[@mel.scope "process"] external exit: int => unit = "exit";
[@mel.module "node:fs"]
external readdir: (string, {. "recursive": bool}) => array(string) = "readdirSync";
[@mel.module "node:fs"] external readFile: (string, string) => string = "readFileSync";

/* Such a character as Melange writes it: the two to four bytes of its UTF-8. This
   looks for them anywhere on a line. Only a parser could tell where a string begins,
   because a quote can also be part of a regular expression. */
let character = {|\\x(?:[cd][0-9a-f]|e[0-9a-f]\\x[89ab][0-9a-f]|f[0-7](?:\\x[89ab][0-9a-f]){2})\\x[89ab][0-9a-f]|};
let garbled = Js.Re.fromString(character);
let characters = Js.Re.fromStringWithFlags(character, ~flags="g");
let prefix = Js.Re.fromStringWithFlags({|\\x|}, ~flags="g");

/* The line as it was meant. */
let readable = line =>
  line->Js.String.unsafeReplaceBy0(~regexp=characters, ~f=(bytes, _, _) =>
    switch (
      Js.Global.decodeURIComponent(
        bytes->Js.String.replaceByRe(~regexp=prefix, ~replacement="%"),
      )
    ) {
    | text => text
    | exception _ => bytes
    }
  );

let () = {
  let app = argv[2];
  let found =
    readdir(app, {"recursive": true})
    ->Js.Array.filter(~f=path => path->Js.String.endsWith(~suffix=".re.js"))
    ->Js.Array.map(~f=path => {
        let file = Js.String.slice(~start=0, ~end_=(-3), path);
        Js.String.split(~sep="\n", readFile(app ++ "/" ++ path, "utf8"))
        ->Js.Array.filter(~f=line => Js.Re.test(~str=line, garbled))
        ->Js.Array.map(~f=line => "  " ++ file ++ ": " ++ Js.String.trim(readable(line)));
      })
    ->Array.to_list
    ->Array.concat;
  if (Array.length(found) > 0) {
    Js.Console.error(
      "The browser would garble this text. Write it as {js|...|js}:\n"
      ++ Js.Array.join(~sep="\n", found),
    );
    exit(1);
  };
};
