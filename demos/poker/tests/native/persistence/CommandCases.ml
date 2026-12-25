(* Drive the participant hooks directly through the framework guard. *)
open Lwt.Syntax
open PokerOwner
open Mutation_result
open Yojson.Safe.Util

let check label ok = if not ok then failwith label
let success = Ack (Ok ())

let open_seat ?store ?wrap_connection admission =
  let events = ref [] in
  let viewer = open_viewer ?store ?wrap_connection ~configured_key:(fun () -> None)
      ~configured_model:(fun () -> "offline") ~upstream_decision:(fun ~key:_ _ -> assert false)
      ~sink:(fun event -> events := event :: !events) () in
  let* result = viewer.admit admission in
  match result with
  | Error reason -> viewer.release (); Lwt.return (Error reason)
  | Ok () ->
      let+ execution = viewer.execution () in
      Ok (viewer, Option.get execution, events)

let seat ?store ?wrap_connection admission =
  let+ result = open_seat ?store ?wrap_connection admission in Result.get_ok result
let release (v, _, _) = v.release ()
let events (_, _, messages) = !messages
let token seat =
  List.find_map (function Credential (Some s) -> Some s | _ -> None) (events seat) |> Option.get
let view seat =
  List.find_map (function View (v, _) -> Some v | _ -> None) (events seat) |> Option.get
let code seat = member "room" (view seat).state |> member "code" |> to_string
let chips seat = member "game" (view seat).state |> member "players" |> index 0 |> member "chips" |> to_int
let cursor (_, execution, _) = Action_guard.last_processed execution.cursor
let scope (_, execution, _) = execution.authorize ()

let execute ?(before_publish=ignore) (_, execution, _) n sequence action =
  let db = ref None in
  let run claim handle = execution.with_claim claim (fun conn -> db := conn; handle ()) in
  let* result = Action_guard.command execution.cursor ~authorize:execution.authorize
      ~action_id:(Printf.sprintf "019056af-8260-7c01-9837-%012d" n)
      ~sequence ~action run (fun () -> execution.apply !db action) in
  match result with
  | Ack_after_commit publish ->
      before_publish ();
      let+ () = publish () in success
  | _ -> Lwt.return result

let command ?before_publish ((viewer, _, _) as seat) n sequence action =
  let result = ref NoAck in
  let+ () = viewer.serial (fun () ->
      let+ answer = execute ?before_publish seat n sequence action in
      result := answer) in
  !result

let request seat body : Yojson.Basic.t =
  let v = view seat in
  let g = member "game" v.state in
  let turn = match member "clock" v.state with
    | `Assoc _ as json -> (match member "turn" json with `Int id -> `Int id | _ -> `Null)
    | _ -> `Null in
  `Assoc ["revision", `Int v.revision; "hand", `Int (member "handNumber" g |> to_int);
          "turn", turn; "intent", Yojson.Basic.from_string body]

let deal = {|{"version":1,"type":"deal"}|}
let raise_to = {|{"version":1,"type":"action","action":{"kind":"raise","amount":60}}|}
let call = {|{"version":1,"type":"action","action":{"kind":"call"}}|}
let fold = {|{"version":1,"type":"action","action":{"kind":"fold"}}|}
let leave = {|{"version":1,"type":"leave"}|}

let lose_response (module Db : Caqti_lwt.CONNECTION) : db =
  let module Lost = struct
    include Db
    let commit () =
      let* () = Lwt.bind (Db.commit ()) Caqti_lwt.or_fail in
      Lwt.fail_with "lost commit response"
  end in
  (module Lost)

