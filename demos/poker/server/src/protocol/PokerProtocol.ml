open PokerTypes

let protocol_version = 1
let max_intent_bytes = 4096

type opponent_mode = Jev | Local

type intent =
  | Host
  | Join of string
  | Leave
  | Deal
  | Restart
  | Resume
  | Return of bool (* true: post missed blinds; false: wait for the big blind *)
  | Time of int
  | Set_mode of opponent_mode
  | Act of action
  | Restore of string
  | Replay of int * int

let suit_name = function
  | Clubs -> "clubs"
  | Diamonds -> "diamonds"
  | Hearts -> "hearts"
  | Spades -> "spades"

let street_name = function
  | Lobby -> "lobby"
  | Preflop -> "preflop"
  | Flop -> "flop"
  | Turn -> "turn"
  | River -> "river"
  | Showdown -> "showdown"

let card_json card =
  `Assoc [ ("rank", `Int card.rank); ("suit", `String (suit_name card.suit)) ]

let cards_json cards = `List (Array.to_list (Array.map card_json cards))

(* Only a native snapshot may contain the deck, RNG or folded opponents.
   The solo debugging view changes which live hands are visible, nothing else. *)
type view = Native_snapshot | Normal | Solo_face_up

let player_json ~view ~game index (player : player) =
  let reveal =
    view = Native_snapshot || index = PokerEngine.humanIndex
    || ((view = Solo_face_up || PokerEngine.isRunout game || (game.handOver && game.street = Showdown))
        && not player.folded && not player.busted)
  in
  `Assoc
    [ ("id", `Int player.id);
      ("name", `String player.name);
      ("chips", `Int player.chips);
      ("holeCards", if reveal then cards_json player.holeCards else `List []);
      ("holeCardCount", `Int (Array.length player.holeCards));
      ("folded", `Bool player.folded);
      ("allIn", `Bool player.allIn);
      ("busted", `Bool player.busted);
      ("committed", `Int player.committed);
      ("streetCommitted", `Int player.streetCommitted);
      ("hasActed", `Bool player.hasActed);
      ("canRaise", `Bool player.canRaise);
      ("lastAction", `String player.lastAction) ]

let game_json ~view (game : game) =
  let public = view <> Native_snapshot in
  `Assoc
    [ ("players", `List (Array.to_list (Array.mapi (player_json ~view ~game) game.players)));
      ("dealer", `Int game.dealer);
      ("smallBlind", `Int game.smallBlind);
      ("bigBlind", `Int game.bigBlind);
      ("currentPlayer", match game.currentPlayer with Some index -> `Int index | None -> `Null);
      ("currentBet", `Int game.currentBet);
      ("minRaise", `Int game.minRaise);
      ("street", `String (street_name game.street));
      ("board", cards_json game.board);
      ("deck", if public then `List [] else cards_json game.deck);
      ("nextCard", `Int (if public then 0 else game.nextCard));
      ("handNumber", `Int game.handNumber);
      ("handOver", `Bool game.handOver);
      ("awardedPot", `Int game.awardedPot);
      ("deadPot", `Int game.deadPot);
      ("history", `List (Array.to_list (Array.map (fun entry -> `String entry) game.history)));
      ("result", `String game.result);
      ("rngSeed", `Int (if public then 0 else game.rngSeed)) ]

let public_game_json game = game_json ~view:Normal game

(* The private checkpoint and stale-work guard are deliberately separate
   from every message constructor sent to a browser. *)
let native_snapshot game = Yojson.Safe.to_string (game_json ~view:Native_snapshot game)

