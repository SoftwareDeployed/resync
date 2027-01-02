open Lwt.Syntax;

let getServerState =
    (_context: UniversalRouterDream.serverContext(unit)) => {
  Lwt.return(UniversalRouterDream.State());
};

module Page = UniversalRouterDream.Make(Routes.App);

let render = (~context, ~serverState, ()) =>
  Page.document(~context, ~state=serverState, ~serializedState="null", ());

let app = Page.app(~getServerState, ~render, ());
