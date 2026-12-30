(* Frozen v1 projections inside the realtime envelope. Only the invite varies. *)
open Lwt.Syntax
open Yojson.Safe.Util
open RealtimeCases

let solo = {|{"version":1,"type":"state","clock":null,"game":{"players":[{"id":0,"name":"You","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":1,"name":"Ada","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":2,"name":"Babbage","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":3,"name":"Curie","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":4,"name":"Dijkstra","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":5,"name":"Hopper","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""}],"dealer":5,"smallBlind":1,"bigBlind":2,"currentPlayer":null,"currentBet":0,"minRaise":20,"street":"lobby","board":[],"deck":[],"nextCard":0,"handNumber":0,"handOver":false,"awardedPot":0,"deadPot":0,"history":["Take a seat. Deal when you are ready."],"result":"Six-handed Texas Hold'em. Play chips only.","rngSeed":0},"sittingOut":[]}|}
let lobby code = Printf.sprintf {|{"version":1,"type":"state","room":{"code":"%s","host":true,"players":1,"canDeal":false},"blind":{"owed":0,"choice":"active"},"game":{"players":[{"id":0,"name":"Player 1","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":1,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":2,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":3,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":4,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":5,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""}],"dealer":5,"smallBlind":1,"bigBlind":2,"currentPlayer":null,"currentBet":0,"minRaise":20,"street":"lobby","board":[],"deck":[],"nextCard":0,"handNumber":0,"handOver":false,"awardedPot":0,"deadPot":0,"history":["Private table. Play chips only."],"result":"Six-handed Texas Hold'em. Play chips only.","rngSeed":0},"sittingOut":[]}|} code
let status = {|{"version":1,"type":"status","persistent":true,"available":false,"showJevDecisions":false,"model":"offline","opponentMode":"local"}|}

let run store =
  let* s = connect (Middleware.websocket (runtime ~store ())) in
  let* () = attach s 90 (intent "solo") in
  let* initial = snapshot s 90 0 in
  check "v1 status" (Yojson.Safe.to_string (member "status" (payload initial)) = status);
  check "v1 solo" (Yojson.Safe.to_string (state initial) = solo);
  let* () = unsubscribe s 90 in
  let* () = attach s 91 (intent "host") in
  let* first = snapshot s 91 0 in
  check "v1 lobby" (Yojson.Safe.to_string (state first) = lobby (code first));
  let clock = PokerClock.create (fun () -> 0) in
  PokerClock.observe clock ~playing:true ~acting:true;
  check "v1 clock" (PokerProtocol.message (PokerProtocol.clock_event ~owner:true clock) =
    {|{"version":1,"type":"clock","clock":{"turn":1,"regularMs":30000,"remainingMs":30000,"bankMs":30000,"reservedMs":0,"refillMs":0}}|});
  close s
