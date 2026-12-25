(* Dream's event loop owns these tables. Seat membership and engine changes
   are synchronous; only publication and alarm delivery cross an I/O boundary. *)
open Lwt.Syntax
module Room = PokerRoom
module Journal = PokerJournal

type live = {
  room : Room.table;
  log : Journal.t;
  mutable due_ms : int option;
  mutable alarm : unit Lwt.t option;
  mutable saving : bool;
  mutable dealt : bool;
  mutable closing : bool;
}

(* The invite admits new lobby guests, never a returning seat. *)
let active : (string, live) Hashtbl.t = Hashtbl.create 16

let find (room : Room.table) =
  match Hashtbl.find_opt active room.code with
  | Some live when live.room == room -> Some live
  | _ -> None

let journal (m : Room.member) = Option.map (fun live -> live.log) (find m.table)

let cancel live =
  Option.iter Lwt.cancel live.alarm;
  live.alarm <- None

let forget live =
  cancel live;
  if Option.is_some (find live.room) then Hashtbl.remove active live.room.code

let viewed (room : Room.table) =
  Array.exists (function Some (c : Room.connection) -> c.online | None -> false) room.seats

let discard live =
  forget live;
  Room.dispose live.room

(* At most one alarm is needed: runout/next deal, or the clock of an
   unattached actor. A connected actor has the socket's own watchdog. *)
let schedule live ms fire =
  let alarm = Lwt_unix.sleep (float (max 0 ms) /. 1000.) in
  live.alarm <- Some alarm;
  Lwt.async (fun () ->
      Lwt.catch (fun () ->
          let* () = alarm in
          let* ready = Journal.ready live.log in
          match live.alarm with
          | Some current when current == alarm && ready && not live.room.disposed ->
              live.alarm <- None;
              fire ();
              Lwt.return_unit
          | _ -> Lwt.return_unit)
        (function Lwt.Canceled -> Lwt.return_unit | exn -> Lwt.fail exn))

let rec arm live =
  cancel live;
  let table = live.room in
  if not table.disposed && not live.closing && not live.saving then
    match live.due_ms, Room.automatic table, table.game.currentPlayer with
    | _ when table.game.handNumber = 0 ->
        (* Let a reload reclaim its lobby seat, but do not let an abandoned
           tab permanently block the first deal for people still online.
           No timer runs while the whole room is evicted. *)
        let absent = ref [] in
        Room.iter table (fun seat c -> if not c.online then absent := seat :: !absent);
        if !absent <> [] then schedule live 15_000 (fun () ->
            List.iter (fun seat ->
                match table.seats.(seat) with
                | Some c when not c.online && table.game.handNumber = 0 ->
                    Room.leave { table; seat }
                | _ -> ()) !absent)
    | Some due, Some fire, _ ->
        schedule live (due - Journal.wall_ms ()) (fun () ->
            (* The next street gets its own full delay. *)
            live.due_ms <- None;
            fire ())
    | _, _, Some seat ->
        (match table.seats.(seat) with
         | Some { online = false; clock; _ } ->
             Option.iter (fun turn ->
                 let deadline = PokerClock.deadline turn in
                 schedule live (deadline - clock.now ()) (fun () ->
                     if clock.now () < deadline then arm live
                     else ignore (Room.timeout { table; seat }))) clock.turn
         | _ -> ())
    | _ -> ()

let register room log due_ms =
  let live = { room; log; due_ms; alarm = None; saving = false;
               dealt = room.Room.game.handNumber > 0; closing = false } in
  Hashtbl.add active room.code live;
  live

let save live notify =
  cancel live;
  let table = live.room in
  let game = table.game in
  live.due_ms <- (match Room.automatic table with
    | None -> None
    | Some _ -> Some (match live.due_ms with Some due -> due | None -> Journal.wall_ms () + 2800));
  let due = match live.due_ms with None -> `Null | Some ms -> `Int ms in
  let meta = `Assoc [ "kind", `String "private"; "code", `String table.code;
                      "host", `Int table.host; "dueMs", due ] in
  let players = ref [] in
  Room.iter table (fun seat c -> players := (seat, c.clock, c.send) :: !players);
  live.saving <- true;
  live.dealt <- game.handNumber > 0;
  Journal.save live.log ~meta ~players:!players ~game ~decision:None (fun () ->
      if not table.disposed && table.game == game then begin
        live.saving <- false;
        notify ();
        arm live
      end);
  if not (viewed table) then discard live

