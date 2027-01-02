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

let app:
  (
    ~router: UniversalRouter.t('state),
    ~getServerState: serverContext('state) => Lwt.t(serverStateResult('state)),
    ~render: (~context: serverContext('state), ~serverState: 'state, unit) => React.element,
    ~withRenderContext: (resolvedServerState('state), unit => Lwt.t(unit)) => Lwt.t(unit)=?,
    unit,
  ) =>
  app('state);

let resolvedState: resolvedServerState('state) => 'state;

/* Resolve all bindings before serving. The resulting list can be scoped
   with Dream.scope, including middleware shared with SSR pages. */
let endpointRoutes:
  (~router: UniversalRouter.t('state), ~visibility: UniversalRouter.visibility=?,
   ~middleware: list((string, Dream.middleware))=?,
   list((UniversalRouter.Endpoint.t, Dream.handler))) => list(Dream.route);

/* Compile public pages and endpoints in declaration order. Inside a
   Dream.scope with a path, a page resolves relative to that path. */
let routes:
  (~app: app('state), ~middleware: list((string, Dream.middleware))=?,
   list((UniversalRouter.Endpoint.t, Dream.handler))) => list(Dream.route);

let mount:
  (~router: UniversalRouter.t('state), ~page: Dream.handler,
   ~middleware: list((string, Dream.middleware))=?,
   list((UniversalRouter.Endpoint.t, Dream.handler))) => list(Dream.route);

/* Render the page for a request, trying each prefix of its path as the base
   path. It runs no page middleware, and serves a page that declares or
   inherits middleware only while the compiled route Dream selected for that
   page is calling it, once the middleware has passed the request on. */
let handler: (~app: app('state), Dream.request) => Lwt.t(Dream.response);

/* The server side of an app that names its router with UniversalRouter.Make. */
module Make: (App: UniversalRouter.APP) => {
  /* [app] from above, with that router. */
  let app:
    (
      ~getServerState: serverContext(App.state) => Lwt.t(serverStateResult(App.state)),
      ~render: (~context: serverContext(App.state), ~serverState: App.state, unit) => React.element,
      ~withRenderContext: (resolvedServerState(App.state), unit => Lwt.t(unit)) => Lwt.t(unit)=?,
      unit,
    ) =>
    app(App.state);

  /* The whole document for a request, with the page in it. [afterMain] follows
     what the router's own document has there. */
  let document:
    (
      ~context: serverContext(App.state),
      ~state: App.state,
      ~serializedState: string=?,
      ~serializedQueries: string=?,
      ~afterMain: React.element=?,
      unit,
    ) =>
    React.element;
};
