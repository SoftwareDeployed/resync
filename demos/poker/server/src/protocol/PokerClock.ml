(* One clock per human socket, not per hand or per table. All durations are
   milliseconds on a monotonic clock. No client-supplied times or amounts. *)
let turn_ms = 30_000
let warning_ms = 10_000
let grant_ms = 10_000
let capacity = 30_000
let cooldown_ms = 60_000
let refill_ms = 15_000
let idle_ms = 600_000

(* Private seat state travels with its clock on disconnect and restore. *)
type return_choice = Away | Wait | Post

type turn = { id : int; regular_end : int; mutable extra : int }
type t = {
  now : unit -> int;
  mutable idle_at : int;
  mutable sitting_out : bool;
  mutable missed : int;
  mutable returning : return_choice;
  mutable turn : turn option;
  mutable serial : int;
  mutable bank : int;
  mutable refill_in : int;
  mutable updated : int;
  mutable playing : bool;
}

let create now =
  let start = now () in
  { now; idle_at = start + idle_ms; sitting_out = false; missed = 0; returning = Away;
    turn = None; serial = 0;
    bank = capacity; refill_in = 0; updated = start; playing = false }

let reset_blinds t =
  t.sitting_out <- false;
  t.missed <- 0;
  t.returning <- Away

let choice t =
  if not t.sitting_out then "active"
  else match t.returning with Away -> "away" | Wait -> "wait" | Post -> "post"

let activity t = t.idle_at <- t.now () + idle_ms
let deadline turn = turn.regular_end + turn.extra

let due t =
  let now = t.now () in
  if now >= t.idle_at then `Disconnect
  else match t.turn with
    | Some turn when now >= deadline turn -> `Fold
    | turn ->
        let wake = Option.fold ~none:t.idle_at ~some:(fun v -> min (deadline v) t.idle_at) turn in
        `Wait (wake - now)

(* Refill only during live play, never while using borrowed time. Compute
   credits lazily instead of running a heartbeat for every open browser. *)
let accrue t now =
  let until = match t.turn with Some v -> min now v.regular_end | None -> now in
  let elapsed = max 0 (until - t.updated) in
  t.updated <- now;
  if t.playing && t.bank < capacity then begin
    t.refill_in <- t.refill_in - elapsed;
    if t.refill_in <= 0 then begin
      let credits = 1 + (-t.refill_in / refill_ms) in
      t.bank <- min capacity (t.bank + 1000 * credits);
      t.refill_in <- if t.bank = capacity then 0 else t.refill_in + credits * refill_ms
    end
  end

let finish_turn t =
  let now = t.now () in
  accrue t now;
  Option.iter (fun v ->
      let spent = min v.extra (max 0 (now - v.regular_end)) in
      if spent > 0 then begin
        t.bank <- t.bank - spent;
        t.refill_in <- cooldown_ms + refill_ms
      end) t.turn;
  t.turn <- None

let observe t ~playing ~acting =
  let now = t.now () in
  accrue t now;
  t.playing <- playing && not t.sitting_out;
  match t.turn with
  | None when acting && t.playing ->
      t.serial <- t.serial + 1;
      t.turn <- Some { id = t.serial; regular_end = now + turn_ms; extra = 0 }
  | Some _ when not acting || not t.playing -> finish_turn t
  | _ -> ()

let offer t turn = min grant_ms (t.bank - turn.extra)

let extend t id =
  let now = t.now () in
  accrue t now;
  match t.turn with
  | Some v when v.id = id && now < t.idle_at && now < deadline v
                && deadline v - now <= warning_ms && offer t v > 0 ->
      v.extra <- v.extra + offer t v;
      true
  | _ -> false
