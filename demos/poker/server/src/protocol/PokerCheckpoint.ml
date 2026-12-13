(* Private, server-only state. Never include the offending value in an error. *)
open PokerTypes

let invalid () = invalid_arg "Invalid poker checkpoint"
let require condition = if not condition then invalid ()

(* Each caller reads every required key. Together with the exact field count
   this also rejects duplicate and unsupported fields, independent of order. *)
let fields count (json : Yojson.Safe.t) =
  match json with
  | `Assoc pairs when List.length pairs = count ->
      fun name -> (match List.assoc_opt name pairs with Some v -> v | None -> invalid ())
  | _ -> invalid ()

let integer = function `Int n -> n | _ -> invalid ()
let text = function `String s -> s | _ -> invalid ()
let boolean = function `Bool b -> b | _ -> invalid ()
let optional decode = function `Null -> None | value -> Some (decode value)
let bounded low high value =
  let n = integer value in
  require (low <= n && n <= high);
  n

let array limit decode = function
  | `List values when List.length values <= limit -> Array.map decode (Array.of_list values)
  | _ -> invalid ()

let seat = bounded 0 (PokerEngine.playerCount - 1)
let chips = bounded 0 (PokerEngine.playerCount * PokerEngine.startingChips)

let card_of_json json : card =
  let get = fields 2 json in
  let suit = match text (get "suit") with
    | "clubs" -> Clubs | "diamonds" -> Diamonds | "hearts" -> Hearts | "spades" -> Spades
    | _ -> invalid () in
  { rank = bounded 2 14 (get "rank"); suit }

let player_of_json json : player =
  let get = fields 13 json in
  let holeCards = array 2 card_of_json (get "holeCards") in
  require (integer (get "holeCardCount") = Array.length holeCards);
  { id = seat (get "id"); name = text (get "name"); chips = chips (get "chips");
    holeCards; folded = boolean (get "folded"); allIn = boolean (get "allIn");
    busted = boolean (get "busted"); committed = chips (get "committed");
    streetCommitted = chips (get "streetCommitted"); hasActed = boolean (get "hasActed");
    canRaise = boolean (get "canRaise"); lastAction = text (get "lastAction") }

let validate (game : game) =
  let lobby = game.street = Lobby in
  let board_size = match game.street with
    | Lobby | Preflop -> 0 | Flop -> 3 | Turn -> 4 | River | Showdown -> 5 in
  require (lobby = (game.handNumber = 0));
  require (Array.length game.board = board_size);
  require (Array.length game.players = PokerEngine.playerCount);
  Array.iteri (fun i (p : player) ->
      require (p.id = i && p.streetCommitted <= p.committed);
      let skipped = p.folded && p.chips > 0 && p.committed = 0 && not p.allIn
                    && Array.length p.holeCards = 0 in
      require (Array.length p.holeCards = (if lobby || p.busted || skipped then 0 else 2))) game.players;
  require (game.deadPot = 0 || (not lobby && not game.handOver));
  if lobby then
    require (game.deck = [||] && game.nextCard = 0 && not game.handOver && game.currentPlayer = None)
  else begin
    require (Array.length game.deck = 52 && game.rngSeed > 0);
    require (List.length (List.sort_uniq compare (Array.to_list game.deck)) = 52);
    require (game.smallBlind <> game.bigBlind);
    List.iter (fun i -> require (Array.length game.players.(i).holeCards = 2))
      [game.dealer; game.smallBlind; game.bigBlind];
    require (game.street <> Showdown || game.handOver);
    (match game.currentPlayer with
     | Some i -> require (not game.handOver && PokerEngine.canAct game.players.(i))
     | None -> require (game.handOver || PokerEngine.isRunout game));
    (* The deck is retained in full. Check both private rounds and the board
       against its prefix so no missing or substituted card can be resumed. *)
    let cursor = ref 0 in
    let drawn card = require (game.deck.(!cursor) = card); incr cursor in
    for round = 0 to 1 do
      for offset = 1 to PokerEngine.playerCount do
        let p = game.players.((game.dealer + offset) mod PokerEngine.playerCount) in
        if Array.length p.holeCards > 0 then drawn p.holeCards.(round)
      done
    done;
    Array.iter drawn game.board;
    require (game.nextCard = !cursor)
  end

