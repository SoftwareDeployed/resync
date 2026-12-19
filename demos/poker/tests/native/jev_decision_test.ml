let valid_payload = {|
{
  "snapshot": {
    "hand_number": 3,
    "acting_seat": 1,
    "street": "flop",
    "pot": 120,
    "current_bet": 0,
    "min_raise": 20,
    "dealer": 5,
    "small_blind": 0,
    "big_blind": 1,
    "board": [
      {"rank": 2, "suit": "diamonds"},
      {"rank": 7, "suit": "hearts"},
      {"rank": 9, "suit": "spades"}
    ],
    "acting_player": {
      "seat": 1,
      "hole_cards": [
        {"rank": 14, "suit": "clubs"},
        {"rank": 13, "suit": "clubs"}
      ],
      "stack": 980,
      "street_committed": 0,
      "total_committed": 20,
      "personality": "balanced"
    },
    "players": [
      {"seat": 0, "name": "You", "stack": 1000, "street_committed": 0, "total_committed": 0, "folded": false, "all_in": false, "busted": false, "has_acted": true, "can_raise": true, "last_action": "Check"},
      {"seat": 1, "name": "Ada", "stack": 980, "street_committed": 0, "total_committed": 20, "folded": false, "all_in": false, "busted": false, "has_acted": false, "can_raise": true, "last_action": ""},
      {"seat": 2, "name": "Babbage", "stack": 900, "street_committed": 0, "total_committed": 100, "folded": false, "all_in": false, "busted": false, "has_acted": true, "can_raise": true, "last_action": "Call 100"},
      {"seat": 3, "name": "Curie", "stack": 1000, "street_committed": 0, "total_committed": 0, "folded": false, "all_in": false, "busted": false, "has_acted": true, "can_raise": true, "last_action": "Fold"},
      {"seat": 4, "name": "Dijkstra", "stack": 1000, "street_committed": 0, "total_committed": 0, "folded": false, "all_in": false, "busted": false, "has_acted": true, "can_raise": true, "last_action": "Fold"},
      {"seat": 5, "name": "Hopper", "stack": 1000, "street_committed": 0, "total_committed": 0, "folded": false, "all_in": false, "busted": false, "has_acted": true, "can_raise": true, "last_action": "Fold"}
    ],
    "history": ["Ada checks"]
  },
  "legal_options": {
    "can_fold": true,
    "can_check": true,
    "can_call": false,
    "call_amount": 0,
    "can_bet": true,
    "min_bet": 20,
    "max_bet": 980,
    "can_raise": false,
    "min_raise_to": 40,
    "max_raise_to": 980,
    "can_all_in": true
  }
}
|}

let get_ok = function
  | Ok value -> value
  | Error message -> Alcotest.fail message

let request () = get_ok (JevDecision.parse_request valid_payload)

