open PokerTypes

(* Each browser has one socket, which holds its membership. All mutations run
   synchronously on the Dream event loop. [send] only queues viewer events. *)
type connection = { send : PokerProtocol.delivery -> unit; clock : PokerClock.t; online : bool }

type table = {
  code : string;
  after_hand : (unit -> unit) -> unit;
  seats : connection option array;
  mutable host : int;
  mutable game : game;
  (* A durable room owns its own timers and publishes only after commit. *)
  mutable persist : ((unit -> unit) -> unit) option;
  mutable disposed : bool;
  mutable revision : int;
  mutable identity : string option;
  serial : Lwt_mutex.t;
}

type member = { table : table; seat : int }

let tables : (string, table) Hashtbl.t = Hashtbl.create 16
let dispose t =
  t.disposed <- true;
  match Hashtbl.find_opt tables t.code with
  | Some current when current == t -> Hashtbl.remove tables t.code
  | _ -> ()

let capacity = PokerEngine.playerCount
(* The first two players sit opposite each other. Seat numbers remain stable
   when another guest arrives or the host disconnects. *)
let seating = [| 0; 3; 1; 4; 2; 5 |]
let occupied t i = Option.is_some t.seats.(i)
let count t = Array.fold_left (fun n send -> if Option.is_some send then n + 1 else n) 0 t.seats
let vacant i = { (PokerEngine.makePlayer i "") with chips = 0; folded = true; busted = true }

let lobby t =
  let game = PokerEngine.createGame ~seed:(Random.int 1_073_741_823) () in
  let players = Array.init capacity vacant in
  Array.iteri (fun n i ->
      Option.iter (fun c ->
          PokerClock.reset_blinds c.clock;
          players.(i) <- PokerEngine.makePlayer i ("Player " ^ string_of_int (n + 1))) t.seats.(i)) seating;
  { game with players; history = [| "Private table. Play chips only." |] }

(* Rotate the entire view, not the game: the existing public serializer always
   reveals seat zero to its owner and redacts other hands until showdown. *)
let perspective (game : game) seat =
  let relative i = (i + capacity - seat) mod capacity in
  let players = Array.init capacity (fun id ->
      { game.players.((seat + id) mod capacity) with id }) in
  { game with players; dealer = relative game.dealer; smallBlind = relative game.smallBlind;
              bigBlind = relative game.bigBlind; currentPlayer = Option.map relative game.currentPlayer }

let between_hands t = t.game.handNumber = 0 || t.game.handOver
let seated_players t = Array.mapi (fun i p -> if occupied t i then p else vacant i) t.game.players

let sitting_out t i =
  match t.seats.(i) with Some c -> c.clock.sitting_out | None -> false

let distance origin i = (i + capacity - origin) mod capacity

(* Advance from the last actual big blind, not the last button. Otherwise a
   skipped player can be jumped forever when a three-way table goes heads up.
   Previewing the next deal must never charge a seat or advance its debt. *)
let deal_plan t =
  let funded i = occupied t i && t.game.players.(i).chips > 0 in
  let active i = funded i && not (sitting_out t i) in
  let queued i = funded i && (Option.get t.seats.(i)).clock.returning <> PokerClock.Away in
  let n = Array.fold_left (fun n i -> if active i then n + 1 else n) 0 seating in
  let find direction origin accepts =
    let rec loop step =
      if step > capacity then None else
      let i = (origin + capacity + direction * step) mod capacity in
      if accepts i then Some i else loop (step + 1) in
    loop 1 in
  let previous origin accepts = Option.get (find (-1) origin accepts) in
  let entries = Array.init capacity (fun i -> if active i then PokerEngine.Play else PokerEngine.Skip) in
  if n = 0 then None
  else if t.game.handNumber = 0 then
    (* A refreshing guest keeps their lobby seat briefly. Don't post a
       blind or deal to that seat before the new socket has attached. *)
    if n < 2 || Array.exists (function Some c -> not c.online | None -> false) t.seats
    then None
    else Option.map (fun button -> { PokerEngine.button; entries }) (find 1 t.game.dealer active)
  else
    (* With only one opponent left, the returning player can take the BB
       immediately; there is no intervening hand that could move it along. *)
    let next i = queued i || (n >= 2 && active i) in
    Option.map (fun big ->
        entries.(big) <- PokerEngine.Play;
        let playing i = entries.(i) <> PokerEngine.Skip in
        let small = previous big playing in
        let button () = let i = previous small playing in if i = big then small else i in
        let boundary = distance big (button ()) in
        Array.iteri (fun i -> function
            | Some c when funded i && c.clock.returning = PokerClock.Post
                          && i <> big && distance big i < boundary ->
                entries.(i) <- PokerEngine.Post c.clock.missed
            | _ -> ()) t.seats;
        { PokerEngine.button = button (); entries }) (find 1 t.game.bigBlind next)

