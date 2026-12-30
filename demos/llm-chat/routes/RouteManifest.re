open RouteManifestGen;

/* The build tool links no application handlers, stores or database clients. */
generate(~app="llm-chat", [
  provider(Health),
  group(~middleware=["visitor"], [
    provider(Assets),
    provider(Realtime),
    http("CreateSnapshot", Post, "/share/:id", ~params=[("id", "ThreadId")],
      ~handler="Snapshot.create", ~sameOrigin=true, ()),
    http("SharedChat", Get, "/shared/:token", ~params=[("token", "SnapshotToken")],
      ~handler="Snapshot.view", ()),
    http("ForkSnapshot", Post, "/shared/:token/fork", ~params=[("token", "SnapshotToken")],
      ~handler="Snapshot.copyThread", ~sameOrigin=true, ()),
    page("Chat", "/", ~component="ChatPage", ()),
    page("Thread", "/:threadId", ~params=[("threadId", "ThreadId")], ~component="ChatPage", ()),
    bind("DeleteThread", Post, "/api/test/delete-thread/:thread_id",
      ~params=[("thread_id", "Uuid")], ~testOnly=true, ()),
    bind("CreateThread", Post, "/api/test/create-thread", ~testOnly=true, ()),
    bind("AddMessage", Post, "/api/test/add-message", ~testOnly=true, ()),
    bind("DeleteAllThreads", Post, "/api/test/delete-all-threads", ~testOnly=true, ()),
  ]),
]);
