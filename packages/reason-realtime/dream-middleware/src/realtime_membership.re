/* Membership owns the channel index and adapter transitions. A single
   queue is shared by all of a socket's memberships. */
open Lwt.Syntax;
module Delivery = Realtime_delivery;
type subscriber = {
  websocket: Dream.websocket,
  delivery: Delivery.t,
};
type t = {
  channels: Hashtbl.t(string, list(subscriber)),
  mutex: Lwt_mutex.t,
  adapter: Adapter.packed,
  handle_disconnect: option((Realtime_actions.broadcast_fn, string) => Lwt.t(unit)),
  make_delivery: (int, Dream.websocket, unit => Lwt.t(unit)) => Delivery.t,
};

let create = (~adapter, ~handle_disconnect, ~make_delivery) => {
  channels: Hashtbl.create(32),
  mutex: Lwt_mutex.create(),
  adapter,
  handle_disconnect,
  make_delivery,
};

let count = t => Hashtbl.length(t.channels);
let subscribers = (t, channel) => Option.value(Hashtbl.find_opt(t.channels, channel), ~default=[]);

let find = (t, websocket) =>
  Hashtbl.fold(
    (_, members, found) =>
      switch (found) {
      | Some(_) => found
      | None => List.find_opt(peer => peer.websocket === websocket, members)
      },
    t.channels,
    None,
  );

let channels_for = (t, websocket) =>
  Hashtbl.fold(
    (channel, members, acc) =>
      List.exists(peer => peer.websocket === websocket, members) ? [channel, ...acc] : acc,
    t.channels,
    [],
  );

let send_to_channel = (t, channel, message) =>
  Lwt_list.iter_p(
    peer => Lwt.catch(
      () => Delivery.enqueue(peer.delivery, message),
      exn => {
        Printf.eprintf("[resync] broadcast error: %s\n%!", Printexc.to_string(exn));
        Lwt.return_unit;
      },
    ),
    subscribers(t, channel),
  );

let broadcast_fn = (t, channel, wrap) =>
  send_to_channel(t, channel, Realtime_frame.identify_broadcast(wrap(~channel, "")));
let wrap_patch = (~channel, message) =>
  Realtime_frame.patch(~timestamp=Unix.gettimeofday() *. 1000., ~channel, message);
let broadcast = (t, channel, ~wrap=?, message) => {
  let frame = switch (wrap) {
  | None => wrap_patch(~channel, message)
  | Some(render) => Realtime_frame.identify_broadcast(render(~channel, message))
  };
  send_to_channel(t, channel, frame);
};

let cleanup = (label, run) =>
  Lwt.catch(run, exn => {
    Printf.eprintf("[resync] %s: %s\n%!", label, Printexc.to_string(exn));
    Lwt.return_unit;
  });

let unsubscribe = (t, channel) => {
  let* () = switch (t.handle_disconnect) {
  | None => Lwt.return_unit
  | Some(handler) => cleanup("disconnect", () => handler(broadcast_fn(t), channel))
  };
  cleanup("unsubscribe", () => Adapter.unsubscribe(t.adapter, ~channel));
};

/* Caller holds the mutex. Return true only when the last member left. */
let unlink = (t, channel, websocket) => {
  let members = subscribers(t, channel);
  let (removed, remaining) = List.partition(peer => peer.websocket === websocket, members);
  switch (removed) {
  | [] => false
  | [peer, ..._] =>
    if (remaining == []) {
      Hashtbl.remove(t.channels, channel);
    } else {
      Hashtbl.replace(t.channels, channel, remaining);
    };
    if (Option.is_none(find(t, websocket))) {
      Delivery.close(peer.delivery);
    };
    remaining == [];
  };
};

let remove = (t, channel, websocket) => {
  let* last = Lwt_mutex.with_lock(t.mutex, () => Lwt.return(unlink(t, channel, websocket)));
  /* Application callbacks and UNLISTEN must not hold the registry lock. */
  last ? unsubscribe(t, channel) : Lwt.return_unit;
};

let detach = (t, websocket) => {
  let* channels = Lwt_mutex.with_lock(t.mutex, () => {
    Option.iter(peer => Delivery.close(peer.delivery), find(t, websocket));
    Lwt.return(channels_for(t, websocket));
  });
  Lwt_list.iter_s(channel => remove(t, channel, websocket), channels);
};

/* Preserve the existing failed-writer policy: evict the subscriber
   without running normal last-listener callbacks. */
let failed = (t, websocket) =>
  Lwt_mutex.with_lock(t.mutex, () => {
    List.iter(channel => ignore(unlink(t, channel, websocket)), channels_for(t, websocket));
    Lwt.return_unit;
  });

let register = (t, ~connection_id, websocket, channel) =>
  Lwt_mutex.with_lock(t.mutex, () => {
    let members = subscribers(t, channel);
    let peer = switch (find(t, websocket)) {
    | Some(peer) => peer
    | None => {
        websocket,
        delivery: t.make_delivery(connection_id, websocket, () => failed(t, websocket)),
      }
    };
    if (!List.exists(member => member.websocket === websocket, members)) {
      Hashtbl.replace(t.channels, channel, [peer, ...members]);
    };
    if (members != []) {
      Lwt.return(peer);
    } else {
      Lwt.catch(
        () => {
          let* () = Adapter.subscribe(t.adapter, ~channel, ~handler=broadcast(t, channel));
          Lwt.return(peer);
        },
        exn => {
          ignore(unlink(t, channel, websocket));
          Lwt.fail(exn);
        },
      );
    };
  });

let subscribe = (t, ~connection_id, ~load_snapshot, ~snapshot_revision=?, websocket, channel) =>
  Lwt.catch(
    () => {
      /* LISTEN first: changes during snapshot loading must reach this peer. */
      let* peer = register(t, ~connection_id, websocket, channel);
      let* sent = Lwt.catch(
        () => {
          let* data = load_snapshot(channel);
          let* () = Delivery.enqueue(peer.delivery, Realtime_frame.snapshot(~snapshot_revision?, ~channel, data));
          Lwt.return(!Delivery.is_closed(peer.delivery));
        },
        exn => {
          Printf.eprintf("[resync] snapshot failed: %s\n%!", Printexc.to_string(exn));
          Lwt.return_false;
        },
      );
      if (sent) {
        Lwt.return_some(channel);
      } else {
        let* () = remove(t, channel, websocket);
        Lwt.return_none;
      };
    },
    exn => {
      Printf.eprintf("[resync] subscribe failed: %s\n%!", Printexc.to_string(exn));
      Lwt.return_none;
    },
  );
