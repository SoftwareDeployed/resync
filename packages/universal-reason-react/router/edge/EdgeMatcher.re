/* The deployment adapter supplies validated, public manifest entries.
   No React runtime, server handlers or credentials in this bundle. */
type entry = {
  path: string,
  kind: string,
  params: Js.Dict.t(string),
  [@mel.as "method"] verb: string,
};

let segments = path =>
  path == "/" ? [] : String.split_on_char('/', String.sub(path, 1, String.length(path) - 1));

let alnum = fun
  | 'a' .. 'z' | 'A' .. 'Z' | '0' .. '9' => true
  | _ => false;
let safe = value =>
  String.exists(c => c != '.', value) &&
  String.for_all(c => alnum(c) || String.contains("-_.~", c), value);

let uuid = value => {
  let rec check = i =>
    i == 36 ||
    (switch (i) {
     | 8 | 13 | 18 | 23 => value.[i] == '-'
     | _ => switch (value.[i]) {
       | 'a' .. 'f' | 'A' .. 'F' | '0' .. '9' => true
       | _ => false
       }
     }) && check(i + 1);
  String.length(value) == 36 && check(0);
};

let accepts = (params, (key, value)) =>
  switch (Js.Dict.get(params, key)) {
  | Some("ThreadId" | "Uuid") => uuid(value)
  | Some("SnapshotToken") => String.length(value) == 43 &&
      String.for_all(c => alnum(c) || c == '-' || c == '_', value)
  | Some("Segment") => safe(value)
  | _ => false
  };

let matches = (route, parts) => {
  let pattern = segments(route.path);
  let (prefix, wildcard) = switch (List.rev(pattern)) {
  | ["**", ...rest] when route.kind == "static" => (List.rev(rest), true)
  | _ => (pattern, false)
  };
  switch (RoutePattern.matchPattern(prefix, parts)) {
  | Some((remaining, params)) =>
    (wildcard ? remaining != [] : remaining == []) && List.for_all(accepts(route.params), params)
  | None => false
  };
};

/* Return a manifest index, or a negative HTTP status. */
let lookup = (routes: array(entry), verb, path) => {
  let parts = segments(path);
  let rec loop = (i, error) =>
    if (i == Array.length(routes)) {
      error;
    } else if (!matches(routes[i], parts)) {
      loop(i + 1, error);
    } else if (routes[i].verb == verb) {
      i;
    } else {
      loop(i + 1, -405);
    };
  String.starts_with(path, ~prefix="/") && List.for_all(safe, parts) ? loop(0, -404) : -404;
};
