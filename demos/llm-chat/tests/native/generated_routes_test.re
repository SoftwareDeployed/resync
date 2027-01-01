let () = {
  let raw = "f5a8a48f-9b68-4605-9f4d-9d1687c4c510";
  let threadId = ThreadId.ofString(raw);
  let token = SnapshotToken.parse(String.make(43, 'a')) |> Option.get;
  assert(ThreadId.parse("not-a-uuid") == None);
  assert(SnapshotToken.parse(String.make(43, '.')) == None);
  assert(RouteHandles.Thread.path(~threadId, ()) == "/" ++ raw);
  assert(RouteHandles.CreateSnapshot.request(~id=threadId, ()) ==
    ("POST", UniversalRouter.publicPath("/share/" ++ raw)));
  assert(RouteHandles.StartChat.request() == ("POST", UniversalRouter.publicPath("/start")));
  let href = RouteHandles.SharedChat.href(~token, ());
  assert(SnapshotRoutes.isSharePath(href));
  assert(!SnapshotRoutes.isSharePath("https://other.example" ++ href));
  assert(!SnapshotRoutes.isSharePath(href ++ "/fork"));
  assert(RouteHandles.ForkSnapshot.request(~token, ()) == ("POST", href ++ "/fork"));
};
