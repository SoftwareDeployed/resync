(* Frozen v1 layout from 4a09a168. Only invite and token vary per run. *)
open Lwt.Syntax
open PokerOwner

let solo = {|{"version":1,"type":"state","clock":null,"game":{"players":[{"id":0,"name":"You","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":1,"name":"Ada","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":2,"name":"Babbage","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":3,"name":"Curie","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":4,"name":"Dijkstra","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":5,"name":"Hopper","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""}],"dealer":5,"smallBlind":1,"bigBlind":2,"currentPlayer":null,"currentBet":0,"minRaise":20,"street":"lobby","board":[],"deck":[],"nextCard":0,"handNumber":0,"handOver":false,"awardedPot":0,"deadPot":0,"history":["Take a seat. Deal when you are ready."],"result":"Six-handed Texas Hold'em. Play chips only.","rngSeed":0},"sittingOut":[]}|}
let lobby code = Printf.sprintf {|{"version":1,"type":"state","room":{"code":"%s","host":true,"players":1,"canDeal":false},"blind":{"owed":0,"choice":"active"},"game":{"players":[{"id":0,"name":"Player 1","chips":1000,"holeCards":[],"holeCardCount":0,"folded":false,"allIn":false,"busted":false,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":1,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":2,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":3,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":4,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""},{"id":5,"name":"","chips":0,"holeCards":[],"holeCardCount":0,"folded":true,"allIn":false,"busted":true,"committed":0,"streetCommitted":0,"hasActed":false,"canRaise":true,"lastAction":""}],"dealer":5,"smallBlind":1,"bigBlind":2,"currentPlayer":null,"currentBet":0,"minRaise":20,"street":"lobby","board":[],"deck":[],"nextCard":0,"handNumber":0,"handOver":false,"awardedPot":0,"deadPot":0,"history":["Private table. Play chips only."],"result":"Six-handed Texas Hold'em. Play chips only.","rngSeed":0},"sittingOut":[]}|} code
let status = {|{"version":1,"type":"status","persistent":true,"available":false,"showJevDecisions":false,"model":"offline","opponentMode":"local"}|}

let run store =
  let events = ref [] in
  let viewer = open_viewer ~store ~bridge:true ~configured_key:(fun () -> None)
      ~configured_model:(fun () -> "offline") ~upstream_decision:(fun ~key:_ _ -> assert false)
      ~sink:(fun e -> events := e :: !events) () in
  let* _ = viewer.admit Solo in
  let* _ = viewer.apply Leave in
  let* _ = viewer.apply Host in
  let* view = viewer.projection () in
  let code = Yojson.Safe.Util.(member "room" (Option.get view).state |> member "code" |> to_string) in
  let token = List.find_map (function Credential (Some s) -> Some s | _ -> None) !events |> Option.get in
  let* _ = viewer.apply Leave in
  viewer.release ();
  let expected = [status; solo;
    {|{"version":1,"type":"error","message":"You are not at a private table."}|};
    Printf.sprintf {|{"version":1,"type":"session","token":"%s"}|} token;
    lobby code;
    {|{"version":1,"type":"session","token":null}|}; status; solo] in
  let frames = List.concat_map PokerStream.frames (List.rev !events) in
  if List.length frames <> List.length expected then failwith "v1 frame count";
  List.iteri (fun i text ->
      if text <> List.nth expected i then failwith ("v1 frame " ^ string_of_int i)) frames;
  let clock = PokerClock.create (fun () -> 0) in
  PokerClock.observe clock ~playing:true ~acting:true;
  let event = Clock (PokerProtocol.clock_event ~owner:true clock) in
  if PokerStream.frames event <>
      [{|{"version":1,"type":"clock","clock":{"turn":1,"regularMs":30000,"remainingMs":30000,"bankMs":30000,"reservedMs":0,"refillMs":0}}|}]
  then failwith "v1 clock";
  print_endline "Frozen v1 status, solo, notice, private lobby, credential, leave and clock OK";
  Lwt.return_unit
