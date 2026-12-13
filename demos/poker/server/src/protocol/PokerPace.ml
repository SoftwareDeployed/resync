open PokerTypes

(* Only public information affects the tempo. Taking longer is not a tell
   about a player's cards, the model's confidence or the action it picked. *)
let target_ms ~draw (game : game) seat =
  let player = game.players.(seat) in
  let price = max 0 (game.currentBet - player.streetCommitted) in
  let pressure =
    price > PokerEngine.bigBlindAmount
    && (price * 4 >= player.chips || price * 3 >= PokerEngine.potTotal game)
  in
  let floor, spread =
    if price >= player.chips || pressure then 3300, 2900
    else match game.street with
      | Turn | River -> 2700, 2100
      | Flop -> 2300, 1900
      | _ -> 1850, 1600
  in
  floor + draw (spread + 1)

let remaining_seconds ~target ~elapsed =
  float_of_int (max 0 (target - elapsed)) /. 1000.
