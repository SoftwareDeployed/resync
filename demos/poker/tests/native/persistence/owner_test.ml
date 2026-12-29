open Lwt.Syntax
open Yojson.Safe.Util
open PokerOwner

let check label ok = if not ok then failwith label

let viewer events =
  open_viewer ~configured_key:(fun () -> None) ~configured_model:(fun () -> "offline")
    ~upstream_decision:(fun ~key:_ _ -> failwith "unexpected request")
    ~sink:(fun event -> events := event :: !events) ()

let latest events =
  List.find_map (function View (view, _) -> Some view | _ -> None) !events |> Option.get

let private_view events =
  let v = latest events in
  let g = member "game" v.state in
  let cards i = member "players" g |> index i |> member "holeCards" |> to_list in
  check "only viewer cards" (List.length (cards 0) = 2 && cards 3 = []);
  check "no deck or RNG" (member "deck" g = `List [] && member "rngSeed" g = `Int 0
                         && member "nextCard" g = `Int 0);
  check "no membership data" (member "token" v.state = `Null && member "members" v.state = `Null);
  cards 0

let stale_deadline () =
  let h = ref [] in
  let host = viewer h and guest = viewer (ref []) in
  let* _ = host.admit Host in
  let code = member "room" (latest h).state |> member "code" |> to_string in
  let* _ = guest.admit (Join code) in
  let* _ = host.apply Deal in
  let table = Hashtbl.find PokerRoom.tables code in
  let clock = (Option.get table.seats.(0)).clock in
  let turn = Option.get clock.turn in
  clock.turn <- Some { turn with regular_end = clock.now () - 1 };
  let before = table.game and revision = (latest h).revision in
  let expected = { revision; hand = 1; turn = Some turn.id } in
  let reject expected code =
    let+ result = host.apply ~expected (Act Call) in
    check code (result = Rejected code && table.game == before && not clock.sitting_out) in
  let* () = reject { expected with revision = 0 } "stale_revision" in
  let* () = reject { expected with hand = 0 } "stale_hand" in
  let* () = reject expected "stale_turn" in
  host.wake ();
  let* () = Lwt.pause () in
  check "watchdog folds" (clock.sitting_out && table.game.handOver);
  guest.release (); host.release ();
  Lwt.return_unit

let run () =
  let* () = stale_deadline () in
  let events = ref [] in
  let solo = viewer events in
  let* result = solo.admit Solo in
  check "solo" (result = Ok ());
  let initial = PokerEngine.createGame () in
  let expected = [P.status_message ~available:false ~model:"offline" ~show_jev_decisions:true Local;
                  P.state_message ~clock:(PokerClock.create (fun () -> 0)) initial] in
  let lobby = latest events in
  check "v1 lobby bytes" (List.map P.message [lobby.status; lobby.state] = expected);
  solo.release ();
  let h = ref [] and g = ref [] in
  let host = viewer h and guest = viewer g in
  let* result = host.admit Host in
  check "host" (result = Ok ());
  let code = member "room" (latest h).state |> member "code" |> to_string in
  let* result = guest.admit (Join "bad") in
  check "invalid" (result = Error Invalid);
  let* result = guest.admit (Join (String.make 24 'x')) in
  check "denied" (result = Error Denied);
  let* result = guest.admit (Join code) in
  check "join" (result = Ok ());
  let* result = host.apply Deal in
  check "deal" (result = Applied);
  check "opposite views" (private_view h <> private_view g);
  let v = latest h in
  let turn = member "clock" v.state |> member "turn" |> to_int in
  let expected = { revision = v.revision; hand = 1; turn = Some turn } in
  let reject expected reason =
    let+ result = host.apply ~expected (Act Check) in
    check reason (result = Rejected reason && latest h == v) in
  let* () = reject { expected with revision = 0 } "stale_revision" in
  let* () = reject { expected with hand = 0 } "stale_hand" in
  let* () = reject { expected with turn = None } "stale_turn" in
  let* () = reject expected "illegal_move" in
  let* result = guest.apply (Act Fold) in
  check "out of turn" (result = Rejected "out_of_turn");
  let* result = host.apply ~expected (Act Call) in
  check "accepted" (result = Applied && (latest h).revision > v.revision);
  guest.release ();
  let replacement = viewer (ref []) in
  let* result = replacement.admit (Join code) in
  check "reuse" (result = Ok ());
  guest.release ();
  let* result = host.apply Deal in
  check "late detach" (result = Applied);
  replacement.release ();
  host.release ();
  print_endline "Owner: admission, projection, v1 bytes, preconditions and release OK";
  Lwt.return_unit

let () = Lwt_main.run (let* () = run () in
    let* () = CommandCases.run () in
    Lwt_unix.with_timeout 5. (fun () ->
        let* () = RealtimeCases.memory () in
        let* () = RealtimeCases.back_to_back () in
        let* () = RealtimeCases.mounted "" in
        RealtimeCases.mounted "/games/poker"))
