open Lwt.Syntax;

let getServerState =
    (_context: UniversalRouterDream.serverContext(unit)) => {
  Lwt.return(UniversalRouterDream.State());
};

let render = (~resync, ~context, ~serverState: unit, ()) => {
  let UniversalRouterDream.{basePath, pathname: serverPathname, search: serverSearch} = context;
  let app =
    <UniversalRouter
      router=Routes.router
      state=serverState
      basePath
      serverPathname
      serverSearch
    />;
  let document = Routes.router.document;
  let transport = resync ? "resync" : "bridge";
  let head = Some(<meta name="poker-transport" content=transport />);
  UniversalRouter.renderDocument(
    ~router={...Routes.router, document: {...document, head}},
    ~children=app,
    ~basePath,
    ~pathname=serverPathname,
    ~search=serverSearch,
    ~serializedState="null",
    ~state=serverState,
    (),
  );
};

let app = (~resync, ()) =>
  UniversalRouterDream.app(~router=Routes.router, ~getServerState, ~render=render(~resync), ());