(* A separate invocation has no access to the old registry, receipt cache,
   cursor or pool. Pass the credential only through the child's stdin. *)
let retry store =
  let* token = Lwt_io.read_line Lwt_io.stdin in
  let* action = Lwt_io.read_line Lwt_io.stdin in
  let* amount = Lwt_io.read_line Lwt_io.stdin in
  let* host = seat ~store (Restore token) in
  check "cold cursor" (cursor host = 3);
  let* result = command host 3 3 (Yojson.Basic.from_string action) in
  check "cold retry" (result = success && chips host = int_of_string amount);
  release host;
  Lwt.return_unit

let restart token action amount =
  let child = Lwt_process.open_process_out (Sys.executable_name, [|Sys.executable_name; "retry"|]) in
  let* () = Lwt_io.write_line child#stdin token in
  let* () = Lwt_io.write_line child#stdin (Yojson.Basic.to_string action) in
  let* () = Lwt_io.write_line child#stdin (string_of_int amount) in
  let+ status = child#close in
  check "fresh process replay" (status = Unix.WEXITED 0)

let rollback (module Db : Caqti_lwt.CONNECTION) : db =
  let module Aborted = struct
    include Db
    let commit () =
      let* () = Lwt.bind (Db.rollback ()) Caqti_lwt.or_fail in
      Lwt.fail_with "aborted"
  end in
  (module Aborted)

let aborted_deal store =
  let* host = seat ~store ~wrap_connection:rollback Host in
  let* guest = seat ~store (Join (code host)) in
  let h = token host and v = view host in
  let* result = command host 1 1 (request host deal) in
  check "rolled back without publication" (result = NoAck && view host == v);
  release host; release guest;
  let* restored = seat ~store (Restore h) in
  check "journal and position both rolled back"
    (cursor restored = 0 && (view restored).revision = v.revision);
  release restored;
  Lwt.return_unit

let solo_scope store =
  let* player = seat ~store Solo in
  let* identity = scope player in
  let* result = command player 1 1 (request player deal) in
  check "first solo deal" (result = success);
  let credential = token player in
  release player;
  let* restored = seat ~store (Restore credential) in
  let* actual = scope restored in
  check "solo scope adopted" (identity = actual && cursor restored = 1);
  release restored;
  Lwt.return_unit

let uncertain_memory () =
  let* host = seat Host in
  let* guest = seat (Join (code host)) in
  let viewer, execution, _ = host in
  let* () = viewer.serial (fun () ->
      let run claim handle = execution.with_claim claim (fun _ ->
          let* _ = handle () in Lwt.return NoAck) in
      let+ result = Action_guard.command execution.cursor ~authorize:execution.authorize
          ~action_id:"019056af-8260-7c01-9837-000000000001" ~sequence:1
          ~action:(request host deal) run (fun () -> execution.apply None (request host deal)) in
      check "memory uncertainty" (result = NoAck)) in
  check "memory game retired" (List.mem (End Resync) (events guest)
      && not (Hashtbl.mem PokerRoom.tables (code host)));
  release guest; release host;
  Lwt.return_unit

let run ?store () =
  let* () = match store with
    | None -> uncertain_memory ()
    | Some db -> let* () = aborted_deal db in solo_scope db in
  let* host = seat ?store Host in
  let* original = seat ?store (Join (code host)) in
  let* identity = scope original in
  let* result = command original 10 1 (request original leave) in
  check "lobby leave" (result = success);
  let* guest = seat ?store (Join (code host)) in
  let* replacement = scope guest in
  let old = Result.get_ok identity and fresh = Result.get_ok replacement in
  check "same game, new occupant" (old.resource = fresh.resource && old.principal <> fresh.principal);
  release original;
  check "no inherited cursor" (cursor guest = 0);
  let* () = match store with
    | None -> Lwt.return_unit
    | Some store ->
        let* duplicate = open_seat ~store (Restore (token host)) in
        check "duplicate busy" (duplicate = Error Busy);
        let+ gone = open_seat ~store (Restore (String.make 43 'z')) in
        check "missing revoked" (gone = Error Revoked) in
  let* result = command host 1 1 (request host deal) in
  check "deal" (result = success);
  let v = view host in
  let invalid = request host {|{"version":1,"type":"action","action":{"kind":"check"}}|} in
  let* result = command host 2 2 invalid in
  check "rejected" (result = Ack (Error "illegal_move") && cursor host = 2 && view host == v);
  let action = request host raise_to and before = chips host in
  let* result = command ~before_publish:(fun () -> check "not published" (view host == v)) host 3 3 action in
  check "one raise" (result = success && chips host = before - 50 && (view host).revision = v.revision + 1);
  let* result = command host 3 3 action in
  check "one debit" (result = success && chips host = before - 50 && cursor host = 3);
  let* result = command host 3 3 invalid in
  check "conflict" (result = Action_claim.conflict);
  let* result = command host 5 5 action in
  check "gap" (result = Action_claim.unavailable && cursor host = 3);
  let* host, guest = match store with
    | None -> Lwt.return (host, guest)
    | Some store ->
        let h = token host and g = token guest in
        release host; release guest;
        let* () = restart h action (before - 50) in
        let* host = seat ~store (Restore h) in
        let* guest = seat ~store ~wrap_connection:lose_response (Restore g) in
        let vh = view host and vg = view guest in
        let action = request guest call in
        let* result = command guest 6 1 action in
        check "uncertain" (result = NoAck && view host == vh && view guest == vg);
        List.iter (fun s -> check "quarantined" (List.mem (End Resync) (events s))) [host; guest];
        let* new_host = seat ~store (Restore h) in
        let* new_guest = seat ~store (Restore g) in
        release host; release guest;
        check "reload" (cursor new_guest = 1 && chips new_guest = before - 50);
        let* result = command new_guest 6 1 action in
        check "confirmed retry" (result = success && chips new_guest = before - 50);
        Lwt.return (new_host, new_guest) in
  let* old_scope = scope guest in
  let old_action = request guest leave in
  let* result = command guest 7 (cursor guest + 1) old_action in
  check "left" (result = success && List.mem (End Left) (events guest));
  let* host = match store with
    | None -> Lwt.return host
    | Some store ->
        check "replacement credential" (List.mem (End Replaced) (events host));
        let h = token host in
        release host;
        seat ~store (Restore h) in
  let* next = seat ?store (Join (code host)) in
  let* new_scope = scope next in
  check "different scope" (new_scope <> old_scope && cursor next = 0);
  let* result = command next 7 1 (request next fold) in
  check "new occupant cannot replay" (result = Ack (Error "out_of_turn"));
  release guest; release next; release host;
  print_endline "Guard: one debit, replay, rejection, gap, conflict and seat replacement OK";
  Lwt.return_unit
