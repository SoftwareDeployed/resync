/* Build-time only. Run a typed declaration as a Dune executable. Codecs
   and implementations are module references, never linked into the tool. */
module R = UniversalRouter;
type method_ = Get | Post | Put | Patch | Delete | Head | WebSocket | Static;
type provider = Health | Assets | Realtime | Session;
type target = Page(string) | Handler(method_, string) | Bound(method_, bool, bool);
type node =
  | Provider(provider)
  | Group(string, list(string), list(node))
  | Leaf(string, string, list((string, string)), target, bool);

let provider = p => Provider(p);
let group = (~path="", ~middleware=[], children) => Group(path, middleware, children);
let page = (name, path, ~params=[], ~component="", ()) =>
  Leaf(name, path, params, Page(component), false);
let http = (name, verb, path, ~params=[], ~handler, ~sameOrigin=false, ()) =>
  Leaf(name, path, params, Handler(verb, handler), sameOrigin);

/* Late-bound handlers capture server resources (e.g. a poker store).
   Test endpoints participate in validation but never in the public JSON. */
let bind = (name, verb, path, ~params=[], ~testOnly=false, ~refresh=false, ()) =>
  Leaf(name, path, params, Bound(verb, testOnly, refresh), false);

let constructor = fun
  | Get => "get" | Post => "post" | Put => "put" | Patch => "patch"
  | Delete => "delete" | Head => "head" | WebSocket => "websocket"
  | Static => "staticFiles";

let identifier = (~upper, value) => {
  let first = upper ? (c => c >= 'A' && c <= 'Z') : (c => c >= 'a' && c <= 'z');
  if (value == "" || !first(value.[0]) ||
      !String.for_all(c => R.SearchParams.isAlphaNumeric(c) || c == '_', value)) {
    invalid_arg("Invalid route identifier: " ++ value);
  };
};

let checkParams = (path, params) => {
  let names = R.routeSegments(path) |> List.filter_map(s =>
    R.parameter(s) ? Some(String.sub(s, 1, String.length(s) - 1)) : None
  );
  if (names != List.map(fst, params)) {
    invalid_arg("Declare each parameter codec in path order: " ++ path);
  };
  List.iter(((key, codec)) => {
    identifier(~upper=false, key);
    identifier(~upper=true, codec);
  }, params);
};

let join = (items, f) => String.concat(", ", List.map(f, items));
let quote = s => Printf.sprintf("%S", s);
let handle = (impl, intf, name, path, verb, params) => {
  let args = join(params, ((key, _)) => "~" ++ key);
  let labels = params == [] ? "" : args ++ ", ";
  let types = join(params, ((key, codec)) =>
    "~" ++ key ++ ": " ++ (codec == "Segment" || codec == "Uuid" ? "string" : codec ++ ".t"));
  let signature = params == [] ? "unit" : "(" ++ types ++ ", unit)";
  let values = join(params, ((key, codec)) =>
    switch (codec) {
    | "Segment" => Printf.sprintf("(%S, segment(%s))", key, key)
    | "Uuid" => Printf.sprintf("(%S, StoreChannel.isValidUuid(%s) ? %s : invalid_arg(\"Invalid UUID\"))", key, key, key)
    | _ => Printf.sprintf("(%S, segment(%s.toString(%s)))", key, codec, key)
    });
  Printf.bprintf(impl, "module %s = {\n  let endpoint = UniversalRouter.%s(%S);\n", name, constructor(verb), path);
  Printf.bprintf(intf, "module %s: {\n  let endpoint: UniversalRouter.Endpoint.t;\n", name);
  Printf.bprintf(impl, "  let path = (%s()) => UniversalRouter.buildPath(~patternSegments=UniversalRouter.routeSegments(endpoint.path), ~params=[%s], ());\n", labels, values);
  Printf.bprintf(impl, "  let href = (%s()) => UniversalRouter.publicPath(path(%s()));\n", labels, labels);
  Printf.bprintf(impl, "  let request = (%s()) => (UniversalRouter.Endpoint.methodName(endpoint), href(%s()));\n};\n", labels, labels);
  Printf.bprintf(intf, "  let path: %s => string;\n  let href: %s => string;\n  let request: %s => (string, string);\n};\n", signature, signature, signature);
};

