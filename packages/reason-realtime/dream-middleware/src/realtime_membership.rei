/* The registry owns all membership changes. A caller can address a peer's
   queue without obtaining the channel table or its lock. */
type t;
type generation;
type reason = Invalid_attach | Denied | Busy | Revoked | Idle | Resync | Left | Replaced;
type target = {
  channel: string,
  generation: generation,
  current: unit => bool,
  emit: Yojson.Basic.t => unit,
  refresh: (~credential: Realtime_frame.credential=?, unit) => unit,
  finish: reason => unit,
};
type binding = {
  credential: Realtime_frame.credential,
  load_snapshot: unit => Lwt.t(Yojson.Basic.t),
  execution: Realtime_actions.execution,
  serial: (unit => Lwt.t(unit)) => Lwt.t(unit),
  detach: unit => Lwt.t(unit),
};
type participants = {
  private_channel: string => bool,
  attach: (Dream.request, target, Yojson.Basic.t) => Lwt.t(result(binding, reason)),
  lease_ms: int,
};
let participants: (
  ~lease_ms: int=?,
  ~private_channel: string => bool,
  ~attach: (Dream.request, target, Yojson.Basic.t) => Lwt.t(result(binding, reason)),
  unit,
) => participants;

module Private: {
  type socket;
  let create: (~config: participants, ~delivery: Realtime_delivery.t, ~close: int => unit) => socket;
  let live: socket => bool;
  let ping: socket => bool;
  let private_channel: (socket, string) => bool;
  let occupied: socket => bool;
  let select: (socket, string) => unit;
  let reject: (socket, string, reason) => unit;
  let unsubscribe: (socket, string) => unit;
  let attach: (socket, Dream.request, string, Yojson.Basic.t) => unit;
  let command: (socket, Realtime_frame.command) => Lwt.t(unit);
  let stop: socket => unit;
};
let manage: (t, int, Realtime_delivery.t) => unit;
let release: (t, int) => unit;
type subscriber = {
  websocket: Dream.websocket,
  delivery: Realtime_delivery.t,
};

let create: (
  ~adapter: Adapter.packed,
  ~handle_disconnect: option((Realtime_actions.broadcast_fn, string) => Lwt.t(unit)),
  ~make_delivery: (int, Dream.websocket, unit => Lwt.t(unit)) => Realtime_delivery.t,
) => t;

let count: t => int;
let find: (t, Dream.websocket) => option(subscriber);
let channels_for: (t, Dream.websocket) => list(string);
let subscribe: (
  t,
  ~connection_id: int,
  ~live: unit => bool=?,
  ~load_snapshot: string => Lwt.t(string),
  ~snapshot_revision: (~channel: string, Yojson.Basic.t) => option(int)=?,
  Dream.websocket,
  string,
) => Lwt.t(option(string));
let remove: (t, string, Dream.websocket) => Lwt.t(unit);
let failed: (t, Dream.websocket) => Lwt.t(unit);
let detach: (t, Dream.websocket) => Lwt.t(unit);

let send_to_channel: (t, string, string) => Lwt.t(unit);
let broadcast_fn: t => Realtime_actions.broadcast_fn;
let wrap_patch: (~channel: string, string) => string;
let broadcast: (t, string, ~wrap: (~channel: string, string) => string=?, string) => Lwt.t(unit);
