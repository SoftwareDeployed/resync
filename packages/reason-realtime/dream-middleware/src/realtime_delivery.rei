/* A connection owns exactly one scheduled drain. Closing is idempotent
   and prevents a delayed writer or scheduler from reviving the queue. */
type t;
type outcome = [ | `Sent | `Timeout | `Error];

let send: (~sleep: float => Lwt.t(unit)=?, string => Lwt.t(unit), string) => Lwt.t(outcome);
let create: (
  ~schedule: (unit => Lwt.t(unit)) => unit=?,
  ~strict: bool=?,
  ~write: string => Lwt.t(outcome),
  ~on_failure: unit => Lwt.t(unit),
  unit,
) => t;

let set_strict: (t, bool) => unit;
let enqueue: (t, string) => Lwt.t(unit);
let enqueue_terminal: (t, string, string) => Lwt.t(unit);
let terminal_pending: (t, string) => bool;
let finish: t => Lwt.t(unit);
let close: t => unit;
let max_bytes: int;
let is_strict: t => bool;
let is_closed: t => bool;
