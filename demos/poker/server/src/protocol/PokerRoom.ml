open PokerTypes

(* Each browser has one socket, which holds its membership. All mutations run
   synchronously on the Dream event loop. [send] only queues serialized text. *)
type connection = { send : string -> unit; clock : PokerClock.t }

type table = {
  code : string;
  after_hand : (unit -> unit) -> unit;
  seats : connection option array;
  mutable host : int;
  mutable game : game;
}

type member = { table : table; seat : int }

let tables : (string, table) Hashtbl.t = Hashtbl.create 16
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
      if occupied t i then players.(i) <- PokerEngine.makePlayer i ("Player " ^ string_of_int (n + 1))) seating;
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

let can_deal t =
  between_hands t && PokerEngine.fundedCount { t.game with players = seated_players t } >= 2
  && Array.exists (fun i -> occupied t i && not (sitting_out t i) && t.game.players.(i).chips > 0) seating

let iter t f = Array.iteri (fun i -> Option.iter (f i)) t.seats

let broadcast t =
  let players = count t in
  let can_deal = can_deal t in
  (* Start the acting player's clock before notifying any observer. *)
  iter t (fun i c -> PokerProtocol.observe_turn c.clock t.game i);
  let clock = Option.bind t.game.currentPlayer (fun i -> Option.map (fun c -> c.clock) t.seats.(i)) in
  let away = Array.to_list seating |> List.filter (sitting_out t) in
  iter t (fun i c ->
      let room = `Assoc [ "code", `String t.code; "host", `Bool (i = t.host);
                          "players", `Int players; "canDeal", `Bool can_deal ] in
      let sitting_out = List.map (fun j -> (j + capacity - i) mod capacity) away in
      c.send (PokerProtocol.state_message ~room ?clock ~sitting_out (perspective t.game i)))

(* A departed seat cannot block a later turn. An already all-in player stays
   eligible for the pot. Vacated seats are removed before the next deal. *)
let rec commit t (game : game) =
  match game.currentPlayer with
  | Some i when not (occupied t i) || sitting_out t i ->
      Result.bind (PokerEngine.applyAction ~paced:true game i Fold) (commit t)
  | _ ->
      t.game <- game;
      broadcast t;
      (* One timer for the whole table, never one per socket. Each commit
         replaces the game record. A lobby reset, early deal or departure
         therefore invalidates this callback, even if hand numbers repeat. *)
      if PokerEngine.isRunout game then
        t.after_hand (fun () ->
            if t.game == game && count t >= 2 then
              ignore (commit t (PokerEngine.advanceStreet ~paced:true game)))
      else if game.handOver && can_deal t then
        t.after_hand (fun () ->
            if t.game == game && can_deal t then ignore (deal t));
      Ok ()

and deal t =
  let game = { t.game with players = seated_players t } in
  Result.bind (PokerEngine.dealHand ~paced:true ~requireSeatZero:false game) (commit t)

let sit table seat connection =
  table.seats.(seat) <- Some connection;
  table.game <- lobby table;
  broadcast table;
  Ok { table; seat }

let host ~after_hand ~code ~send ~clock =
  if Hashtbl.mem tables code then Error "Could not open a table. Please try again."
  else
    let table = { code; after_hand; seats = Array.make capacity None; host = 0; game = PokerEngine.createGame () } in
    Hashtbl.add tables code table;
    sit table 0 { send; clock }

let join ~code ~send ~clock =
  match Hashtbl.find_opt tables code with
  | None -> Error "This table link has expired. Ask the host for a new invite."
  | Some t when t.game.handNumber <> 0 -> Error "Play has started. Ask the host to reopen the lobby."
  | Some t ->
      match Array.find_opt (fun i -> not (occupied t i)) seating with
      | None -> Error "This table is full."
      | Some seat -> sit t seat { send; clock }

let play t seat clock action =
  Result.bind (PokerEngine.applyAction ~paced:true t.game seat action) (fun next ->
      PokerClock.finish_turn clock;
      commit t next)

let timeout { table = t; seat } =
  match t.seats.(seat) with
  | Some c when t.game.currentPlayer = Some seat ->
      c.clock.sitting_out <- true;
      play t seat c.clock Fold
  | _ -> Error "This turn has ended."

let handle { table = t; seat } intent =
  let { clock; _ } = Option.get t.seats.(seat) in
  match intent with
  | PokerProtocol.Time id ->
      if t.game.currentPlayer = Some seat && PokerClock.extend clock id then begin
        iter t (fun i c -> c.send (PokerProtocol.clock_message ~owner:(i = seat) clock));
        Ok ()
      end else Error "Extra time is not available."
  | Resume when clock.sitting_out ->
      let paused = t.game.handOver && not (can_deal t) in
      clock.sitting_out <- false;
      if paused then commit t t.game else (broadcast t; Ok ())
  | Resume -> Error "You are already playing."
  | Act action -> play t seat clock action
  | Deal | Restart when seat <> t.host -> Error "Only the host can deal or reopen the lobby."
  | Deal | Restart when not (between_hands t) -> Error "Finish the hand first."
  | Deal -> deal t
  | Restart -> commit t (lobby t)
  | Set_mode _ -> Error "Private tables have human players only."
  | Host | Join _ | Leave -> Error "Leave this table first."

let leave { table = t; seat } =
  Option.iter (fun c ->
      PokerClock.observe c.clock ~playing:false ~acting:false;
      c.clock.sitting_out <- false) t.seats.(seat);
  t.seats.(seat) <- None;
  match Array.find_opt (occupied t) seating with
  | None -> Hashtbl.remove tables t.code
  | Some next ->
      if seat = t.host then t.host <- next;
      let game =
        if t.game.handNumber = 0 || count t = 1 then lobby t
        else PokerEngine.addHistory t.game (t.game.players.(seat).name ^ " left the table.")
      in
      match commit t game with
      | Ok () -> ()
      | Error _ -> t.game <- lobby t; broadcast t
