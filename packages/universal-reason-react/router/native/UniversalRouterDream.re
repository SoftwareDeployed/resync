open Lwt.Syntax;

let requestPath = request => Dream.target(request) |> Dream.split_target |> fst;

let requestSearch = request => Dream.target(request) |> Dream.split_target |> snd;

let requestSearchParams = request => requestSearch(request) |> UniversalRouter.SearchParams.parse;

type serverContext('state) = {
  request: Dream.request,
  basePath: string,
  pathname: string,
  search: string,
  searchParams: UniversalRouter.SearchParams.t,
  params: UniversalRouter.Params.t,
  matchResult: UniversalRouter.matchResult('state),
};

type serverStateResult('state) =
  | State('state)
  | NotFound
  | Redirect({location: string, permanent: bool});

type resolvedServerState('state) = {
   context: serverContext('state),
  state: 'state,
};

type loadedServerState('state) =
  | ReadyState(resolvedServerState('state))
  | ServerNotFound
  | ServerRedirect({location: string, permanent: bool});

type app('state) = {
   router: UniversalRouter.t('state),
   getServerState: serverContext('state) => Lwt.t(serverStateResult('state)),
   render: (~context: serverContext('state), ~serverState: 'state, unit) => React.element,
   withRenderContext:
     (resolvedServerState('state), unit => Lwt.t(unit)) => Lwt.t(unit),
  };

let app = (~router, ~getServerState, ~render, ~withRenderContext=?, ()) => {
  let withRenderContext =
    switch (withRenderContext) {
    | Some(withRenderContext) => withRenderContext
    | None => (_resolvedServerState, f) => f()
    };
  {
    router,
    getServerState,
    render,
    withRenderContext,
  };
};

let resolvedContext = resolvedServerState => resolvedServerState.context;
let resolvedState = resolvedServerState => resolvedServerState.state;

let streamReactApp = (responseStream, reactElement) => {
  let* () = Dream.write(responseStream, "<!DOCTYPE html>");
  let* (stream, _abort) = ReactDOM.renderToStream(reactElement);
  let* () =
    Lwt_stream.iter_s(
      chunk => {
        let* () = Dream.write(responseStream, chunk);
        Dream.flush(responseStream);
      },
      stream,
    );
  Lwt.return(());
};

/* What a compiled page route knows once Dream has selected it: the page, as
   its registration, and where the routes are mounted. Dream does not rewrite
   the target of a request it routes through Dream.scope, so the mount is the
   request path without the segments the pattern matched.

   The route attaches a fresh selection to the request Dream routed, before
   its middleware runs. The selection counts while a page handler of that
   dispatch is running, which happens once every middleware has passed that
   request on, and never after the dispatch has settled. Passing one request
   through two dispatches at the same time is not supported. */
type selection = {
  registration: UniversalRouter.registration,
  mount: string,
  /* Page handlers of this dispatch that are running. */
  mutable serving: int,
  /* The dispatch has settled. */
  mutable finished: bool,
};

let selectedRoute: Dream.field(selection) =
  Dream.new_field(~name="resync.router.selection", ());

let confirmedSelection = request =>
  switch (Dream.field(request, selectedRoute)) {
  | Some(selection) when selection.serving > 0 && !selection.finished => Some(selection)
  | _ => None
  };

let mountOf = (~pattern, request) => {
  let segments = requestPath(request) |> UniversalRouter.segmentsOfPath;
  let rec take = (count, segments) =>
    switch (segments) {
    | [segment, ...rest] when count > 0 => [segment, ...take(count - 1, rest)]
    | _ => []
    };
  let matched = List.length(UniversalRouter.routeSegments(pattern));
  UniversalRouter.pathOfSegments(take(List.length(segments) - matched, segments));
};

let matchRequest = (~router, ~basePath, request) =>
  UniversalRouter.matchMountedPath(
    ~router,
    ~basePath,
    ~pathname=requestPath(request),
    ~searchParams=requestSearchParams(request),
    (),
  );

/* A page with middleware, its own or a group's, is served only through the
   compiled route Dream selected for it, at its mount. The handler matches again and may find
   another page, or the same one under another base path; what the middleware
   decided does not cover those. */
let mayServe = (~router: UniversalRouter.t('state), ~basePath, request,
    matchResult: UniversalRouter.matchResult('state)) => {
  let declared =
    matchResult.routes
    |> List.concat_map((route: UniversalRouter.routeConfig('state)) => route.middleware);
  let pattern =
    matchResult.routes
    |> List.concat_map((route: UniversalRouter.routeConfig('state)) =>
         UniversalRouter.routeSegments(route.path))
    |> UniversalRouter.pathOfSegments;
  let mount = UniversalRouter.normalizeBasePath(basePath);
  switch (declared, confirmedSelection(request)) {
  | ([], _) => true
  | (_, Some(selection)) =>
    /* The very registration of this router, not one with an equal pattern. */
    selection.mount == mount
    && selection.registration.pattern == pattern
    && List.exists((r: UniversalRouter.registration) => r === selection.registration,
         router.registrations)
  | (_, None) =>
    /* Matched at the root, but not through its compiled route. */
    if (mount == "/") {
      Dream.warning(log =>
        log(
          ~request,
          "Not serving %s: its middleware (%s) runs only on the route that UniversalRouterDream.routes or mount compiles for it.",
          pattern,
          String.concat(", ", declared),
        )
      );
    };
    false;
  };
};

let loadServerState = (~router, ~basePath, ~request, ~getServerState) => {
  let search = requestSearch(request);
  let searchParams = requestSearchParams(request);

  switch (matchRequest(~router, ~basePath, request)) {
  | None => Lwt.return(ServerNotFound)
  | Some(matchResult) when !mayServe(~router, ~basePath, request, matchResult) =>
    Lwt.return(ServerNotFound)
  | Some(matchResult) =>
    let context = {
      request,
      basePath,
      pathname: matchResult.pathname,
      search,
      searchParams,
      params: matchResult.params,
      matchResult,
    };

    let* result = getServerState(context);
    switch (result) {
    | State(state) => Lwt.return(ReadyState({context, state}))
    | NotFound => Lwt.return(ServerNotFound)
    | Redirect({location, permanent}) =>
      Lwt.return(ServerRedirect({location, permanent}))
    };
  };
};

let renderDocument = (~router, ~basePath, ~serializedState="", ~serializedQueries="", ~state=?, ~children, request) => {
  switch (matchRequest(~router, ~basePath, request)) {
  | Some(matchResult) =>
    UniversalRouter.renderDocument(
      ~router,
      ~children,
      ~basePath,
      ~pathname=matchResult.pathname,
      ~search=requestSearch(request),
      ~serializedState,
      ~serializedQueries,
      ~state,
      (),
    )
  | None =>
    UniversalRouter.renderDocument(
      ~router,
      ~children,
      ~basePath,
      ~pathname="/",
      ~search=requestSearch(request),
      ~serializedState,
      ~serializedQueries,
      ~state,
      (),
    )
  };
};

let renderResolved = (~app, resolvedServerState) =>
  app.render(
    ~context=resolvedContext(resolvedServerState),
    ~serverState=resolvedState(resolvedServerState),
    (),
  );

let respondResolved = (~app, resolvedServerState) =>
  Dream.stream(
    ~headers=[("Content-Type", "text/html")],
    (responseStream =>
      app.withRenderContext(
        resolvedServerState,
        () => streamReactApp(responseStream, renderResolved(~app, resolvedServerState)),
      )),
  );

let redirectResponse = (~request, ~location, ~permanent) => {
  let status = if (permanent) { `Moved_Permanently } else { `See_Other };
  Dream.redirect(~status=status, request, location);
};

let rec respondCandidateRoots = (~app, ~request, candidateRoots) =>
  switch (candidateRoots) {
  | [] => Dream.empty(`Not_Found)
  | [basePath, ...remainingRoots] => {
      let* serverState =
        loadServerState(
          ~router=app.router,
          ~basePath,
          ~request,
          ~getServerState=app.getServerState,
        );
      switch (serverState) {
      | ReadyState(resolvedServerState) => respondResolved(~app, resolvedServerState)
      | ServerRedirect({location, permanent}) =>
        redirectResponse(~request, ~location, ~permanent)
      | ServerNotFound =>
        respondCandidateRoots(~app, ~request, remainingRoots)
      };
    }
  };

let compileRoutes = (
  ~router: UniversalRouter.t('state),
  ~visibility,
  ~middleware,
  ~pageHandler: option(Dream.handler),
  bindings,
) => {
  let entries = router.registrations |> List.filter((r: UniversalRouter.registration) =>
    r.exposure == visibility && (r.target != None || pageHandler != None)
  );
  let required = List.filter_map((r: UniversalRouter.registration) => r.target, entries)
    |> List.sort_uniq(compare);
  if (List.length(bindings) != List.length(required)) {
    invalid_arg("UniversalRouterDream: expected one binding per endpoint");
  };
  entries |> List.map((r: UniversalRouter.registration) => {
    let (verb, serve) = switch (r.target) {
    | None =>
      let page = Option.get(pageHandler);
      let serve = request =>
        switch (Dream.field(request, selectedRoute)) {
        | Some(selection) when selection.registration === r && !selection.finished =>
          selection.serving = selection.serving + 1;
          Lwt.finalize(
            () => page(request),
            () => {
              selection.serving = selection.serving - 1;
              Lwt.return_unit;
            },
          );
        | _ => page(request)
        };
      (UniversalRouter.Endpoint.Get, serve);
    | Some(endpoint) =>
      let handler = switch (List.assoc_opt(endpoint, bindings)) {
      | Some(handler) => handler
      | None => invalid_arg("Missing handler for " ++ r.pattern)
      };
      let serve = switch (endpoint.kind) {
      | UniversalRouter.Endpoint.WebSocket =>
        request => switch (Dream.header(request, "Upgrade")) {
        | Some(value) when String.lowercase_ascii(value) == "websocket" => handler(request)
        | _ => Dream.respond(~code=426, ~headers=[("Upgrade", "websocket")], "")
        }
      | _ => handler
      };
      (endpoint.verb, serve);
    };
    let serve = List.fold_right((name, next) =>
      switch (List.assoc_opt(name, middleware)) {
      | Some(wrap) => wrap(next)
      | None => invalid_arg("Missing middleware: " ++ name)
      }, r.guards, serve);
    let serve = switch (r.target) {
    | None => request => {
        let mount = mountOf(~pattern=r.pattern, request);
        let selection = {registration: r, mount, serving: 0, finished: false};
        Dream.set_field(request, selectedRoute, selection);
        Lwt.finalize(
          () => serve(request),
          () => {
            selection.finished = true;
            Lwt.return_unit;
          },
        );
      }
    | Some(_) => serve
    };
    switch (verb) {
    | UniversalRouter.Endpoint.Get => Dream.get(r.pattern, serve)
    | UniversalRouter.Endpoint.Post => Dream.post(r.pattern, serve)
    | UniversalRouter.Endpoint.Put => Dream.put(r.pattern, serve)
    | UniversalRouter.Endpoint.Patch => Dream.patch(r.pattern, serve)
    | UniversalRouter.Endpoint.Delete => Dream.delete(r.pattern, serve)
    | UniversalRouter.Endpoint.Head => Dream.head(r.pattern, serve)
    };
  });
};

let endpointRoutes = (~router, ~visibility=UniversalRouter.Public, ~middleware=[], bindings) =>
  compileRoutes(~router, ~visibility, ~middleware, ~pageHandler=None, bindings);

let mount = (~router, ~page, ~middleware=[], bindings) =>
  compileRoutes(~router, ~visibility=UniversalRouter.Public, ~middleware,
    ~pageHandler=Some(page), bindings);

let handler = (~app, request) => {
  let requestPath = requestPath(request);
  let candidateRoots = UniversalRouter.candidateBasePaths(requestPath);
  respondCandidateRoots(~app, ~request, candidateRoots);
};

/* A registered page already matched where these routes are mounted. Resolve
   it there, and never retry another page under a different base path (and
   therefore different middleware). */
let routes = (~app, ~middleware=[], bindings) =>
  compileRoutes(
    ~router=app.router,
    ~visibility=UniversalRouter.Public,
    ~middleware,
    ~pageHandler=Some(request =>
      switch (confirmedSelection(request)) {
      | Some(selection) => respondCandidateRoots(~app, ~request, [selection.mount])
      /* Not the request Dream routed to this page, so the mount is unknown. */
      | None => Dream.empty(`Not_Found)
      }
    ),
    bindings,
  );

module Make = (App: UniversalRouter.APP) => {
  let app = (~getServerState, ~render, ~withRenderContext=?, ()) =>
    app(~router=App.router, ~getServerState, ~render, ~withRenderContext?, ());

  let document = (
    ~context: serverContext(App.state),
    ~state,
    ~serializedState=?,
    ~serializedQueries=?,
    ~afterMain=?,
    (),
  ) => {
    let {basePath, pathname, search, _} = context;
    UniversalRouter.renderDocument(
      ~router=App.router,
      ~children=
        <UniversalRouter
          router=App.router
          state
          basePath
          serverPathname=pathname
          serverSearch=search
        />,
      ~basePath,
      ~pathname,
      ~search,
      ~serializedState?,
      ~serializedQueries?,
      ~state,
      ~afterMain?,
      (),
    );
  };
};
