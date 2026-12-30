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
