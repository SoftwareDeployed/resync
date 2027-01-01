open Lwt.Syntax;

let isUuid = StoreChannel.isValidUuid;

/* The latest chat, or the way to a first one. */
let start = request => {
  let* threads =
    Visitor.owner(request) == None
      ? Lwt.return([])
      : Visitor.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
          RealtimeSchema.Queries.GetThreads.collect(
            (module Db),
            RealtimeSchema.Queries.GetThreads.caqti_type,
            (),
          )
        );
  Lwt.return(
    switch (threads) {
    | [(latest: RealtimeSchema.Queries.GetThreads.row), ..._] =>
      UniversalRouterDream.Redirect({
        location: RouteHandles.Thread.href(~threadId=ThreadId.ofString(latest.id), ()),
        permanent: false,
      })
    | [] =>
      UniversalRouterDream.State(
        LlmChatStore.createStore({
          Model.visitor_scope: Visitor.scope(request),
          threads: [||],
          current_thread_id: None,
          messages: [||],
          updated_at: 0.,
        }),
      )
    },
  );
};

let getServerState = (context: UniversalRouterDream.serverContext(LlmChatStore.t)) => {
  let UniversalRouterDream.{basePath, request, params} = context;
  if (basePath != "/") {
    Lwt.return(UniversalRouterDream.NotFound);
  } else {
    switch (UniversalRouter.Params.find("threadId", params)) {
    | None => start(request)
    | Some(threadId) =>
      if (!isUuid(threadId) || Visitor.owner(request) == None) {
        Lwt.return(UniversalRouterDream.NotFound);
      } else {
        let* threadRow =
          Visitor.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
            RealtimeSchema.Queries.GetThread.find_opt(
              (module Db),
              RealtimeSchema.Queries.GetThread.caqti_type,
              threadId,
            )
          );
        switch (threadRow) {
        | None => Lwt.return(UniversalRouterDream.NotFound)
        | Some(row) =>
          let thread = ({
            Model.Thread.id: row.id,
            title: row.title,
            updated_at: row.updated_at,
          }: Model.Thread.t);
          let* messageRows =
            Visitor.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
              RealtimeSchema.Queries.GetMessages.collect(
                (module Db),
                RealtimeSchema.Queries.GetMessages.caqti_type,
                threadId,
              )
            );
          let messages =
            Array.map(
              (msgRow: RealtimeSchema.Queries.GetMessages.row) => ({
                Model.Message.id: msgRow.id,
                thread_id: msgRow.thread_id,
                role: msgRow.role,
                content: msgRow.content,
              }: Model.Message.t),
              Array.of_list(messageRows),
            );
          let* threadRows =
            Visitor.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
              RealtimeSchema.Queries.GetThreads.collect(
                (module Db),
                RealtimeSchema.Queries.GetThreads.caqti_type,
                (),
              )
            );
          let threads =
            Array.map(
              (tr: RealtimeSchema.Queries.GetThreads.row) => ({
                Model.Thread.id: tr.id,
                title: tr.title,
                updated_at: tr.updated_at,
              }: Model.Thread.t),
              Array.of_list(threadRows),
            );
          let config: Model.t = {
            visitor_scope: Visitor.scope(request),
            threads,
            current_thread_id: Some(threadId),
            messages,
            updated_at: thread.updated_at,
          };
          let store = LlmChatStore.createStore(config);
          Lwt.return(UniversalRouterDream.State(store));
        };
      };
    };
  };
};

let render = (~context, ~serverState: LlmChatStore.t, ()) => {
  let store = serverState;
  let serializedState = LlmChatStore.serializeState(serverState.state);
  let UniversalRouterDream.{
    basePath,
    pathname: serverPathname,
    search: serverSearch,
  } = context;
  let app =
    <UniversalRouter
      router=Routes.router
      state=store
      basePath
      serverPathname
      serverSearch
    />;
  let document =
    UniversalRouter.renderDocument(
      ~router=Routes.router,
      ~children=app,
      ~basePath,
      ~pathname=serverPathname,
      ~search=serverSearch,
      ~serializedState,
      ~state=store,
      (),
    );
  <LlmChatStore.Context.Provider value=store>
    document
  </LlmChatStore.Context.Provider>;
};

let app =
  UniversalRouterDream.app(
    ~router=Routes.router,
    ~getServerState,
    ~render,
    (),
  );
