exception Invalid_payload

let invalid () = raise Invalid_payload
let max_chips = 1_000_000_000
let max_body_bytes = 32_768

type card = { rank : int; suit : string }

type acting_player = {
  seat : int;
  hole_cards : card list;
  stack : int;
  street_committed : int;
  total_committed : int;
  personality : string;
}

type public_player = {
  seat : int;
  name : string;
  stack : int;
  street_committed : int;
  total_committed : int;
  folded : bool;
  all_in : bool;
  busted : bool;
  has_acted : bool;
  can_raise : bool;
  last_action : string;
}

type legal_options = {
  can_fold : bool;
  can_check : bool;
  can_call : bool;
  call_amount : int;
  can_bet : bool;
  min_bet : int;
  max_bet : int;
  can_raise : bool;
  min_raise_to : int;
  max_raise_to : int;
  can_all_in : bool;
}

type snapshot = {
  hand_number : int;
  acting_seat : int;
  street : string;
  pot : int;
  current_bet : int;
  min_raise : int;
  dealer : int;
  small_blind : int;
  big_blind : int;
  board : card list;
  acting_player : acting_player;
  players : public_player list;
  history : string list;
}

type request = { snapshot : snapshot; legal_options : legal_options }

type probability = { action : string; value : float }

type decision = {
  kind : string;
  model_choice : string;
  adjustment : string option;
  amount : int option;
  model : string;
  confidence : float;
  probabilities : probability list;
}

let fields allowed = function
  | `Assoc fields ->
      if
        List.length fields <> List.length allowed
        || not
             (List.for_all
                (fun name -> List.mem_assoc name fields)
                allowed)
      then invalid ();
      fields
  | _ -> invalid ()

let field name fields =
  match List.assoc_opt name fields with Some value -> value | None -> invalid ()

let string_value ?(min_length = 0) ~max_length = function
  | `String value
    when String.length value >= min_length && String.length value <= max_length ->
      value
  | _ -> invalid ()

let string_field ?(min_length = 0) ~max_length name fields =
  field name fields |> string_value ~min_length ~max_length

let int_value ?(minimum = 0) ?(maximum = max_chips) = function
  | `Int value when value >= minimum && value <= maximum -> value
  | _ -> invalid ()

let int_field ?(minimum = 0) ?(maximum = max_chips) name fields =
  field name fields |> int_value ~minimum ~maximum

let bool_field name fields =
  match field name fields with `Bool value -> value | _ -> invalid ()

let list_value = function `List values -> values | _ -> invalid ()
let list_field name fields = field name fields |> list_value

let parse_card = function
  | `Assoc _ as json ->
      let fields = fields [ "rank"; "suit" ] json in
      let rank = int_field ~minimum:2 ~maximum:14 "rank" fields in
      let suit = string_field ~min_length:1 ~max_length:8 "suit" fields in
      if not (List.mem suit [ "clubs"; "diamonds"; "hearts"; "spades" ]) then
        invalid ();
      { rank; suit }
  | _ -> invalid ()

let parse_acting_player json =
  let fields =
    fields
      [ "seat"; "hole_cards"; "stack"; "street_committed"; "total_committed";
        "personality" ]
      json
  in
  let hole_cards = list_field "hole_cards" fields |> List.map parse_card in
  if List.length hole_cards <> 2 then invalid ();
  let personality = string_field ~min_length:1 ~max_length:16 "personality" fields in
  if not (List.mem personality [ "cautious"; "balanced"; "assertive" ]) then
    invalid ();
  {
    seat = int_field ~minimum:1 ~maximum:5 "seat" fields;
    hole_cards;
    stack = int_field "stack" fields;
    street_committed = int_field "street_committed" fields;
    total_committed = int_field "total_committed" fields;
    personality;
  }

