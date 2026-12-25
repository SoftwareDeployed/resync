(* One journal per live game, owned by the Dream event loop. The staged
   snapshot includes queued changes; no reader may use it before [ready]. *)
open Lwt.Syntax
module Checkpoint = PokerCheckpoint
module Protocol = PokerProtocol

type t = {
  store : PokerStore.t;
  id : string;
  mutable revision : int;
  mutable members : (int * string) list;
  mutable snapshot : Yojson.Safe.t option;
  mutable pending : unit Lwt.t;
  mutable failed : bool;
  mutable closed : bool;
  mutable guarded : bool;
  mutable provisional : string option;
}

type loaded = {
  journal : t;
  seat : int;
  meta : Yojson.Safe.t;
  game : PokerTypes.game;
  clocks : PokerClock.t option array;
}

let wall_ms () = int_of_float (Unix.gettimeofday () *. 1000.)
let now () = Int64.to_int (Int64.div (Mtime_clock.elapsed_ns ()) 1_000_000L)

let random_id () =
  let bytes = Dream.random 16 in
  String.init 32 (fun i ->
      let byte = Char.code bytes.[i / 2] in
      "0123456789abcdef".[if i mod 2 = 0 then byte lsr 4 else byte land 15])

let digest token = Digestif.SHA256.(to_hex (digest_string token))
let id journal = journal.id

let make store id revision members snapshot =
  { store; id; revision; members; snapshot; pending = Lwt.return_unit;
    failed = false; closed = false; guarded = false; provisional = None }

let create store = make store (random_id ()) 0 [] None

let session token = Protocol.Credential token

let archive store hash =
  let+ hands = PokerStore.summaries store hash in
  Protocol.Archive (Protocol.envelope "archive" [ "hands", hands ])

let rec ready journal =
  let pending = journal.pending in
  let* () = Lwt.protected pending in
  if pending == journal.pending then Lwt.return (not journal.failed)
  else ready journal

(* A socket can disappear while its last write is still in flight. A new
   socket restoring that credential must wait even if the room was evicted.
   Only digests are retained, and only until the queue drains. *)
let writing : (string, unit Lwt.t) Hashtbl.t = Hashtbl.create 16

let rec await_writes hash =
  match Hashtbl.find_opt writing hash with
  | None -> Lwt.return_unit
  | Some work when Lwt.is_sleeping work ->
      let* () = Lwt.protected work in
      await_writes hash
  | Some _ -> Lwt.return_unit

let deliver send text = try send text with _ -> ()

(* A restore SELECT can start before a write, but finish after the writer
   has been evicted. Invalidate just those overlapping reads by digest. *)
let reading : (string, bool ref list) Hashtbl.t = Hashtbl.create 16

let track work affected =
  List.iter (fun (_, hash) ->
      Option.iter (List.iter (fun stale -> stale := true)) (Hashtbl.find_opt reading hash)) affected;
  List.iter (fun (_, hash) -> Hashtbl.replace writing hash work) affected;
  Lwt.on_success work (fun () ->
      List.iter (fun (_, hash) ->
          match Hashtbl.find_opt writing hash with
          | Some current when current == work -> Hashtbl.remove writing hash
          | _ -> ()) affected)

(* A command holds the moving tail from before SQL claim until confirmation.
   Capture only synchronous engine callbacks, never I/O or timer continuations. *)
type write = {
  journal : t;
  payload : Yojson.Safe.t;
  revision : int;
  publish : unit -> unit Lwt.t;
}

type batch = {
  barrier : unit Lwt.t;
  release : unit Lwt.u;
  mutable logs : t list;
  mutable entered : bool;
  writes : write Queue.t;
  notifications : (unit -> unit) Queue.t;
}

let capture : batch Lwt.key = Lwt.new_key ()
let staging () = Option.is_some (Lwt.get capture)
let defer f = match Lwt.get capture with
  | None -> f ()
  | Some batch -> Queue.add f batch.notifications

let fence batch journal =
  if journal.pending != batch.barrier then begin
    journal.guarded <- true;
    journal.pending <- batch.barrier;
    batch.logs <- journal :: batch.logs;
    track batch.barrier journal.members
  end