let game_of_json (json : Yojson.Safe.t) : game =
  let get = fields 18 json in
  let street = match text (get "street") with
    | "lobby" -> Lobby | "preflop" -> Preflop | "flop" -> Flop
    | "turn" -> Turn | "river" -> River | "showdown" -> Showdown
    | _ -> invalid () in
  let game =
    { players = array PokerEngine.playerCount player_of_json (get "players");
      dealer = seat (get "dealer"); smallBlind = seat (get "smallBlind");
      bigBlind = seat (get "bigBlind"); currentPlayer = optional seat (get "currentPlayer");
      currentBet = chips (get "currentBet"); minRaise = chips (get "minRaise"); street;
      board = array 5 card_of_json (get "board"); deck = array 52 card_of_json (get "deck");
      nextCard = bounded 0 52 (get "nextCard"); handNumber = bounded 0 (max_int - 1) (get "handNumber");
      handOver = boolean (get "handOver"); awardedPot = chips (get "awardedPot");
      deadPot = bounded 0 ((PokerEngine.playerCount - 2) * PokerEngine.smallBlindAmount) (get "deadPot");
      history = array PokerEngine.historyLimit text (get "history"); result = text (get "result");
      rngSeed = integer (get "rngSeed") } in
  validate game;
  game

(* Keep the full reservation, not just its unspent portion: finish_turn debits
   elapsed extra time exactly once, including time spent disconnected. *)
let clock_json ~wall_ms (clock : PokerClock.t) : Yojson.Safe.t =
  let now = clock.now () in
  PokerClock.accrue clock now;
  let turn = match clock.turn with
    | None -> `Null
    | Some v ->
        `Assoc [ "id", `Int v.id; "regularEndMs", `Int (wall_ms + (v.regular_end - now));
                 "extraMs", `Int v.extra ] in
  `Assoc [ "savedMs", `Int wall_ms; "serial", `Int clock.serial; "turn", turn;
           "bankMs", `Int clock.bank; "refillInMs", `Int clock.refill_in;
           "playing", `Bool clock.playing; "sittingOut", `Bool clock.sitting_out;
           "missed", `Int clock.missed; "choice", `String (PokerClock.choice clock) ]

let clock_of_json ~wall_ms ~now (json : Yojson.Safe.t) : PokerClock.t =
  let get = fields 9 json in
  let saved = bounded 0 (max_int / 4) (get "savedMs") in
  let serial = bounded 0 (max_int - 1) (get "serial") in
  let bank = bounded 0 PokerClock.capacity (get "bankMs") in
  let refill_in = bounded 0 (PokerClock.cooldown_ms + PokerClock.refill_ms) (get "refillInMs") in
  let playing = boolean (get "playing") and sitting_out = boolean (get "sittingOut") in
  let missed = integer (get "missed") in
  let small = PokerEngine.smallBlindAmount and big = PokerEngine.bigBlindAmount in
  require (missed = 0 || (sitting_out && List.mem missed [small; big; small + big]));
  let returning = match text (get "choice") with
    | "active" when not sitting_out -> PokerClock.Away
    | "away" when sitting_out -> Away
    | "wait" when missed > 0 -> Wait
    | "post" when missed > 0 -> Post
    | _ -> invalid () in
  (* A new lease and refill baseline, but no new turn or bank credits. *)
  let clock = PokerClock.create now in
  let decode_turn json : PokerClock.turn =
    let field = fields 3 json in
    let id = integer (field "id") in
    require (id > 0 && id = serial && playing && not sitting_out);
    let extra = bounded 0 bank (field "extraMs") in
    let ending = bounded (-max_int / 4) (saved + PokerClock.turn_ms) (field "regularEndMs") in
    (* A backwards wall-clock adjustment must not extend a turn. *)
    let regular_end = clock.updated + (ending - max saved wall_ms) in
    { id; regular_end; extra } in
  let turn = optional decode_turn (get "turn") in
  { clock with serial; turn; bank; refill_in; playing; sitting_out; missed; returning }