let parse_public_player json =
  let fields =
    fields
      [ "seat"; "name"; "stack"; "street_committed"; "total_committed";
        "folded"; "all_in"; "busted"; "has_acted"; "can_raise"; "last_action" ]
      json
  in
  {
    seat = int_field ~maximum:5 "seat" fields;
    name = string_field ~min_length:1 ~max_length:32 "name" fields;
    stack = int_field "stack" fields;
    street_committed = int_field "street_committed" fields;
    total_committed = int_field "total_committed" fields;
    folded = bool_field "folded" fields;
    all_in = bool_field "all_in" fields;
    busted = bool_field "busted" fields;
    has_acted = bool_field "has_acted" fields;
    can_raise = bool_field "can_raise" fields;
    last_action = string_field ~max_length:80 "last_action" fields;
  }

let parse_legal_options json =
  let fields =
    fields
      [ "can_fold"; "can_check"; "can_call"; "call_amount"; "can_bet";
        "min_bet"; "max_bet"; "can_raise"; "min_raise_to"; "max_raise_to";
        "can_all_in" ]
      json
  in
  let options =
    {
      can_fold = bool_field "can_fold" fields;
      can_check = bool_field "can_check" fields;
      can_call = bool_field "can_call" fields;
      call_amount = int_field "call_amount" fields;
      can_bet = bool_field "can_bet" fields;
      min_bet = int_field "min_bet" fields;
      max_bet = int_field "max_bet" fields;
      can_raise = bool_field "can_raise" fields;
      min_raise_to = int_field "min_raise_to" fields;
      max_raise_to = int_field "max_raise_to" fields;
      can_all_in = bool_field "can_all_in" fields;
    }
  in
  if options.can_bet && options.can_raise then invalid ();
  if not
       (options.can_fold || options.can_check || options.can_call
       || options.can_bet || options.can_raise || options.can_all_in)
  then invalid ();
  if options.can_bet && (options.min_bet <= 0 || options.min_bet > options.max_bet) then invalid ();
  if options.can_raise && (options.min_raise_to <= 0 || options.min_raise_to > options.max_raise_to) then invalid ();
  options

let parse_snapshot json =
  let fields =
    fields
      [ "hand_number"; "acting_seat"; "street"; "pot"; "current_bet";
        "min_raise"; "dealer"; "small_blind"; "big_blind"; "board";
        "acting_player"; "players"; "history" ]
      json
  in
  let street = string_field ~min_length:1 ~max_length:8 "street" fields in
  if not (List.mem street [ "preflop"; "flop"; "turn"; "river" ]) then invalid ();
  let board = list_field "board" fields |> List.map parse_card in
  let expected_board_cards =
    match street with
    | "preflop" -> 0
    | "flop" -> 3
    | "turn" -> 4
    | "river" -> 5
    | _ -> invalid ()
  in
  if List.length board <> expected_board_cards then invalid ();
  let acting_player = field "acting_player" fields |> parse_acting_player in
  let players = list_field "players" fields |> List.map parse_public_player in
  if List.length players <> 6 then invalid ();
  let seats = List.map (fun (player : public_player) -> player.seat) players in
  if List.length (List.sort_uniq compare seats) <> 6 then invalid ();
  let acting_seat = int_field ~minimum:1 ~maximum:5 "acting_seat" fields in
  if acting_player.seat <> acting_seat then invalid ();
  let public_acting =
    List.find_opt (fun (player : public_player) -> player.seat = acting_seat) players
  in
  (match public_acting with
  | Some player
    when player.stack = acting_player.stack
         && player.street_committed = acting_player.street_committed
         && player.total_committed = acting_player.total_committed -> ()
  | _ -> invalid ());
  let visible_cards = board @ acting_player.hole_cards in
  if List.length (List.sort_uniq compare visible_cards) <> List.length visible_cards then
    invalid ();
  let history =
    list_field "history" fields
    |> List.map (string_value ~max_length:180)
  in
  if List.length history > 24 then invalid ();
  let pot = int_field "pot" fields in
  let committed_total =
    List.fold_left
      (fun total (player : public_player) -> total + player.total_committed)
      0 players
  in
  if committed_total <> pot then invalid ();
  {
    hand_number = int_field ~minimum:1 ~maximum:1_000_000_000 "hand_number" fields;
    acting_seat;
    street;
    pot;
    current_bet = int_field "current_bet" fields;
    min_raise = int_field "min_raise" fields;
    dealer = int_field ~maximum:5 "dealer" fields;
    small_blind = int_field ~maximum:5 "small_blind" fields;
    big_blind = int_field ~maximum:5 "big_blind" fields;
    board;
    acting_player;
    players;
    history;
  }