let envelope kind fields = `Assoc (("version", `Int protocol_version) :: ("type", `String kind) :: fields)
let message json = Yojson.Safe.to_string json

let clock_json ~owner (clock : PokerClock.t) =
  let now = clock.now () in
  PokerClock.accrue clock now;
  match clock.turn with
  | None -> `Null
  | Some v when not owner ->
      `Assoc [ "remainingMs", `Int (max 0 (PokerClock.deadline v - now)) ]
  | Some v ->
      `Assoc [ "turn", `Int v.id;
               "regularMs", `Int (max 0 (v.regular_end - now));
               "remainingMs", `Int (max 0 (PokerClock.deadline v - now));
               "bankMs", `Int (clock.bank - min v.extra (max 0 (now - v.regular_end)));
               "reservedMs", `Int (min v.extra (max 0 (PokerClock.deadline v - now)));
               "refillMs", `Int clock.refill_in ]

type delivery =
  | State of Yojson.Safe.t
  | Clock of Yojson.Safe.t
  | Credential of string option
  | Archive of Yojson.Safe.t
  | Replay_result of Yojson.Safe.t
  | Notice of string
  | Quarantine

let clock_event ~owner clock = envelope "clock" [ "clock", clock_json ~owner clock ]

let clock_message ~owner clock =
  message (clock_event ~owner clock)

let state_event ?room ?clock ?(blind = `Null) ?(sitting_out = []) ?(cards_face_up = false) game =
  let view = if cards_face_up && Option.is_none room then Solo_face_up else Normal in
  let fields = [ ("game", game_json ~view game);
                 ("sittingOut", `List (List.map (fun i -> `Int i) sitting_out)) ] in
  let fields = if blind = `Null then fields else ("blind", blind) :: fields in
  let fields = match clock with
    | None -> fields
    | Some c -> ("clock", clock_json ~owner:(game.currentPlayer = Some 0) c) :: fields in
  envelope "state" (match room with None -> fields | Some data -> ("room", data) :: fields)

let state_message ?room ?clock ?blind ?sitting_out ?cards_face_up game =
  message (state_event ?room ?clock ?blind ?sitting_out ?cards_face_up game)

let observe_turn clock (game : game) seat =
  PokerClock.observe clock
    ~playing:(game.handNumber > 0 && not game.handOver && not game.players.(seat).busted)
    ~acting:(not game.handOver && game.currentPlayer = Some seat)

let mode_name = function Jev -> "jev" | Local -> "local"

let status_event ?(persistent = false) ~available ~model ~show_jev_decisions mode =
  (envelope "status"
       [ ("persistent", `Bool persistent);
         ("available", `Bool available);
         ("showJevDecisions", `Bool (available && show_jev_decisions));
         ("model", `String model);
         ("opponentMode", `String (mode_name mode)) ])

let status_message ?persistent ~available ~model ~show_jev_decisions mode =
  message (status_event ?persistent ~available ~model ~show_jev_decisions mode)

let thinking_event ~seat ~hand_number ~street ~model =
    (envelope "thinking"
       [ ("seat", `Int seat);
         ("handNumber", `Int hand_number);
         ("street", `String (street_name street));
         ("model", `String model) ])

let thinking_message ~seat ~hand_number ~street ~model =
  message (thinking_event ~seat ~hand_number ~street ~model)

let jev_decision_event ?timing ~seat ~hand_number ~street ~action_label decision =
  let fields =
    [ "seat", `Int seat; "handNumber", `Int hand_number;
      "street", `String (street_name street); "actionLabel", `String action_label;
      "decision", JevDecision.decision_to_json decision ]
  in
  let fields = match timing with
    | None -> fields
    | Some (request_ms, pacing_ms) ->
        ("requestMs", `Int request_ms) :: ("pacingMs", `Int pacing_ms) :: fields
  in
  envelope "jevDecision" fields

let jev_decision_message ?timing ~seat ~hand_number ~street ~action_label decision =
  message (jev_decision_event ?timing ~seat ~hand_number ~street ~action_label decision)

