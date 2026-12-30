/* The registry owns all membership changes. A caller can address a peer's
   queue without obtaining the channel table or its lock. */
type t;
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
  ~load_snapshot: string => Lwt.t(string),
  ~snapshot_revision: (~channel: string, Yojson.Basic.t) => option(int)=?,
  Dream.websocket,
  string,
) => Lwt.t(option(string));
let remove: (t, string, Dream.websocket) => Lwt.t(unit);
let detach: (t, Dream.websocket) => Lwt.t(unit);

let send_to_channel: (t, string, string) => Lwt.t(unit);
let broadcast_fn: t => Realtime_actions.broadcast_fn;
let wrap_patch: (~channel: string, string) => string;
let broadcast: (t, string, ~wrap: (~channel: string, string) => string=?, string) => Lwt.t(unit);
