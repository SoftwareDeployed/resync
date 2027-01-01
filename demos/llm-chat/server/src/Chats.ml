open Lwt.Syntax

(* The "Start chatting" button. Only now is there something to remember, so
   this makes a stranger a guest, and looking around does not. *)
let start = AuthSession.same_origin (fun request ->
  let* _ = AuthSession.continue_as_guest request in
  let id = UUID.make () in
  let* () = Visitor.sql request (fun db ->
    RealtimeSchema.Mutations.CreateThread.exec db (id, "New Chat")) in
  Dream.redirect request (RouteHandles.Thread.href ~threadId:(ThreadId.ofString id) ()))