let can_deal t = between_hands t && Option.is_some (deal_plan t)

let iter t f = Array.iteri (fun i -> Option.iter (f i)) t.seats

(* A reserved but disconnected host cannot strand the other players
   between hands. Delegate until the host reconnects, without changing
   ownership or writing a second checkpoint on transport loss. *)
let acting_host t =
  let online i = match t.seats.(i) with Some c -> c.online | None -> false in
  if online t.host then t.host
  else Option.value (Array.find_opt online seating) ~default:t.host

let projection t i =
  let c = Option.get t.seats.(i) in
  let clock = Option.bind t.game.currentPlayer (fun j -> Option.map (fun c -> c.clock) t.seats.(j)) in
  let room = `Assoc [ "code", `String t.code; "host", `Bool (i = acting_host t);
                      "players", `Int (count t); "canDeal", `Bool (can_deal t) ] in
  let sitting_out = Array.to_list seating |> List.filter (sitting_out t)
                    |> List.map (fun j -> (j + capacity - i) mod capacity) in
  let blind = `Assoc [ "owed", `Int c.clock.missed; "choice", `String (PokerClock.choice c.clock) ] in
  PokerProtocol.state_event ~room ?clock ~blind ~sitting_out (perspective t.game i)

let broadcast ?only t =
  iter t (fun i c ->
      if c.online && (Option.is_none only || only = Some i) then
        c.send (State (projection t i)))

