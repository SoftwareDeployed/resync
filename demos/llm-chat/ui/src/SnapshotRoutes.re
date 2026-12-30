/* Validate the server-returned share URL against the generated route before
   offering it to the clipboard. Never accept an arbitrary redirect. */
let isSharePath = path =>
  switch (String.split_on_char('/', path) |> List.rev) {
  | [raw, ..._] =>
    switch (SnapshotToken.parse(raw)) {
    | Some(token) => path == RouteHandles.SharedChat.href(~token, ())
    | None => false
    }
  | [] => false
  };