type output = {handles: string, interface_: string, tree: string, registry: string, json: string};

let compile = (~app, nodes) => {
  let impl = Buffer.create(512);
  let intf = Buffer.create(512);
  let tree = Buffer.create(512);
  let registry = Buffer.create(512);
  let views = ref([]);
  let bound = ref([]);
  let hasSegment = ref(false);
  let routes = ref([]);
  let seen = ref([]);
  let add = (~testOnly=false, ~refresh=false, name, path, methodName, kind, params, sameOrigin) => {
    if (List.exists(((id, _, _)) => id == name, seen^)) {
      invalid_arg("Duplicate route name: " ++ name);
    };
    List.iter(((_, previous, verb)) => {
      if (verb == methodName && R.conflicts(previous, path)) {
        invalid_arg("Conflicting routes: " ++ previous ++ " and " ++ path);
      };
    }, seen^);
    seen := [(name, path, methodName), ...seen^];
    let capability = kind == "websocket" ? "socket" : refresh ? "refresh" : "http";
    let fields = [
      ("capability", `String(capability)),
      ("id", `String(name)), ("method", `String(methodName)),
      ("path", `String(path)), ("kind", `String(kind)),
      ("params", `Assoc(List.map(((k, v)) => (k, `String(v)), params))),
      ("origin", `String(sameOrigin ? "required" : "if-present")),
    ];
    if (!testOnly) {routes := [`Assoc(fields), ...routes^];};
  };
  let addEndpoint = (~testOnly=false, ~refresh=false, name, path, e: R.Endpoint.t, params, sameOrigin) => {
    let kind = switch (e.kind) {
    | Http => "http" | WebSocket => "websocket" | Static => "static"
    };
    add(~testOnly, ~refresh, name, path, R.Endpoint.methodName(e), kind, params, sameOrigin);
  };
  let rec visit = (prefix, guards, node) => {
    let middleware = "~middleware=[" ++ join(guards, quote) ++ "]";
    let absolute = path => path == "/" ? (prefix == "" ? "/" : prefix) : prefix ++ path;
    switch (node) {
    | Group(path, local, children) =>
      if (path != "") {R.validatePattern(path);};
      if (path == "/") {invalid_arg("Use an empty path for a root group");};
      List.iter(visit(path == "" ? prefix : absolute(path), List.append(guards, local)), children)
    | Provider(p) =>
      /* The edge refuses a parameter without a codec, and a provider has no
         way to name one. */
      if (List.exists(R.parameter, R.routeSegments(prefix))) {
        invalid_arg("A provider needs a path without parameters: " ++ prefix);
      };
      let (providerName, fragment) = switch (p) {
      | Health => ("Health", R.Health.routes())
      | Assets => ("Assets", R.Assets.routes())
      | Realtime => ("Realtime", R.Realtime.routes())
      | Session => ("Session", R.Session.routes())
      };
      let router: R.t(unit) = R.create([R.mount(~path=prefix, fragment)]);
      List.iter((r: R.registration) => {
        if (r.exposure == Public) {
          let e = Option.get(r.target);
          let sameOrigin = p == Session && e.verb != Get;
          addEndpoint(providerName ++ ":" ++ r.pattern, r.pattern, e, [], sameOrigin);
        };
      }, router.registrations);
      Printf.bprintf(tree, "  UniversalRouter.mount(~path=%S, %s, UniversalRouter.%s.routes()),\n", prefix, middleware, providerName);
    | Leaf(name, suffix, params, target, sameOrigin) =>
      identifier(~upper=true, name);
      if (!String.starts_with(suffix, ~prefix="/")) {invalid_arg(suffix);};
      let path = absolute(suffix);
      let verb = switch (target) { | Page(_) => Get | Handler(verb, _) | Bound(verb, _, _) => verb };
      R.validatePattern(~staticFiles=verb == Static, path);
      checkParams(path, params);
      if (List.exists(((_, codec)) => codec != "Uuid", params) && !hasSegment^) {
        Buffer.add_string(impl, "let segment = value => UniversalRouter.validSegment(value) ? value : invalid_arg(\"Invalid encoded route parameter\");\n");
        hasSegment := true;
      };
      handle(impl, intf, name, path, verb, params);
      switch (target) {
      | Page(component) =>
        add(name, path, "GET", "page", params, false);
        let id = String.uncapitalize_ascii(name);
        if (component == "") {
          views := ["~" ++ id, ...views^];
          Printf.bprintf(tree, "  %s(~id=%S, ~path=RouteHandles.%s.endpoint.path, %s),\n", id, id, name, middleware);
        } else {
          identifier(~upper=true, component);
          Printf.bprintf(tree, "  UniversalRouter.route(~id=%S, ~path=RouteHandles.%s.endpoint.path, %s, ~page=(module %s), [], ()),\n", id, name, middleware, component);
        };
      | Handler(_) | Bound(_) =>
        let endpoint = switch (verb) {
        | Get => R.get(path) | Post => R.post(path) | Put => R.put(path)
        | Patch => R.patch(path) | Delete => R.delete(path) | Head => R.head(path)
        | WebSocket => R.websocket(path) | Static => R.staticFiles(path)
        };
        let (testOnly, refresh) = switch (target) {
        | Bound(_, hidden, invalidate) => (hidden, invalidate)
        | _ => (false, false)
        };
        addEndpoint(~testOnly, ~refresh, name, path, endpoint, params, sameOrigin);
        Printf.bprintf(tree, "  UniversalRouter.resource(%s, %sRouteHandles.%s.endpoint),\n", middleware,
          testOnly ? "~visibility=UniversalRouter.TestOnly, " : "", name);
        switch (target) {
        | Bound(_, false, _) =>
          let label = String.uncapitalize_ascii(name);
          bound := ["~" ++ label, ...bound^];
          Printf.bprintf(registry, "  (RouteHandles.%s.endpoint, %s),\n", name, label);
        | Handler(_, handler) =>
          switch (String.split_on_char('.', handler)) {
          | [owner, fn] => identifier(~upper=true, owner); identifier(~upper=false, fn)
          | _ => invalid_arg("Expected Module.handler")
          };
          Printf.bprintf(registry, "  (RouteHandles.%s.endpoint, request => ", name);
          List.iter(((key, codec)) => {
            let raw = Printf.sprintf("Dream.param(request, %S)", key);
            let parsed = switch (codec) {
            | "Segment" => Printf.sprintf("UniversalRouter.validSegment(%s) ? Some(%s) : None", raw, raw)
            | "Uuid" => Printf.sprintf("StoreChannel.isValidUuid(%s) ? Some(%s) : None", raw, raw)
            | _ => codec ++ ".parse(" ++ raw ++ ")"
            };
            Printf.bprintf(registry, "switch (%s) { | None => Dream.empty(`Not_Found) | Some(%s) => ", parsed, key);
          }, params);
          Printf.bprintf(registry, "%s(%srequest)%s),\n", handler,
            String.concat("", List.map(((key, _)) => "~" ++ key ++ ", ", params)),
            String.make(List.length(params), '}'));
        | _ => ()
        };
      };
    };
  };
  List.iter(visit("", []), nodes);
  let json: Yojson.Safe.t = `Assoc([
    ("version", `Int(1)), ("app", `String(app)), ("routes", `List(List.rev(routes^))),
  ]);
  {
    handles: Buffer.contents(impl),
    interface_: Buffer.contents(intf),
    tree: "let routes = (" ++ String.concat(", ", List.rev(["()", ...views^])) ++ ") => [\n" ++ Buffer.contents(tree) ++ "];\n",
    registry: "let bindings = (" ++ String.concat(", ", List.rev(["()", ...bound^])) ++ ") => [\n" ++ Buffer.contents(registry) ++ "];\n",
    json: Yojson.Safe.pretty_to_string(json) ++ "\n",
  };
};

let generate = (~app, nodes) => {
  let out = compile(~app, nodes);
  List.iter(((file, content)) =>
    Out_channel.with_open_text(file, channel => output_string(channel, content)), [
      ("RouteHandles.re", out.handles), ("RouteHandles.rei", out.interface_),
      ("RouteTree.re", out.tree), ("RoutesRegistry.re", out.registry),
      ("routes.json", out.json),
    ]);
};