let publish t notify =
  (* Start the acting player's clock before snapshotting or notifying observers. *)
  iter t (fun i c ->
      (* Resuming before the blind arrives does not join a hand in progress
         or earn time-bank credit for a hand the seat was never dealt. *)
      if Array.length t.game.players.(i).holeCards = 0 then
        PokerClock.observe c.clock ~playing:false ~acting:false
      else PokerProtocol.observe_turn c.clock t.game i);
  match t.persist with
  | Some persist -> persist notify
  | None -> t.revision <- t.revision + 1; notify ()

(* A departed seat cannot block a later turn. An already all-in player stays
   eligible for the pot. Vacated seats are removed before the next deal. *)
let rec commit t (game : game) =
  match game.currentPlayer with
  | Some i when not (occupied t i) || sitting_out t i ->
      Result.bind (PokerEngine.applyAction ~paced:true game i Fold) (commit t)
  | _ ->
      t.game <- game;
      publish t (fun () -> broadcast t);
      if Option.is_none t.persist then Option.iter t.after_hand (automatic t);
      Ok ()

and automatic t =
  let game = t.game in
  let current () = not t.disposed && t.game == game in
  if PokerEngine.isRunout game then
    Some (fun () ->
        if current () && count t >= 2 then
          ignore (commit t (PokerEngine.advanceStreet ~paced:true game)))
  else if game.handOver && can_deal t then
    Some (fun () -> if current () && can_deal t then ignore (deal t))
  else None

and deal t =
  let game = { t.game with players = seated_players t } in
  match deal_plan t with
  | None -> Error "At least two available players are needed to deal."
  | Some plan ->
      Result.bind (PokerEngine.dealHand ~paced:true ~plan ~requireSeatZero:false game) (fun next ->
          let small = PokerEngine.smallBlindAmount and big = PokerEngine.bigBlindAmount in
          iter t (fun i c ->
              if plan.entries.(i) <> PokerEngine.Skip then PokerClock.reset_blinds c.clock
              else if game.players.(i).chips > 0 && game.handNumber > 0 then begin
                (* The previous BB owes its SB next, as does a seat passed
                   for the BB last hand. Each blind is due at most once. *)
                let owed = c.clock.missed in
                let sb = i = game.bigBlind || owed > 0 in
                let bb = owed >= big || (i <> game.bigBlind &&
                    distance game.bigBlind i < distance game.bigBlind next.bigBlind) in
                c.clock.missed <- (if sb then small else 0) + (if bb then big else 0)
              end);
          commit t next)

let sit table seat connection =
  table.seats.(seat) <- Some connection;
  table.game <- lobby table;
  publish table (fun () -> broadcast table);
  Ok { table; seat }

let create ~after_hand ~code ~seats ~host ~game =
  { code; after_hand; seats; host; game; persist = None; disposed = false; revision = 0; identity = None; serial = Lwt_mutex.create () }

let host_with setup ~after_hand ~code ~send ~clock =
  if Hashtbl.mem tables code then Error "Could not open a table. Please try again."
  else
    let table = create ~code ~after_hand ~seats:(Array.make capacity None) ~host:0 ~game:(PokerEngine.createGame ()) in
    setup table;
    Hashtbl.add tables code table;
    sit table 0 { send; clock; online = true }

let host = host_with ignore

let join ~code ~send ~clock =
  match Hashtbl.find_opt tables code with
  | None -> Error "This table link has expired. Ask the host for a new invite."
  | Some t when t.game.handNumber <> 0 -> Error "Play has started. Ask the host to reopen the lobby."
  | Some t ->
      match Array.find_opt (fun i -> not (occupied t i)) seating with
      | None -> Error "This table is full."
      | Some seat -> sit t seat { send; clock; online = true }

let play t seat clock action =
  Result.bind (PokerEngine.applyAction ~paced:true t.game seat action) (fun next ->
      PokerClock.finish_turn clock;
      commit t next)

let timeout { table = t; seat } =
  match t.seats.(seat) with
  | Some c when not t.disposed && t.game.currentPlayer = Some seat ->
      c.clock.sitting_out <- true;
      play t seat c.clock Fold
  | _ -> Error "This turn has ended."

let handle_connected t seat (clock : PokerClock.t) intent =
  match intent with
  | PokerProtocol.Time id ->
      if t.game.currentPlayer = Some seat && PokerClock.extend clock id then begin
        publish t (fun () ->
            iter t (fun i c -> c.send (Clock (PokerProtocol.clock_event ~owner:(i = seat) clock))));
        Ok ()
      end else Error "Extra time is not available."
  | Resume | Return _ when not clock.sitting_out -> Error "You are already playing."
  | Resume when clock.missed > 0 -> Error "Choose whether to wait for the big blind or post."
  | Return _ when clock.missed = 0 -> Error "No missed blinds. Resume instead."
  | Resume | Return _ ->
      let paused = t.game.handOver && not (can_deal t) in
      (match intent with
       | Return post -> clock.returning <- (if post then Post else Wait)
       | _ -> PokerClock.reset_blinds clock);
      if paused then commit t t.game else (publish t (fun () -> broadcast t); Ok ())
  | Act action -> play t seat clock action
  | Deal | Restart when seat <> acting_host t -> Error "Only the host can deal or reopen the lobby."
  | Deal | Restart when not (between_hands t) -> Error "Finish the hand first."
  | Deal -> deal t
  | Restart ->
      (* The acting host may be reopening while the owner is offline.
         The new lobby must never point at a vacated host seat. *)
      t.host <- seat;
      iter t (fun i c -> if not c.online then t.seats.(i) <- None);
      commit t (lobby t)
  | Set_mode _ -> Error "Private tables have human players only."
  | Host | Join _ | Leave | Restore _ | Replay _ -> Error "Leave this table first."

let handle { table = t; seat } intent =
  match t.seats.(seat) with
  | Some c when c.online && not t.disposed -> handle_connected t seat c.clock intent
  | _ -> Error "This seat is not connected."

let depart t seat c =
  PokerClock.observe c.clock ~playing:false ~acting:false;
  PokerClock.reset_blinds c.clock;
  t.seats.(seat) <- None;
  match Array.find_opt (occupied t) seating with
  | None ->
      (* Explicitly leaving the last lobby seat revokes its credential.
         Disposing an unviewed table on socket loss does not. *)
      dispose t;
      Option.iter (fun persist -> persist ignore) t.persist
  | Some next ->
      if seat = t.host then begin
        let online i = match t.seats.(i) with Some c -> c.online | None -> false in
        t.host <- Option.value (Array.find_opt online seating) ~default:next
      end;
      let game =
        if t.game.handNumber = 0 || count t = 1 then lobby t
        else PokerEngine.addHistory t.game (t.game.players.(seat).name ^ " left the table.")
      in
      match commit t game with
      | Ok () -> ()
      | Error _ -> ignore (commit t (lobby t))

let leave { table = t; seat } =
  if not t.disposed then Option.iter (depart t seat) t.seats.(seat)