let error_message text = message (envelope "error" [ ("message", `String text) ])

let strip_trailing_slash value =
  let length = String.length value in
  if length > 0 && value.[length - 1] = '/' then String.sub value 0 (length - 1) else value

let origin_allowed ~origin ~host =
  match origin, host with
  | None, _ -> true
  | Some _, None -> false
  | Some origin, Some host ->
      let origin = String.lowercase_ascii (strip_trailing_slash origin) in
      let host = String.lowercase_ascii host in
      if origin = "http://" ^ host || origin = "https://" ^ host then true
      else if String.ends_with ~suffix:":80" host then
        origin = "http://" ^ String.sub host 0 (String.length host - 3)
      else if String.ends_with ~suffix:":443" host then
        origin = "https://" ^ String.sub host 0 (String.length host - 4)
      else false

let personality index =
  match index mod 3 with 0 -> "cautious" | 1 -> "balanced" | _ -> "assertive"

let jev_card (card : PokerTypes.card) : JevDecision.card =
  { rank = card.rank; suit = suit_name card.suit }

let decision_request (game : game) index =
  let acting = game.players.(index) in
  let options = PokerEngine.legalOptions game index in
  let acting_player : JevDecision.acting_player =
    { seat = index;
      hole_cards = Array.to_list (Array.map jev_card acting.holeCards);
      stack = acting.chips;
      street_committed = acting.streetCommitted;
      total_committed = acting.committed;
      personality = personality index }
  in
  let players =
    Array.to_list
      (Array.map
         (fun (player : player) ->
            JevDecision.
              { seat = player.id;
                name = player.name;
                stack = player.chips;
                street_committed = player.streetCommitted;
                total_committed = player.committed;
                folded = player.folded;
                all_in = player.allIn;
                busted = player.busted;
                has_acted = player.hasActed;
                can_raise = player.canRaise;
                last_action = player.lastAction })
         game.players)
  in
  let snapshot : JevDecision.snapshot =
    { hand_number = game.handNumber;
      acting_seat = index;
      street = street_name game.street;
      pot = PokerEngine.potTotal game;
      current_bet = game.currentBet;
      min_raise = game.minRaise;
      dealer = game.dealer;
      small_blind = game.smallBlind;
      big_blind = game.bigBlind;
      board = Array.to_list (Array.map jev_card game.board);
      acting_player;
      players;
      history = Array.to_list game.history }
  in
  let legal_options : JevDecision.legal_options =
    { can_fold = options.canFold;
      can_check = options.canCheck;
      can_call = options.canCall;
      call_amount = options.callAmount;
      can_bet = options.canBet;
      min_bet = options.minBet;
      max_bet = options.maxBet;
      can_raise = options.canRaise;
      min_raise_to = options.minRaiseTo;
      max_raise_to = options.maxRaiseTo;
      can_all_in = options.canAllIn }
  in
  JevDecision.{ snapshot; legal_options }

let action_of_decision (decision : JevDecision.decision) =
  match decision.kind, decision.amount with
  | "fold", None -> Ok Fold
  | "check", None -> Ok Check
  | "call", None -> Ok Call
  | "bet", Some amount -> Ok (Bet amount)
  | "raise", Some amount -> Ok (RaiseTo amount)
  | "all_in", None -> Ok AllIn
  | _ -> Error "Jev returned an incomplete poker action."

(* Settling a hand or starting the next street replaces lastAction. Label
   the validated play from the pre-action price, not the resulting board. *)
let decision_label (request : JevDecision.request) = function
  | Fold -> "Fold"
  | Check -> "Check"
  | Call -> Printf.sprintf "Call %d" request.legal_options.call_amount
  | Bet n -> Printf.sprintf "Bet %d" n
  | RaiseTo n -> Printf.sprintf "Raise to %d" n
  | AllIn -> Printf.sprintf "All-in %d" request.snapshot.acting_player.stack

let invalid reason = Error ("Invalid poker stream message: " ^ reason)

let exact_fields allowed fields =
  List.length fields = List.length allowed
  && List.for_all (fun name -> List.mem_assoc name fields) allowed

let string_field name fields =
  match List.assoc_opt name fields with Some (`String value) -> Ok value | _ -> invalid (name ^ " must be a string")

let int_field name fields =
  match List.assoc_opt name fields with Some (`Int value) -> Ok value | _ -> invalid (name ^ " must be an integer")

let parse_action = function
  | `Assoc fields ->
      let allowed = if List.mem_assoc "amount" fields then [ "kind"; "amount" ] else [ "kind" ] in
      if not (exact_fields allowed fields) then invalid "action has unknown or missing fields"
      else
        (match string_field "kind" fields with
         | Error error -> Error error
         | Ok "fold" when allowed = [ "kind" ] -> Ok Fold
         | Ok "check" when allowed = [ "kind" ] -> Ok Check
         | Ok "call" when allowed = [ "kind" ] -> Ok Call
         | Ok "all_in" when allowed = [ "kind" ] -> Ok AllIn
         | Ok ("bet" as kind) | Ok ("raise" as kind) ->
             (match int_field "amount" fields with
              | Error error -> Error error
              | Ok amount when amount >= 0 -> Ok (if kind = "bet" then Bet amount else RaiseTo amount)
              | Ok _ -> invalid "action amount must not be negative")
         | Ok _ -> invalid "unknown action kind or invalid amount")
  | _ -> invalid "action must be an object"

let parse_frame body =
  if String.length body = 0 || String.length body > max_intent_bytes then
    invalid "message size must be between 1 and 4096 bytes"
  else
    try
      match Yojson.Safe.from_string body with
      | `Assoc ["type", `String "ping"] -> Ok `Ping
      | `Assoc fields ->
          Result.map (fun intent -> `Intent intent) @@
          (match int_field "version" fields with
           | Error error -> Error error
           | Ok version when version <> protocol_version -> invalid "unsupported protocol version"
           | Ok _ ->
               (match string_field "type" fields with
                | Error error -> Error error
                | Ok "restore" when exact_fields [ "version"; "type"; "token" ] fields ->
                    (match string_field "token" fields with
                     | Ok token when String.length token = 43 &&
                         String.for_all (function 'A'..'Z' | 'a'..'z' | '0'..'9' | '-' | '_' -> true | _ -> false) token ->
                         Ok (Restore token)
                     | _ -> invalid "invalid session")
                | Ok "replay" when exact_fields [ "version"; "type"; "number"; "requestId" ] fields ->
                    (match int_field "number" fields, int_field "requestId" fields with
                     | Ok n, Ok r when n > 0 && n <= 2147483647 && r >= 0 && r <= 2147483647 ->
                         Ok (Replay (n, r))
                     | _ -> invalid "invalid replay request")
                | Ok "host" when exact_fields [ "version"; "type" ] fields -> Ok Host
                | Ok "leave" when exact_fields [ "version"; "type" ] fields -> Ok Leave
                | Ok "resume" when exact_fields [ "version"; "type" ] fields -> Ok Resume
                | Ok "return" when exact_fields [ "version"; "type"; "choice" ] fields ->
                    (match string_field "choice" fields with
                     | Ok "post" -> Ok (Return true)
                     | Ok "wait" -> Ok (Return false)
                     | _ -> invalid "choose post or wait")
                | Ok "time" when exact_fields [ "version"; "type"; "turn" ] fields ->
                    (match int_field "turn" fields with
                     | Ok id when id > 0 -> Ok (Time id)
                     | _ -> invalid "invalid turn")
                | Ok "join" when exact_fields [ "version"; "type"; "code" ] fields ->
                    (match string_field "code" fields with
                     | Ok code when String.length code = 24 &&
                         String.for_all (function 'A'..'Z' | 'a'..'z' | '0'..'9' | '-' | '_' -> true | _ -> false) code ->
                         Ok (Join code)
                     | _ -> invalid "invalid table link")
                | Ok "deal" ->
                    if exact_fields [ "version"; "type" ] fields then Ok Deal else invalid "deal has unknown fields"
                | Ok "restart" ->
                    if exact_fields [ "version"; "type" ] fields then Ok Restart else invalid "restart has unknown fields"
                | Ok "mode" ->
                    if not (exact_fields [ "version"; "type"; "mode" ] fields) then invalid "mode has unknown or missing fields"
                    else
                      (match string_field "mode" fields with
                       | Ok "jev" -> Ok (Set_mode Jev)
                       | Ok "local" -> Ok (Set_mode Local)
                       | Ok _ -> invalid "mode must be jev or local"
                       | Error error -> Error error)
                | Ok "action" ->
                    if not (exact_fields [ "version"; "type"; "action" ] fields) then invalid "action intent has unknown or missing fields"
                    else
                      (match List.assoc_opt "action" fields with
                       | Some json -> (match parse_action json with Ok action -> Ok (Act action) | Error error -> Error error)
                       | None -> invalid "missing action")
                | Ok _ -> invalid "unknown message type"))
      | _ -> invalid "message must be an object"
    with Yojson.Json_error _ -> invalid "malformed JSON"

let parse_intent body =
  match parse_frame body with
  | Ok (`Intent intent) -> Ok intent
  | Ok `Ping -> invalid "expected a game intent"
  | Error error -> Error error
