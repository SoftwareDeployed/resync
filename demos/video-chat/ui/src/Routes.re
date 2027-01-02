module NotFoundPage = {
  let make = (~pathname as _, ()) =>
    <div> {React.string("404 - Page not found")} </div>;
};

[@melange_only]
module HomePageComponent = {
  let make = (~params as _, ~searchParams as _, ()) => <HomePage />;
};

/* Dream serves a shell. Media capture and room components are browser-only. */
[@native_only]
module HomePageComponent = {
  let make = (~params as _, ~searchParams as _, ()) => React.null;
};
[@native_only]
module RoomPage = HomePageComponent;

[@native_only]
type state = unit;
[@melange_only]
type state = VideoChatStore.t;

module App = UniversalRouter.Make({
  type nonrec state = state;

  let router =
    UniversalRouter.create(
      ~document=UniversalRouter.document(
        ~title="Video Chat",
        ~stylesheets=[|"/style.css"|],
        ~scripts=[|"/app.js"|],
        (),
      ),
      ~notFound=(module NotFoundPage),
      RouteTree.routes(
        ~home=(~id, ~path, ~middleware) => UniversalRouter.route(
          ~id, ~path, ~middleware, ~page=(module HomePageComponent), [], (),
        ),
        ~room=(~id, ~path, ~middleware) => UniversalRouter.route(
          ~id, ~path, ~middleware, ~page=(module RoomPage), [], (),
        ),
        (),
      ),
    );
});