let begin_command log =
  let barrier, release = Lwt.wait () in
  let batch = { barrier; release; logs = []; entered = false; writes = Queue.create (); notifications = Queue.create () } in
  Option.iter (fence batch) log;
  batch

let finish batch ~failed =
  List.iter (fun log ->
      log.guarded <- false;
      if failed then log.failed <- true) batch.logs;
  Lwt.wakeup_later batch.release ()

let commit_on db batch =
  Lwt_list.iter_s (fun write ->
      let* revision = PokerStore.save_on db write.payload in
      if revision <> write.revision + 1 then Lwt.fail_with "Unexpected poker revision"
      else Lwt.return_unit) (List.of_seq (Queue.to_seq batch.writes))

let publish batch =
  Queue.iter (fun write ->
      write.journal.revision <- write.revision + 1;
      Lwt.async write.publish) batch.writes;
  Queue.iter (fun f -> f ()) batch.notifications

let enqueue journal ~members ~checkpoint ~events ~diagnostic ~sends publish =
  let previous = journal.pending in
  let affected = journal.members @ members in
  journal.members <- members;
  let operation = random_id () in
  let stage () =
    let revision = journal.revision in
    let member (seat, hash) = `Assoc [ "seat", `Int seat; "digest", `String hash ] in
    let payload = `Assoc [
      "id", `String journal.id; "operation", `String operation;
      "revision", `Int revision; "checkpoint", checkpoint;
      "members", `List (List.map member members); "events", `List events;
      "diagnostic", Option.value diagnostic ~default:`Null ] in
    { journal; payload; revision; publish }
  in
  match Lwt.get capture with
  | Some batch ->
      fence batch journal;
      track batch.barrier affected;
      Queue.add (stage ()) batch.writes
  | None ->
      let work =
        (* Install the tail before invoking even a synchronous store or callback. *)
        let* () = Lwt.pause () in
        let* () = previous in
        if journal.failed then Lwt.return_unit
        else Lwt.catch (fun () ->
            let { payload; revision; _ } = stage () in
            (* A lost response is indistinguishable from a failed transaction.
               Retry the identical operation, never a new write at a newer revision. *)
            let commit () = PokerStore.save journal.store payload in
            let* committed = Lwt.catch commit (fun _ -> commit ()) in
            if committed <> revision + 1 then Lwt.fail_with "Unexpected poker revision"
            else begin
              journal.revision <- committed;
              publish ()
            end)
          (fun _ ->
             journal.failed <- true;
             let error = Protocol.Notice "Could not save this table. Reload to reconnect." in
             List.iter (fun send -> deliver send error) sends;
             Lwt.return_unit)
      in
      journal.pending <- work;
      track work affected