let hook store (table : Room.table) =
  table.persist <- Some (fun notify ->
      match find table with
      | None when table.disposed -> ()
      | None -> save (register table (Journal.create store) None) notify
      | Some live when live.closing -> ()
      | Some live when table.disposed || (live.dealt && table.game.handNumber = 0) ->
          live.closing <- true;
          cancel live;
          let sends = ref [] in
          Room.iter table (fun _ c -> sends := c.send :: !sends);
          let reopen () =
            forget live;
            if not table.disposed then
              save (register table (Journal.create store) None) notify in
          (* Guarded rotation stages both writes before COMMIT. The queued
             path still waits for the close before creating the new game. *)
          if Journal.staging () then begin
            Journal.close live.log !sends ignore;
            reopen ()
          end else Journal.close live.log !sends reopen;
          if not (viewed table) then discard live
      | Some live -> save live notify)

let disconnect ({ table; seat } as m : Room.member) =
  match find table, table.seats.(seat) with
  | Some live, Some c when not live.closing ->
      table.seats.(seat) <- Some { c with online = false; send = ignore };
      if not (viewed table) then discard live
      else begin
        if table.game.handNumber = 0 || table.game.currentPlayer = Some seat then arm live;
        if not live.saving && Room.between_hands table then Room.broadcast table
      end
  | Some live, _ ->
      Room.leave m;
      if not (viewed table) then discard live
  | None, _ -> Room.leave m

(* Keep the new socket's monotonic source and fresh inactivity lease. Shift
   monotonic timestamps if the stored clock used a different origin. *)
let copy_clock (src : PokerClock.t) (dst : PokerClock.t) =
  let shift = dst.now () - src.now () in
  dst.sitting_out <- src.sitting_out;
  dst.missed <- src.missed;
  dst.returning <- src.returning;
  dst.turn <- Option.map (fun (turn : PokerClock.turn) ->
      { turn with regular_end = turn.regular_end + shift }) src.turn;
  dst.serial <- src.serial;
  dst.bank <- src.bank;
  dst.refill_in <- src.refill_in;
  dst.updated <- src.updated + shift;
  dst.playing <- src.playing

let locate (loaded : Journal.loaded) after_hand =
  let open Yojson.Safe.Util in
  let field key = member key loaded.meta in
  let code = field "code" |> to_string in
  if field "kind" <> `String "private" then invalid_arg "Not a private table";
  match Hashtbl.find_opt Room.tables code with
  | Some room ->
      (match find room with
       | Some live when Journal.id live.log = Journal.id loaded.journal -> live
       | _ -> invalid_arg "Table unavailable")
  | None ->
      let host = field "host" |> to_int in
      let due = field "dueMs" |> to_int_option in
      let seats = Array.map (Option.map (fun clock ->
          { Room.clock; online = false; send = ignore })) loaded.clocks in
      let room = Room.create ~code ~after_hand ~seats ~host ~game:loaded.game in
      if Array.length seats <> Room.capacity || host < 0 || host >= Room.capacity
         || not (Room.occupied room host) || (room.game.handNumber > 0 && Room.count room < 2)
      then invalid_arg "Invalid table";
      if Option.is_some due <> Option.is_some (Room.automatic room) then
        invalid_arg "Invalid pending work";
      Room.iter room (fun seat c ->
          if Option.is_some c.clock.turn <> (room.game.currentPlayer = Some seat) then
            invalid_arg "Invalid turn");
      hook loaded.journal.store room;
      Hashtbl.add Room.tables code room;
      register room loaded.journal due

let restore (loaded : Journal.loaded) ~token ~clock ~send ~after_hand =
  let unavailable = Error "This table session is no longer available." in
  Lwt.catch (fun () ->
      let live = locate loaded after_hand in
      let table = live.room and seat = loaded.seat in
      Lwt.finalize (fun () ->
          let* ready = Journal.ready live.log in
          if not ready || table.disposed || live.closing then Lwt.return unavailable
          else match table.seats.(seat) with
            | None -> Lwt.return unavailable
            | Some c when c.online -> Lwt.return (Error "This seat is already connected.")
            | Some c ->
                (* Do not publish anything or reserve the socket until attach
                   authenticates against the live journal. Recheck after I/O. *)
                let messages = Queue.create () in
                let* () = Journal.attach live.log ~seat ~token ~send:(fun s -> Queue.add s messages) in
                let* ready = Journal.ready live.log in
                match table.seats.(seat) with
                | Some current when ready && current == c && not table.disposed
                                    && not live.closing && not (Queue.is_empty messages) ->
                    copy_clock c.clock clock;
                    let host = Room.acting_host table in
                    table.seats.(seat) <- Some { clock; send; online = true };
                    Queue.iter send messages;
                    if table.game.handNumber = 0 || Room.acting_host table <> host then Room.broadcast table
                    else Room.broadcast ~only:seat table;
                    arm live;
                    Lwt.return (Ok { Room.table; seat })
                | _ -> Lwt.return unavailable)
        (fun () ->
           if not (viewed table) then discard live;
           Lwt.return_unit))
    (function Lwt.Canceled -> Lwt.fail Lwt.Canceled | _ -> Lwt.return unavailable)
