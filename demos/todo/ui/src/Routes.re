module HomePageWrapper = {
  let make = (~params as _, ~searchParams as _, ()) => {
    <HomePage />;
  };
};

module NotFoundPage = {
  let make = (~pathname as _, ()) => {
    <div> {React.string("404 - Page not found")} </div>;
  };
};

module App = UniversalRouter.Make({
  type state = TodoStore.t;

  let router =
    UniversalRouter.create(
      ~document=
        UniversalRouter.document(
          ~title="Todo App",
          ~stylesheets=[|"/style.css"|],
          ~scripts=[|"/app.js"|],
          (),
        ),
      ~notFound=(module NotFoundPage),
      RouteTree.routes(
        ~home=(~id, ~path, ~middleware) => UniversalRouter.route(
          ~id, ~path, ~middleware, ~page=(module HomePageWrapper), [], (),
        ),
        (),
      ),
    );
});
