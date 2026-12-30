open Mutation_result

(* Install the shared result before running the callback, even if it yields.
   Only the original caller may run an after-commit effect. *)
type receipts = (string * string, Mutation_result.t Lwt.t) Hashtbl.t

let create () : receipts = Hashtbl.create 128

(* Keep the Action_store.S instance process-wide for existing callers.
   No-DB middleware creates a separate receipt table per runtime. *)
let tbl = create ()

let replay = function
  | Ack_after_commit _ -> Ack (Ok ())
  | result -> result

let with_receipts tbl ~mutation_name ~action_id callback =
  let key = mutation_name, action_id in
  match Hashtbl.find_opt tbl key with
  | Some result -> Lwt.protected result
  | None ->
    let pending, resolver = Lwt.wait () in
    Hashtbl.add tbl key pending;
    Lwt.try_bind callback
      (fun result ->
        (match result with
         | NoAck -> Hashtbl.remove tbl key
         | Ack _ | Ack_after_commit _ -> ());
        Lwt.wakeup resolver (replay result);
        Lwt.return result)
      (fun exn ->
        Hashtbl.remove tbl key;
        Lwt.wakeup_exn resolver exn;
        Lwt.fail exn)

let with_guard _db ~mutation_name ~action_id callback =
  with_receipts tbl ~mutation_name ~action_id callback

let record_failed _db ~mutation_name ~action_id ~msg =
  (* Exception reporting can race a retry. Never overwrite an active claim
     or an already committed success with a late failure. *)
  let key = mutation_name, action_id in
  if not (Hashtbl.mem tbl key) then
    Hashtbl.add tbl key (Lwt.return (Ack (Error msg)));
  Lwt.return (Ok ())
