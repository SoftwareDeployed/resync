open Mutation_result

(* Only completed entries enter the FIFO. Never evict an in-flight claim:
   when all slots are in use, apply backpressure instead of running twice. *)
type key = Legacy of string * string | Scoped of string * string
type receipts = {
  entries : (key, string * Mutation_result.t Lwt.t) Hashtbl.t;
  completed : (key * float) Queue.t;
  capacity : int;
  ttl : float;
  now : unit -> float;
}

let monotonic () = Mtime.Span.to_float_ns (Mtime_clock.elapsed ()) /. 1e9

let create ?(capacity = 4096) ?(ttl = 3600.) ?(now = monotonic) () =
  if capacity <= 0 || not (Float.is_finite ttl) || ttl <= 0. then
    invalid_arg "Action receipt capacity and lifetime must be positive";
  { entries = Hashtbl.create 128; completed = Queue.create (); capacity; ttl; now }

let remove_oldest t =
  let key, _ = Queue.take t.completed in
  Hashtbl.remove t.entries key

let rec expire t now =
  match Queue.peek_opt t.completed with
  | Some (_, deadline) when deadline <= now ->
    remove_oldest t;
    expire t now
  | _ -> ()

let reserve t =
  if Hashtbl.length t.entries < t.capacity then true
  else if Queue.is_empty t.completed then false
  else (remove_oldest t; true)

let replay = function
  | Ack_after_commit _ -> Ack (Ok ())
  | result -> result

let run ?(on_match = fun () -> ()) t key fingerprint ~replay_only callback =
  expire t (t.now ());
  match Hashtbl.find_opt t.entries key with
  | Some (hash, _) when hash <> fingerprint -> Lwt.return Action_claim.conflict
  | Some (_, result) ->
    on_match ();
    Lwt.protected result
  | None when replay_only -> Lwt.return Action_claim.unavailable
  | None when not (reserve t) -> Lwt.return NoAck
  | None ->
    let pending, resolver = Lwt.wait () in
    Hashtbl.add t.entries key (fingerprint, pending);
    let finish ~retain result =
      if retain then Queue.add (key, t.now () +. t.ttl) t.completed
      else Hashtbl.remove t.entries key;
      Lwt.wakeup resolver (replay result);
      Lwt.return result
    in
    Lwt.no_cancel (Lwt.try_bind callback
      (function
        | NoAck ->
          (* Only the legacy contract treats silence as a safe retry.
             A scoped memory handler may already have applied the effect. *)
          finish ~retain:(match key with Scoped _ -> true | Legacy _ -> false) NoAck
        | (Ack _ | Ack_after_commit _) as result -> finish ~retain:true result)
      (fun exn ->
        match key with
        | Scoped _ ->
          (* Memory cannot roll back. An exception after a side effect is
             indeterminate, not permission to execute the same key again. *)
          finish ~retain:true NoAck
        | Legacy _ ->
          Hashtbl.remove t.entries key;
          Lwt.wakeup_exn resolver exn;
          Lwt.fail exn))

let with_claim t (claim : Action_claim.t) =
  run t (Scoped (claim.scope_hash, claim.action_id)) claim.request_hash
    ~replay_only:claim.replay_only
    ~on_match:(fun () -> Option.iter (Action_claim.confirm_replay claim) claim.sequence)

let with_receipts t ~mutation_name ~action_id =
  run t (Legacy (mutation_name, action_id)) "" ~replay_only:false

(* Compatibility instance. No-DB middleware uses a separate table per runtime. *)
let tbl = create ()

let with_guard _db ~mutation_name ~action_id callback =
  with_receipts tbl ~mutation_name ~action_id callback

let record_failed _db ~mutation_name ~action_id ~msg =
  (* A late report must never replace an active or successful receipt. *)
  let key = Legacy (mutation_name, action_id) in
  expire tbl (tbl.now ());
  if not (Hashtbl.mem tbl.entries key) && reserve tbl then begin
    Hashtbl.add tbl.entries key ("", Lwt.return (Ack (Error msg)));
    Queue.add (key, tbl.now () +. tbl.ttl) tbl.completed
  end;
  Lwt.return (Ok ())
