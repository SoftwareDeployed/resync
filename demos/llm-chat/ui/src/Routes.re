module NotFoundPage = {
  let make = (~pathname as _, ()) =>
    <div> {React.string("404 - Page not found")} </div>;
};

let router: UniversalRouter.t(LlmChatStore.t) =
  UniversalRouter.create(
    ~document=UniversalRouter.document(
      ~title="LLM Chat",
      ~stylesheets=[|"/style.css"|],
      ~scripts=[|"/app.js"|],
      (),
    ),
    ~notFound=(module NotFoundPage),
    [
      UniversalRouter.mount(UniversalRouter.Health.routes()),
      UniversalRouter.group(~middleware=["visitor"], [
        UniversalRouter.mount(UniversalRouter.Assets.routes()),
        UniversalRouter.mount(UniversalRouter.Realtime.routes()),
        UniversalRouter.resource(SnapshotRoutes.create),
        UniversalRouter.resource(SnapshotRoutes.show),
        UniversalRouter.resource(SnapshotRoutes.fork),
      ], ()),
      UniversalRouter.index(
        ~id="chat",
        ~page=(module ChatPage),
        (),
      ),
      UniversalRouter.route(
        ~id="thread",
        ~path=":threadId",
        ~page=(module ChatPage),
        [],
        (),
      ),
    ],
  );
