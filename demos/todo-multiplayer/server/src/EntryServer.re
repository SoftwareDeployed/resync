open Lwt.Syntax;

let isUuid = StoreChannel.isValidUuid;

// Use the serverState type from Routes
module RoutesServerState = {
  type t = Routes.serverState;
};

module Page = UniversalRouterDream.Make(Routes.App);

let getServerState = (context: UniversalRouterDream.serverContext(Routes.serverState)) => {
  let UniversalRouterDream.{basePath, request, params} = context;
  if (basePath != "/") {
    Lwt.return(UniversalRouterDream.NotFound);
  } else {
    // Extract listId from params (set by router when basePath="/")
    switch (UniversalRouter.Params.find("listId", params)) {
    | None => Lwt.return(UniversalRouterDream.NotFound)
    | Some(listId) =>
      if (!isUuid(listId)) {
        Lwt.return(UniversalRouterDream.NotFound);
      } else {
        // Create store with emptyState (queries will populate it)
        let emptyStore = TodoStore.createStore(TodoStore.emptyState);

        // Pre-render pass: collect queries using QueryRegistry
        let serializedState = TodoStore.serializeState(emptyStore.state);
        // Create a dummy serverState for pre-render (queries not yet collected)
        let prerenderServerState: Routes.serverState = {store: emptyStore, serializedQueries: ""};
        let prerenderDocument =
          Page.document(~context, ~state=prerenderServerState, ~serializedState, ());
        let prerenderElement =
          <TodoStore.Context.Provider value=emptyStore>
            prerenderDocument
          </TodoStore.Context.Provider>;

        // Run pre-render within QueryRegistry to collect and execute queries
        let* (store, serializedQueries) =
          Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) => {
            QueryRegistry.with_registry(
              ~db=(module Db),
              ~f=() => {
                // First pass: render to collect queries
                let _html = ReactDOM.renderToString(prerenderElement);
                // Execute all registered queries
                let* () = QueryRegistry.execute_queries();
                // Apply query results to state
                let updatedState = QueryRegistry.get_loaded_results()->Js.Array.reduce(
                  ~f=(state: TodoStore.state, result) =>
                    TodoStore.applyQueryResult(
                      ~state,
                      ~channel=result.QueryRegistryTypes.channel,
                      ~rows=result.QueryRegistryTypes.rows,
                    ),
                  ~init=TodoStore.emptyState,
                );
                // Create store with query-populated state
                let store = TodoStore.createStore(updatedState);
                // Serialize query cache for client hydration
                let serialized = QueryRegistry.serialize_for_cache();
                Lwt.return((store, serialized));
              },
              (),
            );
          });

        let serverState: Routes.serverState = {store, serializedQueries};
        Lwt.return(UniversalRouterDream.State(serverState));
      };
    };
  };
};

let render = (~context, ~serverState: Routes.serverState, ()) => {
  let Routes.{store, serializedQueries} = serverState;
  <TodoStore.Context.Provider value=store>
    {Page.document(
       ~context,
       ~state=serverState,
       ~serializedState=TodoStore.serializeState(store.state),
       ~serializedQueries,
       (),
     )}
  </TodoStore.Context.Provider>;
};

let withRenderContext = (resolvedServerState, renderResponse) => {
  let serverState: Routes.serverState =
    UniversalRouterDream.resolvedState(resolvedServerState);
  QueryRegistry.with_serialized_lwt(
    ~jsonStr=serverState.serializedQueries,
    ~f=renderResponse,
    (),
  );
};

let app = Page.app(~getServerState, ~render, ~withRenderContext, ());
