open Lwt.Syntax;

let getServerState =
    (_context: UniversalRouterDream.serverContext(TodoStore.t)) => {
  let state: TodoStore.state = {
    todos: [|
      {
        id: "1",
        text: "Learn ReasonML",
        completed: false,
      },
      {
        id: "2",
        text: "Build an app",
        completed: false,
      },
      {
        id: "3",
        text: "Deploy to production",
        completed: false,
      },
    |],
    updated_at: 0.0,
  };

  let store = TodoStore.createStore(state);
  Lwt.return(UniversalRouterDream.State(store));
};

module Page = UniversalRouterDream.Make(Routes.App);

let render = (~context, ~serverState: TodoStore.t, ()) =>
  <TodoStore.Context.Provider value=serverState>
    {Page.document(
       ~context,
       ~state=serverState,
       ~serializedState=TodoStore.serializeState(serverState.state),
       (),
     )}
  </TodoStore.Context.Provider>;

let app = Page.app(~getServerState, ~render, ());