let parse_request body =
  try
    if String.length body > max_body_bytes then invalid ();
    let json = Yojson.Safe.from_string body in
    let root = fields [ "snapshot"; "legal_options" ] json in
    let snapshot = field "snapshot" root |> parse_snapshot in
    let legal_options = field "legal_options" root |> parse_legal_options in
    if snapshot.current_bet = 0 && legal_options.can_raise then invalid ();
    if snapshot.current_bet > 0 && legal_options.can_bet then invalid ();
    Ok { snapshot; legal_options }
  with Invalid_payload | Yojson.Json_error _ ->
    Error "Invalid poker decision payload."

let card_json card =
  `Assoc [ ("rank", `Int card.rank); ("suit", `String card.suit) ]

let public_player_json (player : public_player) =
  `Assoc
    [ ("seat", `Int player.seat);
      ("name", `String player.name);
      ("stack", `Int player.stack);
      ("street_committed", `Int player.street_committed);
      ("total_committed", `Int player.total_committed);
      ("status", `String (if player.busted then "out" else if player.folded then "folded"
                           else if player.all_in then "all-in" else "active")) ]

let position (s : snapshot) =
  if s.acting_seat = s.dealer then
    if s.dealer = s.small_blind then "heads-up button / small blind" else "button"
  else if s.acting_seat = s.small_blind then "small blind"
  else if s.acting_seat = s.big_blind then "big blind"
  else
    (* Skip empty seats, but not players who folded during this hand. *)
    let distance seat = (s.dealer - seat + 6) mod 6 in
    let between = List.filter (fun (p : public_player) ->
        not p.busted && p.seat <> s.dealer && distance p.seat < distance s.acting_seat)
      s.players in
    match List.length between with
    | 0 -> "cutoff"
    | 1 -> "hijack"
    | _ -> "under the gun"

let native_card (card : card) : PokerTypes.card =
  let suit = match card.suit with
    | "clubs" -> PokerTypes.Clubs | "diamonds" -> Diamonds
    | "hearts" -> Hearts | "spades" -> Spades | _ -> invalid ()
  in
  { rank = card.rank; suit }

let holding snapshot =
  match snapshot.acting_player.hole_cards with
  | [ a; b ] ->
      JevPolicy.analyze (native_card a) (native_card b)
        (Array.of_list (List.map native_card snapshot.board))
  | _ -> invalid ()

(* A short call cannot win the excess committed to a higher side pot.
   Folded players' contributions still count. *)
let contestable_after_call request =
  let call = request.legal_options.call_amount in
  let cap = request.snapshot.acting_player.total_committed + call in
  List.fold_left
    (fun pot (p : public_player) -> pot + min cap p.total_committed)
    call request.snapshot.players

let bet_context request =
  let actor = request.snapshot.acting_player in
  let call = request.legal_options.call_amount in
  let pct n d = `Float (Float.round (1000. *. float n /. float (max 1 d)) /. 10.) in
  let pot = contestable_after_call request in
  let active = List.filter (fun (p : public_player) ->
      p.seat <> actor.seat && not (p.folded || p.busted)) request.snapshot.players in
  let deepest = List.fold_left (fun chips (p : public_player) ->
      let outstanding = max 0 (request.snapshot.current_bet - p.street_committed) in
      max chips (p.stack - outstanding)) 0 active in
  let effective = min deepest (actor.stack - call) in
  `Assoc [
    "opponents_in_hand", `Int (List.length active);
    "big_blind", `Int PokerEngine.bigBlindAmount;
    "call_chips", `Int call;
    "call_in_big_blinds", `Float (float call /. float PokerEngine.bigBlindAmount);
    "stack_at_risk_pct", pct call actor.stack;
    "effective_stack_behind_after_call", `Int effective;
    "contestable_pot_after_call", `Int pot;
    "break_even_equity_pct", pct call pot;
    "cost", `String (if call = 0 then "free check" else if 3 * call >= pot then "expensive"
                      else if 6 * call <= pot then "cheap" else "moderate") ]

let preflop_advice request =
  let s = request.snapshot in
  let opponents = List.fold_left (fun n (p : public_player) ->
      if p.seat = s.acting_seat || p.folded || p.busted then n else n + 1) 0 s.players in
  match s.acting_player.hole_cards with
  | [a; b] ->
      PokerComputer.preflop ~a:(native_card a) ~b:(native_card b)
        ~opponents ~position:(position s) ~bet:s.current_bet
        ~call:request.legal_options.call_amount ~potAfterCall:(contestable_after_call request)
  | _ -> invalid ()

let holding_json request =
  let snapshot = request.snapshot in
  let hand = holding snapshot in
  let common = [ "starting_hand", `String hand.startingHand ] in
  let street_info =
    if snapshot.street = "preflop" then
      let advice = preflop_advice request in
      let pct x = `Float (Float.round (10. *. x) /. 10.) in
      [ "low_offsuit_nonpair", `Bool hand.weakOffsuitStart;
        "equity_vs_one_random_pct", pct advice.headsUp;
        "equity_vs_all_random_pct", pct advice.field;
        "baseline_line", `String advice.line ]
    else [ "made_hand", `String hand.madeHand;
           "next_card_straight_or_flush_outs", `Int hand.drawCards;
           "cards_to_come", `Int (5 - List.length snapshot.board) ]
  in
  `Assoc (common @ street_info)

(* Engine history is newest first. Also accept older snapshots spanning deals. *)
let current_history snapshot =
  let rec take acc = function
    | [] -> acc
    | item :: rest ->
        let acc = `String item :: acc in
        if String.starts_with ~prefix:"Hand " item then acc else take acc rest
  in
  take [] snapshot.history

(* One menu drives both the model's choices and the chip targets we accept.
   Do not let "minimum" turn into a 20-chip default on every street. *)
let sizing_targets (snapshot : snapshot) (options : legal_options) =
  if not (options.can_bet || options.can_raise) then []
  else
    let minimum, maximum =
      if options.can_bet then options.min_bet, options.max_bet
      else options.min_raise_to, options.max_raise_to
    in
    PokerComputer.wagerSizes ~pot:snapshot.pot ~currentBet:snapshot.current_bet
      ~callAmount:options.call_amount ~minimum ~maximum |> Array.to_list

(* No folding a free check, betting into an empty side pot, or presenting an
   all-in call twice. The same menu validates every answer on the way back. *)
type menu = {
  actions : (string * Yojson.Safe.t) list;
  sizes : (string * int) list;
  ask_price : bool;
  ask_aggression : bool;
}

let menu request =
  let s = request.snapshot and o = request.legal_options in
  let facing = o.can_call && o.call_amount > 0 && not o.can_check in
  let opponent_can_act =
    List.exists (fun (p : public_player) ->
        p.seat <> s.acting_seat && p.stack > 0 && not (p.folded || p.busted || p.all_in))
      s.players
  in
  let shove = opponent_can_act && o.can_all_in && s.acting_player.stack > o.call_amount in
  let sizes = if opponent_can_act then sizing_targets s o else [] in
  let ask_price = facing && o.can_fold in
  let targets = String.concat ", " (List.map (fun (_, n) -> string_of_int n) sizes) in
  let actions =
    [ ask_price, "fold", "Release the hand rather than pay this price.";
      o.can_check, "check", "See the next action for free.";
      facing, "call", Printf.sprintf "Pay %d more chips to match the bet." o.call_amount;
      o.can_bet && sizes <> [], "bet", "Open the betting. Available amounts: " ^ targets;
      o.can_raise && sizes <> [], "raise", "Raise to one of these street totals: " ^ targets;
      shove, "all_in", Printf.sprintf "Risk all %d remaining chips." s.acting_player.stack ]
    |> List.filter_map (fun (allowed, name, desc) ->
         if allowed then Some (name, `String desc) else None)
  in
  { actions; sizes; ask_price; ask_aggression = shove || sizes <> [] }

let sizing_criteria request sizes =
  let actor = request.snapshot.acting_player in
  List.map (fun (name, target) ->
      let cost = target - actor.street_committed in
      name, `String (Printf.sprintf "%s %d total this street; add %d now, leaving %d."
        (if request.legal_options.can_bet then "Bet" else "Raise to")
        target cost (actor.stack - cost))) sizes

let questions request =
  let m = menu request in
  let choice instructions criteria =
    `Assoc [ "type", `String "choice"; "instructions", `String instructions;
             "criteria", `Assoc criteria ]
  in
  let noul instructions =
    `Assoc [ "type", `String "noul"; "instructions", `String instructions ]
  in
  let preflop = request.snapshot.street = "preflop" in
  let action =
    if preflop then
      "Use holding.baseline_line as a starting point. Open wider in late position, defend good blind prices, and three-bet strong hands. Adjust for stack depth and prior raises. Random-hand equity is not equity against a raiser's range."
    else
      "Which line best fits `holding` against the betting so far? Fold missed draws and weak hands facing a bad price. On the river there are no more draws."
  in
  let price =
    if preflop then
      "Is folding better than both calling and raising given position, price, and prior action? Allow for fold equity when opening. The entire field rarely calls an open."
    else
      "Should you fold to `price` given `holding.made_hand`, draws and opponents still in? Unimproved high cards and missed draws rarely justify expensive calls."
  in
  let sizing =
    if preflop then "If raising, choose a street total. Consider a larger re-raise out of position or after callers, and a smaller size in position or against a short stack. Fractions use the pot after calling."
    else "If betting or raising, which size suits this board and the stacks? Consider smaller on dry boards and larger for value or protection on connected boards. Fractions use the pot after calling."
  in
  `Assoc (
    [ "action", choice action m.actions ]
    @ (if m.ask_price then [ "fold_to_price", noul price ] else [])
    @ (if m.ask_aggression then [
         "for_value", noul "Would enough worse hands pay a bet or raise here to make it profitable for value?";
         "bluff", noul "Would betting or raising as a bluff or semi-bluff make enough better hands fold against these opponents?"
       ] else [])
    @ (match m.sizes with
       | _ :: _ :: _ -> [ "raise_size", choice sizing (sizing_criteria request m.sizes) ]
       | _ -> []))

let upstream_body ~model request =
  let snapshot = request.snapshot in
  let acting = snapshot.acting_player in
  let state =
    `Assoc
      [ ("game", `String "Six-max no-limit Texas Hold'em; play chips only");
        ("hand_number", `Int snapshot.hand_number);
        ("street", `String snapshot.street);
        ("pot", `Int snapshot.pot);
        ("price", bet_context request);
        ("holding", holding_json request);
        ("current_bet", `Int snapshot.current_bet);
        ("min_raise", `Int snapshot.min_raise);
        ("dealer_seat", `Int snapshot.dealer);
        ("small_blind_seat", `Int snapshot.small_blind);
        ("big_blind_seat", `Int snapshot.big_blind);
        ("board", `List (List.map card_json snapshot.board));
        ("acting_player",
         `Assoc
           [ ("seat", `Int acting.seat);
             ("hole_cards", `List (List.map card_json acting.hole_cards));
             ("stack", `Int acting.stack);
             ("street_committed", `Int acting.street_committed);
             ("total_committed", `Int acting.total_committed);
             ("position", `String (position snapshot));
             ("personality", `String acting.personality) ]);
        ("public_players", `List (List.map public_player_json snapshot.players));
        ("public_action_history", `List (current_history snapshot)) ]
  in
  Yojson.Safe.to_string
    (`Assoc [ ("model", `String model); ("state", state); ("questions", questions request) ])

let float_value = function
  | `Float value when classify_float value = FP_normal || classify_float value = FP_zero -> value
  | `Int value -> float_of_int value
  | _ -> invalid ()

let probability_value = function
  | json ->
      let value = float_value json in
      if value < 0.0 || value > 1.0 then invalid ();
      value

let parse_response ~request body =
  try
    let root = Yojson.Safe.from_string body in
    let root_fields =
      match root with `Assoc fields -> fields | _ -> invalid ()
    in
    let model = string_field ~min_length:1 ~max_length:128 "model" root_fields in
    let answers =
      match field "answers" root_fields with
      | `Assoc fields -> fields
      | _ -> invalid ()
    in
    let choice_answer name =
      match field name answers with
      | `Assoc fields ->
          if string_field ~min_length:1 ~max_length:6 "type" fields <> "choice" then
            invalid ();
          string_field ~min_length:1 ~max_length:16 "choice" fields,
          field "confidence" fields |> probability_value
      | _ -> invalid ()
    in
    let noul name =
      match field name answers with
      | `Assoc fields when field "type" fields = `String "noul" ->
          probability_value (field "noul" fields)
      | _ -> invalid ()
    in
    let m = menu request in
    let action_choice, confidence = choice_answer "action" in
    if not (List.mem_assoc action_choice m.actions) then invalid ();
    let signals : JevPolicy.signals = {
      foldToPrice = (if m.ask_price then Some (noul "fold_to_price") else None);
      aggression = (if m.ask_aggression then Some (noul "for_value", noul "bluff") else None);
    } in
    let sizing =
      match m.sizes with
      | [] -> None
      | [ _, target ] -> Some target
      | sizes ->
          let name, _ = choice_answer "raise_size" in
          match List.assoc_opt name sizes with
          | Some target -> Some target
          | None -> invalid ()
    in
    let probabilities_fields =
      match field "probabilities" (match field "action" answers with `Assoc fields -> fields | _ -> invalid ()) with
      | `Assoc fields -> fields
      | _ -> invalid ()
    in
    let probabilities =
      m.actions
      |> List.map (fun (action, _) ->
             let value = field action probabilities_fields |> probability_value in
             { action; value })
    in
    let kind, adjustment =
      JevPolicy.resolve ~holding:(holding request.snapshot)
        ~call:request.legal_options.call_amount ~stack:request.snapshot.acting_player.stack
        ~potAfterCall:(contestable_after_call request) ~canCheck:request.legal_options.can_check
        ~signals action_choice
    in
    (* Don't pass up a routine value open or three-bet with QQ+/AK.
       Never turn a model fold into a shove or override a large raise. *)
    let kind, adjustment =
      if request.snapshot.street = "preflop" && kind = "fold"
         && request.snapshot.current_bet <= 3 * PokerEngine.bigBlindAmount
         && List.mem_assoc "raise" m.actions
         && List.mem (holding request.snapshot).startingHand ["AA"; "KK"; "QQ"; "AKs"; "AKo"]
         && Option.fold ~none:false ~some:(fun n -> n <= 12 * PokerEngine.bigBlindAmount
            && n <= request.snapshot.acting_player.stack / 3) sizing
      then "raise", Some "Preflop value range"
      else kind, adjustment
    in
    if not (List.mem_assoc kind m.actions) then invalid ();
    let amount = match kind, sizing with
      | ("bet" | "raise"), Some _ -> sizing
      | ("fold" | "check" | "call" | "all_in"), _ -> None
      | _ -> invalid ()
    in
    Ok { kind; model_choice = action_choice; adjustment; amount; model; confidence; probabilities }
  with Invalid_payload | Yojson.Json_error _ ->
    Error "Jev returned an invalid decision."

let decision_to_json decision =
  let action_fields =
    ("kind", `String decision.kind)
    :: (match decision.amount with
       | Some amount -> [ ("amount", `Int amount) ]
       | None -> [])
  in
  `Assoc
    [ ("action", `Assoc action_fields);
      ("source", `String (if decision.adjustment = None then "model" else "policy"));
      ("modelChoice", `String decision.model_choice);
      ("adjustment", match decision.adjustment with None -> `Null | Some reason -> `String reason);
      ("model", `String decision.model);
      ("confidence", `Float decision.confidence);
      ("probabilities",
       `Assoc
         (List.map
            (fun probability -> (probability.action, `Float probability.value))
            decision.probabilities)) ]
