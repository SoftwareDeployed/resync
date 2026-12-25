(* A single writer per solo seat on this Dream process. Database revision
   checks additionally fence stale containers after a cold restart. *)
open Lwt.Syntax
module Journal = PokerJournal

let active : (string, unit) Hashtbl.t = Hashtbl.create 16

type t = {
  store : PokerStore.t option;
  mutable log : Journal.t option;
  mutable provisional : Journal.t option;
  mutable due_ms : int option;
  (* Only the same bounded, public events already sent to the decision rail. *)
  mutable recent : Yojson.Safe.t list;
}

let create store = { store; log = None; provisional = None; due_ms = None; recent = [] }

(* Allocate the SQL scope before deal without saving an empty checkpoint. *)
let prepare t store =
  match t.provisional with
  | Some log -> log
  | None ->
      let log = Journal.create store in
      log.provisional <- Some (Dream.to_base64url (Dream.random 32));
      t.provisional <- Some log;
      log

let release t =
  Option.iter (fun log -> Hashtbl.remove active (Journal.id log)) t.log;
  t.log <- None;
  t.provisional <- None;
  t.recent <- [];
  t.due_ms <- None

let reserve t log =
  if Hashtbl.mem active (Journal.id log) then false
  else begin
    Hashtbl.add active (Journal.id log) ();
    t.log <- Some log;
    true
  end

let automatic (game : PokerTypes.game) =
  PokerEngine.isRunout game ||
  (game.handOver && game.players.(0).chips > 0 && PokerEngine.fundedCount game >= 2)

let delay t =
  match t.due_ms with
  | None -> 2.8
  | Some due -> float (max 0 (min 2800 (due - Journal.wall_ms ()))) /. 1000.

let publish t ~mode ~clock ~send ~game ~decision ~diagnostic notify =
  match t.store with
  | None -> Journal.defer notify
  | Some _ when game.PokerTypes.handNumber = 0 ->
      (match t.log with
       | None -> Journal.defer notify
       | Some log ->
           (* Project the confirmed closing revision before discarding the journal. *)
           Journal.close log [send] (fun () -> Fun.protect ~finally:(fun () -> release t) notify))
  | Some store ->
      let log = match t.log with
        | Some log -> log
        | None ->
            let log = prepare t store in
            t.provisional <- None;
            if not (reserve t log) then failwith "Poker session unavailable";
            log in
      t.due_ms <- (if not clock.PokerClock.sitting_out && automatic game then
          Some (Option.value t.due_ms ~default:(Journal.wall_ms () + 2800))
        else None);
      Option.iter (fun event -> t.recent <- List.take 8 (event :: t.recent)) decision;
      let meta = `Assoc [
          "kind", `String "solo"; "mode", `String (PokerProtocol.mode_name mode);
          "recent", `List t.recent;
          "dueMs", (match t.due_ms with None -> `Null | Some n -> `Int n) ] in
      Journal.save ?diagnostic log ~meta ~players:[0, clock, send] ~game ~decision notify

let restore t (loaded : Journal.loaded) ~token ~clock ~send =
  let open Yojson.Safe.Util in
  let seat = loaded.seat in
  let saved = Option.get loaded.clocks.(seat) in
  let game = loaded.game in
  let mode = match member "mode" loaded.meta with
    | `String "local" -> PokerProtocol.Local
    | `String "jev" -> Jev
    | _ -> invalid_arg "Invalid poker mode" in
  let due = member "dueMs" loaded.meta |> to_int_option in
  if seat <> 0 || game.handNumber = 0 || List.length loaded.journal.members <> 1
     || Option.is_some saved.turn <> (game.currentPlayer = Some 0)
     || Option.is_some due <> (not saved.sitting_out && automatic game)
  then invalid_arg "Invalid solo game";
  if not (reserve t loaded.journal) then Lwt.return (Error "This seat is already connected.")
  else
    Lwt.catch (fun () ->
        let* () = Journal.attach loaded.journal ~seat ~token ~send in
        PokerSavedRoom.copy_clock saved clock;
        t.due_ms <- due;
        (* Old checkpoints predate the rail. Never replay diagnostics or a
           different kind of protocol message as a model decision. *)
        t.recent <- (match member "recent" loaded.meta with
          | `List events -> List.take 8 events |> List.filter (function
              | `Assoc fields -> List.assoc_opt "type" fields = Some (`String "jevDecision")
              | _ -> false)
          | _ -> []);
        Lwt.return (Ok mode))
      (fun exn -> release t; Lwt.fail exn)

(* The owner-only hand report records the exact public decision context, not
   the model payload, response, private cards, deck, tokens or raw exceptions. *)
let diagnostic (request : JevDecision.request) action ~decision ~fallback ~timing =
  let o = request.legal_options and s = request.snapshot in
  let sizes = (JevDecision.menu request).sizes in
  let minimum, maximum =
    if o.can_bet then o.min_bet, o.max_bet
    else if o.can_raise then o.min_raise_to, o.max_raise_to else 0, 0 in
  let engine, model, choice, adjustment = match decision with
    | Some (d : JevDecision.decision) ->
        "jev", `String d.model, `String d.model_choice, d.adjustment
    | None -> (if fallback = "" then "local" else "fallback"), `Null, `Null, None in
  let request_ms, pacing_ms = timing in
  `Assoc [
    "engine", `String engine; "seat", `Int s.acting_seat; "street", `String s.street;
    "pot", `Int s.pot; "call", `Int o.call_amount;
    "minimum", `Int minimum; "maximum", `Int maximum;
    "sizes", `Assoc (List.map (fun (name, n) -> name, `Int n) sizes);
    "model", model; "choice", choice;
    "adjustment", (match adjustment with Some a -> `String a | None -> `Null);
    "action", `String (PokerProtocol.decision_label request action);
    "requestMs", `Int request_ms; "pacingMs", `Int pacing_ms;
    "reason", (if fallback = "" then `Null else `String fallback) ]
