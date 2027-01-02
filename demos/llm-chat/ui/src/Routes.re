module NotFoundPage = {
  let make = (~pathname as _, ()) =>
    <div> {React.string("404 - Page not found")} </div>;
};

module App = UniversalRouter.Make({
  type state = LlmChatStore.t;

  let router =
    UniversalRouter.create(
      ~document=UniversalRouter.document(
        ~title="LLM Chat",
        ~stylesheets=[|"/style.css"|],
        ~scripts=[|"/app.js"|],
        (),
      ),
      ~notFound=(module NotFoundPage),
      RouteTree.routes(),
    );
});