let rejects_extra_game_state () =
  let json = Yojson.Safe.from_string valid_payload in
  match json with
  | `Assoc fields ->
      let with_deck = `Assoc (("deck", `List []) :: fields) |> Yojson.Safe.to_string in
      Alcotest.check Alcotest.bool "deck is rejected" true
        (Result.is_error (JevDecision.parse_request with_deck))
  | _ -> Alcotest.fail "expected object"

let builds_bounded_upstream_state () =
  let body = JevDecision.upstream_body ~model:"jev-latest" (request ()) in
  let json = Yojson.Safe.from_string body in
  let open Yojson.Safe.Util in
  let state = member "state" json in
  Alcotest.check Alcotest.string "configured model" "jev-latest" (member "model" json |> to_string);
  Alcotest.check Alcotest.bool "no deck" true (member "deck" state = `Null);
  Alcotest.check Alcotest.int "two acting cards" 2
    (member "acting_player" state |> member "hole_cards" |> to_list |> List.length);
  member "public_players" state |> to_list
  |> List.iter (fun player ->
         Alcotest.check Alcotest.bool "public player has no hole cards" true
           (member "hole_cards" player = `Null));
  let criteria = member "questions" json |> member "action" |> member "criteria" in
  Alcotest.check Alcotest.bool "call omitted" true (member "call" criteria = `Null);
  Alcotest.check Alcotest.bool "bet included" false (member "bet" criteria = `Null)

open JevDecision
open Yojson.Safe.Util

let body req = JevDecision.upstream_body ~model:"jev-latest" req |> Yojson.Safe.from_string

(* Offline wire fixtures, not model output or a measure of playing strength. *)
let response ?(size="half_pot") ?(fold=0.1) ?(value=0.8) ?(bluff=0.1) ?(omit="") req action =
  let answer (key, q) =
    let choice name =
      let probabilities = member "criteria" q |> to_assoc |> List.map (fun (k, _) ->
          k, `Float (if k = name then 1. else 0.)) in
      `Assoc ["type", `String "choice"; "choice", `String name;
              "confidence", `Float 1.; "probabilities", `Assoc probabilities]
    in
    let noul x = `Assoc ["type", `String "noul"; "noul", `Float x] in
    key, match key with
      | "action" -> choice action
      | "raise_size" -> choice size
      | "fold_to_price" -> noul fold
      | "for_value" -> noul value
      | "bluff" -> noul bluff
      | _ -> Alcotest.fail "unexpected question"
  in
  let answers = questions req |> to_assoc |> List.remove_assoc omit |> List.map answer in
  Yojson.Safe.to_string (`Assoc ["model", `String "jev-1.14.0"; "answers", `Assoc answers])

let play ?size ?fold ?value ?bluff req action =
  parse_response ~request:req (response ?size ?fold ?value ?bluff req action) |> get_ok

let check = Alcotest.check Alcotest.bool
let int = Alcotest.check Alcotest.int
let str = Alcotest.check Alcotest.string
let sizes req = (menu req).sizes

let maps_and_clamps_sizes () =
  let req = request () in
  let q = questions req in
  check "no price check when free" true (member "fold_to_price" q = `Null);
  check "no fold when free" true (member "action" q |> member "criteria" |> member "fold" = `Null);
  List.iter (fun k -> str k "noul" (member k q |> member "type" |> to_string)) ["for_value"; "bluff"];
  let targets = ["third_pot", 40; "half_pot", 60; "three_quarters", 90; "pot", 120] in
  let criteria = member "raise_size" q |> member "criteria" |> to_assoc in
  int "distinct sizes only" 4 (List.length criteria);
  List.iter (fun (size, amount) ->
      check "offered" true (List.mem_assoc size criteria);
      let d = play ~size req "bet" in
      str "bet" "bet" d.kind;
      str "actual model" "jev-1.14.0" d.model;
      Alcotest.check Alcotest.(option int) size (Some amount) d.amount) targets;
  let raised =
    { snapshot = { req.snapshot with current_bet = 100; min_raise = 100; pot = 300 };
      legal_options = { req.legal_options with can_check = false; can_call = true;
        call_amount = 100; can_bet = false; can_raise = true; min_raise_to = 200 } }
  in
  int "half-pot raise after matching 100" 300 (List.assoc "half_pot" (sizes raised));
  int "pot-sized raise" 500 (List.assoc "pot" (sizes raised));
  let partial = { raised with legal_options = { raised.legal_options with call_amount = 40 } } in
  int "only add the outstanding call" 270 (List.assoc "half_pot" (sizes partial));
  let tiny = { req with snapshot = { req.snapshot with pot = 30 } } in
  Alcotest.check Alcotest.(list int) "clamped minimum removed" [22; 30]
    (List.map snd (sizes tiny))

let short_stack () =
  let req = request () in
  let behind stack =
    { snapshot = { req.snapshot with acting_player = { req.snapshot.acting_player with stack } };
      legal_options = { req.legal_options with max_bet = stack } }
  in
  let short = behind 30 in
  check "single target needs no question" true (member "raise_size" (questions short) = `Null);
  Alcotest.check Alcotest.(option int) "bet does not silently shove" (Some 25) (play short "bet").amount;
  let exact = behind 20 in
  check "all-in only, no duplicate bet" false (List.mem_assoc "bet" (menu exact).actions);
  str "explicit shove" "all_in" (play exact "all_in").kind

let card rank suit : PokerTypes.card = { rank; suit }
let seven_five = [|card 7 Clubs; card 5 Diamonds|]
let deal () = get_ok (PokerEngine.startHand (PokerEngine.createGame ~seed:42 ()))
let act (game : PokerTypes.game) action =
  get_ok (PokerEngine.applyAction game (Option.get game.currentPlayer) action)

let with_cards (game : PokerTypes.game) cards =
  let seat = Option.get game.currentPlayer in
  let players = Array.copy game.players in
  players.(seat) <- { players.(seat) with holeCards = cards };
  let game = { game with players } in
  game, PokerProtocol.decision_request game seat

let preflop_price () =
  let raised = act (deal ()) (RaiseTo 400) in
  let game, req = with_cards raised seven_five in
  let json = body req in
  let state = member "state" json in
  str "hand notation" "75o" (member "holding" state |> member "starting_hand" |> to_string);
  let price = member "price" state in
  int "call" 400 (member "call_chips" price |> to_int);
  int "includes blinds" 830 (member "contestable_pot_after_call" price |> to_int);
  Alcotest.check (Alcotest.float 0.01) "40% of stack" 40. (member "stack_at_risk_pct" price |> to_float);
  Alcotest.check (Alcotest.float 0.01) "pot odds" 48.2 (member "break_even_equity_pct" price |> to_float);
  let d = play req "call" in
  str "no huge 75o call" "fold" d.kind;
  str "preserve model answer" "call" d.model_choice;
  let action = PokerProtocol.action_of_decision d |> get_ok in
  let next = act game action in
  check "engine folded" true next.players.(req.snapshot.acting_seat).folded;
  let event = PokerProtocol.jev_decision_message ~timing:(318, 960) ~seat:req.snapshot.acting_seat
      ~hand_number:1 ~street:Preflop ~action_label:(PokerProtocol.decision_label req action) d
    |> Yojson.Safe.from_string in
  int "request round trip" 318 (member "requestMs" event |> to_int);
  int "pacing only" 960 (member "pacingMs" event |> to_int);
  str "played action" "Fold" (member "actionLabel" event |> to_string);
  let public = member "decision" event in
  str "not a model fold" "policy" (member "source" public |> to_string);
  str "actual choice" "call" (member "modelChoice" public |> to_string);
  check "no private analysis in log" true (member "holding" public = `Null && member "hole_cards" public = `Null);
  let _, premium = with_cards raised [|card 14 Clubs; card 14 Hearts|] in
  str "not an automatic fold facing a large bet" "call" (play premium "call").kind;
  let _, opening = with_cards (deal ()) [|card 14 Clubs; card 13 Clubs|] in
  let info = body opening |> member "state" |> member "holding" in
  str "AKs opens" "raise" (member "baseline_line" info |> to_string);
  let heads_up = member "equity_vs_one_random_pct" info |> to_float in
  let field = member "equity_vs_all_random_pct" info |> to_float in
  check "random hands dilute equity" true (heads_up > 63. && heads_up < 70. && field < heads_up);
  let corrected = play opening "fold" in
  str "no premium open fold" "raise" corrected.kind;
  str "model provenance retained" "fold" corrected.model_choice;
  str "no forced call versus huge raise" "fold" (play premium "fold").kind;
  let _, cheap = with_cards (deal ()) seven_five in
  str "no blanket ban on 75o" "call" (play cheap "call").kind

let flop () =
  let open PokerTypes in
  let game = List.fold_left act (deal ()) [Call; Call; Call; Call; Call; Check] in
  { game with board = [|card 13 Hearts; card 9 Diamonds; card 2 Clubs|] }

let reraises () =
  let open PokerTypes in
  let premium = [|card 14 Clubs; card 14 Diamonds|] in
  let exercise game expected =
    let game, req = with_cards game premium in
    let options = req.legal_options in
    let targets = sizes req in
    Alcotest.check Alcotest.(list int) "exact menu" expected (List.map snd targets);
    List.iter (fun (size, total) ->
        check "non-minimum non-shove" true
          (total > options.min_raise_to && total < options.max_raise_to);
        let d = play ~size req "raise" in
        let action = get_ok (PokerProtocol.action_of_decision d) in
        int "model choice applied as total" total (act game action).currentBet) targets;
    let local = List.init 3 (fun i ->
        let game = { game with handNumber = game.handNumber + i } in
        match PokerComputer.chooseAction game req.snapshot.acting_seat with
        | RaiseTo total as action -> int "accepted locally" total (act game action).currentBet; total
        | _ -> Alcotest.fail "expected a raise with aces") in
    int "local sizes vary across deals" (List.length expected)
      (List.length (List.sort_uniq compare local))
  in
  let raised = act (deal ()) (RaiseTo 60) in
  exercise raised [172; 135; 210];
  exercise (act raised (RaiseTo 170)) [492; 385; 600];
  let flop_bet = act (flop ()) (Bet 60) in
  exercise flop_bet [240; 180; 300];
  exercise (act flop_bet (RaiseTo 180)) [585; 450; 720];
  let short stack =
    let seat = Option.get raised.currentPlayer in
    let players = Array.mapi (fun i p -> if i = seat then {p with chips = stack} else p) raised.players in
    PokerProtocol.decision_request { raised with players } seat
  in
  let amounts n = List.map snd (sizes (short n)) in
  Alcotest.check Alcotest.(list int) "split the remaining room" [110] (amounts 120);
  Alcotest.check Alcotest.(list int) "minimum only if no room" [100] (amounts 101);
  Alcotest.check Alcotest.(list int) "only explicit shove" [] (amounts 100)

let opening_sizes () =
  let open PokerTypes in
  let flop = List.fold_left act (deal ()) [Fold; Fold; Fold; Fold; Call; Check] in
  int "heads-up pot" 40 (PokerEngine.potTotal flop);
  let game, req = with_cards flop [|card 14 Clubs; card 14 Hearts|] in
  Alcotest.check Alcotest.(list int) "no min bet in a small pot" [30; 40] (List.map snd (sizes req));
  List.iter (fun (size, amount) ->
      let action = get_ok (PokerProtocol.action_of_decision (play ~size req "bet")) in
      int "opening target reaches engine" amount (act game action).currentBet) (sizes req);
  let local n = PokerComputer.chooseAction {game with handNumber=n} req.snapshot.acting_seat in
  check "local bets vary without defaulting to 20" true
    (List.sort compare [local 1; local 2] = [Bet 30; Bet 40]);
  List.iter (fun currentBet ->
      let minimum = currentBet + 20 in
      List.iter (fun pot ->
          for room = 0 to 140 do
            let maximum = minimum + room in
            let sizes = PokerComputer.wagerSizes ~pot ~currentBet ~callAmount:currentBet ~minimum ~maximum in
            check "only all-in has no regular target" (room = 0) (Array.length sizes = 0);
            Array.iter (fun (_, n) ->
                check "non-shove and never minimum with spare chips" true
                  (n >= minimum && n < maximum && (room = 1 || n > minimum))) sizes
          done) [20; 30; 40; 60; 120; 400; 1200]) [0; 20; 60; 200]

let postflop_price () =
  let game = flop () in
  let _, req = with_cards (act game (Bet 60)) seven_five in
  check "fold check requested" true (member "fold_to_price" (questions req) <> `Null);
  str "price vetoes a call" "fold" (play ~fold:0.92 req "call").kind;
  str "ambiguous price respects choice" "call" (play ~fold:0.5 req "call").kind;
  str "weak bluff and value reads veto raise" "fold"
    (play ~fold:0.60 ~value:0.1 ~bluff:0.1 req "raise").kind;
  let _, air = with_cards (act game (Bet 120)) seven_five in
  str "no pot-sized call with air" "fold" (play air "call").kind;
  let draw_board = [|card 6 Hearts; card 8 Spades; card 2 Clubs|] in
  let _, draw = with_cards (act { game with board = draw_board } (Bet 40)) seven_five in
  int "open-ended straight draw" 8 (holding draw.snapshot).drawCards;
  str "draw at a good price" "call" (play draw "call").kind;
  str "strong semi-bluff read can keep a raise" "raise"
    (play ~fold:0.9 ~value:0.1 ~bluff:0.9 draw "raise").kind;
  let river = { draw.snapshot with street = "river"; board = draw.snapshot.board @
    [{rank=12; suit="diamonds"}; {rank=13; suit="clubs"}] } in
  int "no river outs" 0 (holding river).drawCards;
  let open_bet = play ~value:0.1 ~bluff:0.1 (request ()) "bet" in
  str "unsupported bet checks, never folds" "check" open_bet.kind;
  check "veto drops sizing" true (open_bet.amount = None)

let all_in_price () =
  let raised = act (deal ()) AllIn in
  let open PokerTypes in
  let seat = Option.get raised.currentPlayer in
  let players = Array.mapi (fun i (p : player) ->
      if i = seat then { p with chips = 100 }
      else if p.allIn then p else { p with folded = true }) raised.players in
  let _, req = with_cards { raised with players } seven_five in
  int "only eligible chips plus folded blinds" 230 (contestable_after_call req);
  Alcotest.check Alcotest.(list string) "all-in call is a single option" ["fold"; "call"]
    (List.map fst (menu req).actions);
  int "only action and price questions" 2 (questions req |> to_assoc |> List.length);
  str "shove cannot bypass fold" "fold" (play req "call").kind

let check_transition_and_privacy () =
  let game = List.fold_left act (deal ()) [Call; Call; Call; Call; Call] in
  let seat = Option.get game.currentPlayer in
  let req = PokerProtocol.decision_request game seat in
  let d = play req "check" in
  let action = PokerProtocol.action_of_decision d |> get_ok in
  let next = act game action in
  check "big blind check closes the street" true (next.street = Flop);
  str "native label cleared on next street" "" next.players.(seat).lastAction;
  str "log still shows the check" "Check" (PokerProtocol.decision_label req action);
  str "unmodified choice" "model" (decision_to_json d |> member "source" |> to_string);
  let players = Array.mapi (fun i (p : PokerTypes.player) ->
      if i = seat then p else { p with holeCards = [||] }) game.players in
  let redacted = { game with players; deck = [||]; rngSeed = 0;
                            history = Array.append game.history [|"earlier hand"|] } in
  check "deck, other hole cards and previous hands cannot influence Jev" true
    (body req = body (PokerProtocol.decision_request redacted seat))

let postflop_streets () =
  let open PokerTypes in
  let board = [|card 13 Hearts; card 9 Diamonds; card 2 Clubs; card 12 Spades; card 3 Clubs|] in
  let start = flop () in
  List.iter (fun (street, n) ->
      let game = { start with street; board = Array.sub board 0 n } in
      let _, before = with_cards game seven_five in
      let bet = play ~size:"three_quarters" before "bet" in
      Alcotest.check Alcotest.(option int) "3/4-pot bet" (Some 90) bet.amount;
      let facing, req = with_cards (act game (Bet 90)) seven_five in
      let decision = play ~fold:0.9 req "call" in
      let action = get_ok (PokerProtocol.action_of_decision decision) in
      let folded = act facing action in
      check "fold accepted by engine" true folded.players.(req.snapshot.acting_seat).folded;
      let json = PokerProtocol.public_game_json folded in
      check "folded cards hidden" true
        (member "players" json |> index req.snapshot.acting_seat |> member "holeCards" = `List []))
    [Flop, 3; Turn, 4; River, 5]

let rejects_invalid_answers () =
  let req = request () in
  let reject label data = check label true (Result.is_error (parse_response ~request:req data)) in
  reject "illegal action" (response req "call");
  reject "unoffered size" (response ~size:"minimum" req "bet");
  reject "missing signal" (response ~omit:"bluff" req "check");
  reject "out of range signal" (response ~value:1.2 req "bet");
  reject "missing answers" "{}"

let () =
  Alcotest.run "poker Jev decision"
    [ ("validation", [
        Alcotest.test_case "rejects extra game state" `Quick rejects_extra_game_state;
        Alcotest.test_case "builds bounded upstream state" `Quick builds_bounded_upstream_state;
        Alcotest.test_case "rejects invalid answers" `Quick rejects_invalid_answers;
      ]);
      ("mapping", [
        Alcotest.test_case "postflop sizing and raise arithmetic" `Quick maps_and_clamps_sizes;
        Alcotest.test_case "short stack and explicit shoves" `Quick short_stack;
        Alcotest.test_case "small pots and short-stack sizing boundaries" `Quick opening_sizes;
        Alcotest.test_case "Jev and local re-raises on real streets" `Quick reraises;
      ]);
      ("policy", [
        Alcotest.test_case "preflop price and provenance" `Quick preflop_price;
        Alcotest.test_case "postflop price, draws and aggression" `Quick postflop_price;
        Alcotest.test_case "short call and contestable side pots" `Quick all_in_price;
        Alcotest.test_case "street transition and hidden information" `Quick check_transition_and_privacy;
        Alcotest.test_case "sized bets and folds on every postflop street" `Quick postflop_streets;
      ]) ]