let save ?diagnostic journal ~meta ~players ~(game : PokerTypes.game) ~decision (notify : unit -> unit) =
  if not journal.failed && not journal.closed then begin
    let wall_ms = wall_ms () in
    let clocks = Array.make PokerRoom.capacity `Null in
    let issued = ref [] in
    let members = List.map (fun (seat, clock, send) ->
        clocks.(seat) <- Checkpoint.clock_json ~wall_ms clock;
        let hash = match List.assoc_opt seat journal.members with
          | Some hash -> hash
          | None ->
              let token = match journal.provisional with
                | Some token -> journal.provisional <- None; token
                | None -> Dream.to_base64url (Dream.random 32) in
              issued := (send, token) :: !issued;
              digest token in
        seat, hash) players in
    let snapshot = Protocol.game_json ~view:Native_snapshot game in
    let changed = game.handNumber > 0 && journal.snapshot <> Some snapshot in
    let events = if not changed then [] else
        List.map (fun (seat, _) ->
            let view = Protocol.public_game_json (PokerRoom.perspective game seat) in
            let fields = [ "seat", `Int seat; "game", view ] in
            `Assoc (match decision with None -> fields | Some d -> ("decision", d) :: fields)) members in
    let checkpoint = `Assoc [ "game", snapshot; "meta", meta;
                              "clocks", `List (Array.to_list clocks) ] in
    journal.snapshot <- Some snapshot;
    let sends = List.map (fun (_, _, send) -> send) players in
    enqueue journal ~members ~checkpoint ~events ~sends
      ~diagnostic:(if changed then diagnostic else None) (fun () ->
        List.iter (fun (send, token) -> deliver send (session (Some token))) !issued;
        notify ();
        if not (changed && game.handOver) then Lwt.return_unit
        else Lwt_list.iter_p (fun (seat, _, send) ->
            (* A summary read failure cannot undo a committed hand. *)
            Lwt.catch (fun () ->
                let+ text = archive journal.store (List.assoc seat members) in
                if not journal.closed && List.assoc_opt seat journal.members = List.assoc_opt seat members then
                  deliver send text)
              (fun _ -> Lwt.return_unit)) players)
  end

let close journal sends (notify : unit -> unit) =
  if not journal.failed && not journal.closed then begin
    journal.closed <- true;
    enqueue journal ~members:[] ~checkpoint:`Null ~events:[] ~diagnostic:None ~sends (fun () ->
        List.iter (fun send -> deliver send (session None)) sends;
        notify ();
        Lwt.return_unit)
  end

let decode store hash row =
  let open Checkpoint in
  let field = fields 5 row in
  let seat = seat (field "seat") in
  let checkpoint = fields 3 (field "checkpoint") in
  let game = game_of_json (checkpoint "game") in
  let wall_ms = wall_ms () in
  let clocks = array PokerRoom.capacity (optional (clock_of_json ~wall_ms ~now)) (checkpoint "clocks") in
  require (Array.length clocks = PokerRoom.capacity);
  let member json =
    let get = fields 2 json in
    Checkpoint.seat (get "seat"), text (get "digest") in
  let members = Array.to_list (array PokerRoom.capacity member (field "members")) in
  require (List.assoc_opt seat members = Some hash);
  Array.iteri (fun i clock -> require (Option.is_some clock = List.mem_assoc i members)) clocks;
  (* jsonb reorders keys. Re-encode in the same order used by [save] so a
     clock-only change after a restore does not append another replay frame. *)
  let snapshot = Protocol.game_json ~view:Native_snapshot game in
  let journal = make store (text (field "id")) (integer (field "revision")) members (Some snapshot) in
  { journal; seat; game; clocks; meta = checkpoint "meta" }

let load store ~token =
  let hash = digest token in
  let readers () = Option.value (Hashtbl.find_opt reading hash) ~default:[] in
  let rec read () =
    let* () = await_writes hash in
    let stale = ref false in
    Hashtbl.replace reading hash (stale :: readers ());
    let* row = Lwt.finalize (fun () -> PokerStore.load store hash) (fun () ->
        (match List.filter ((!=) stale) (readers ()) with
         | [] -> Hashtbl.remove reading hash
         | rest -> Hashtbl.replace reading hash rest);
        Lwt.return_unit) in
    if !stale then read () else Lwt.return (Option.map (decode store hash) row)
  in
  read ()

let authorized journal seat hash =
  not journal.failed && not journal.closed && List.assoc_opt seat journal.members = Some hash

let attach journal ~seat ~token ~send =
  let hash = digest token in
  let* ok = ready journal in
  if not ok || not (authorized journal seat hash) then Lwt.fail_with "Invalid poker session"
  else
    let* text = archive journal.store hash in
    if not (authorized journal seat hash) then Lwt.fail_with "Invalid poker session"
    else begin
      send (session (Some token));
      send text;
      Lwt.return_unit
    end

let replay journal ~seat ~number ~request_id ~send =
  (* Pin the requesting occupant across both waits, not just the seat index. *)
  let viewer = List.assoc_opt seat journal.members in
  let* ok = ready journal in
  match viewer with
  | Some hash when ok && authorized journal seat hash ->
      let+ events = PokerStore.replay journal.store hash number in
      if authorized journal seat hash then
        send (Protocol.Replay_result (Protocol.envelope "replay" [ "number", `Int number; "requestId", `Int request_id; "events", events ]))
  | _ -> Lwt.fail_with "Invalid poker session"
