/* Membership owns the channel index and adapter transitions. A single
   queue is shared by all of a socket's memberships. */
open Lwt.Syntax;
module Delivery = Realtime_delivery;
type generation = int;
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

let participants = (~lease_ms=15000, ~private_channel, ~attach, ()) => {
  if (lease_ms <= 0) {invalid_arg("lease_ms must be positive")};
  {lease_ms, private_channel, attach};
};

module Private = {
  module Frame = Realtime_frame;
  module Lease = Realtime_connection.Lease;
  let next_generation = ref(0);
  let label = fun
    | Invalid_attach => "invalid_attach" | Denied => "denied" | Busy => "busy"
    | Revoked => "revoked" | Idle => "idle" | Resync => "resync"
    | Left => "left" | Replaced => "replaced";
  type work = Event(string) | Refresh(Frame.credential) | Finish(reason);
  type state = Selected | Attaching | Initializing(binding) | Active(binding) | Retired;
  type slot = {
    generation: generation,
    mutable state: state,
    mutable running: bool,
    mutable finishing: bool,
    pending: Queue.t((work, int)),
  };
  type socket = {
    config: participants,
    slots: Hashtbl.t(string, slot),
    delivery: Delivery.t,
    lease: Lease.t,
    close: int => unit,
    mutable closed: bool,
    mutable admissions: int,
    mutable staged: int,
  };
  let create = (~config, ~delivery, ~close) => {
    config, delivery, close, closed: false, admissions: 0, staged: 0, slots: Hashtbl.create(8),
    lease: Lease.create(~lease_ms=config.lease_ms, () => close(4000)),
  };
  let live = s => !s.closed && Lease.live(s.lease);
  let ping = s => !s.closed && Lease.ping(s.lease);
  let current = (s, slot) => live(s) && slot.state != Retired;
  let private_channel = (s, channel) => s.config.private_channel(channel);
  let occupied = s => Hashtbl.length(s.slots) > 0;
  let send = (s, frame) => Lwt.async(() => Delivery.enqueue(s.delivery, frame));
  let terminal = (s, channel, reason) =>
    send(s, Frame.terminal(~channel, label(reason)));
  let detach = binding =>
    Lwt.async(() => Lwt.catch(binding.detach, _ => Lwt.return_unit));
  let size = fun
    | Event(frame) => String.length(frame)
    | Refresh(Frame.Replace(value)) => String.length(Yojson.Basic.to_string(value))
    | Refresh(_) | Finish(_) => 0;
  let take = (s, slot) => {
    let (work, bytes) = Queue.take(slot.pending);
    s.staged = s.staged - bytes;
    work;
  };
  let retire = (s, channel, slot, reason) =>
    if (slot.state != Retired) {
      let state = slot.state;
      slot.state = Retired;
      Hashtbl.remove(s.slots, channel);
      while (!Queue.is_empty(slot.pending)) {ignore(take(s, slot))};
      if (live(s)) {
        switch (reason) {
        | Some(reason) when slot.finishing =>
          Lwt.async(() => Delivery.enqueue_terminal(s.delivery, channel,
            Frame.terminal(~channel, label(reason))));
        | _ => Option.iter(terminal(s, channel), reason)
        };
      };
      if (!occupied(s)) {
        Lease.disarm(s.lease);
        Delivery.set_strict(s.delivery, false);
      };
      switch (state) { | Initializing(binding) | Active(binding) => detach(binding) | _ => () };
    };
  let stop = s => {
    s.closed = true;
    Delivery.close(s.delivery);
    Hashtbl.to_seq(s.slots) |> List.of_seq |> List.iter(((channel, slot)) =>
      retire(s, channel, slot, None));
  };
  let unsubscribe = (s, channel) =>
    Option.iter(slot => {
      if (!slot.finishing) {retire(s, channel, slot, None)};
    }, Hashtbl.find_opt(s.slots, channel));
  let reject = (s, channel, reason) =>
    switch (Hashtbl.find_opt(s.slots, channel)) {
    | None => terminal(s, channel, reason)
    | Some(slot) when slot.finishing => ()
    | Some(slot) => retire(s, channel, slot, Some(reason))
    };

  /* Drain under the owner lock. A refresh followed by finish must put the
     replacement credential on the wire before the terminal frame. */
  let snapshot = (s, channel, slot, binding, credential) => {
    let* view = binding.load_snapshot();
    if (current(s, slot)) {
      send(s, Frame.private_snapshot(~channel, ~credential,
        ~last_processed=Action_guard.last_processed(binding.execution.cursor), view));
    };
    Lwt.return_unit;
  };
  let rec drain = (s, channel, slot, binding) =>
    if (!current(s, slot) || Queue.is_empty(slot.pending)) {
      Lwt.return_unit;
    } else {
      let* () = switch (take(s, slot)) {
      | Event(frame) => send(s, frame); Lwt.return_unit
      | Refresh(change) => snapshot(s, channel, slot, binding, change)
      | Finish(reason) => retire(s, channel, slot, Some(reason)); Lwt.return_unit
      };
      drain(s, channel, slot, binding);
    };
  let run = (s, channel, slot, binding, task) =>
    Lwt.no_cancel(Lwt.catch(
      () => binding.serial(() =>
        if (current(s, slot)) {
          slot.running = true;
          /* A different binding may have finished this one while we
             waited for the shared owner. Drain its output, not the task. */
          let* () = if (slot.finishing) {Lwt.return_unit} else {
            Lwt.catch(task, exn => slot.finishing ? Lwt.return_unit : Lwt.fail(exn));
          };
          let* () = drain(s, channel, slot, binding);
          slot.running = false;
          Lwt.return_unit;
        } else {Lwt.return_unit}),
      _ => {retire(s, channel, slot, Some(Resync)); Lwt.return_unit},
    ));
  let enqueue = (s, channel, slot, work) =>
    if (current(s, slot) && !slot.finishing) {
      let bytes = size(work);
      if (Queue.length(slot.pending) >= 50 || s.staged + bytes > Delivery.max_bytes) {
        s.close(1011);
      } else {
        switch (work) {
        | Finish(_) => slot.finishing = true
        | _ => ()
        };
        s.staged = s.staged + bytes;
        Queue.add((work, bytes), slot.pending);
        switch (slot.state) {
        | Active(binding) when !slot.running =>
          slot.running = true;
          Lwt.async(() => run(s, channel, slot, binding, () => Lwt.return_unit));
        | _ => ()
        };
      };
    };
  let select = (s, channel) =>
    if (live(s)) {
      switch (Hashtbl.find_opt(s.slots, channel)) {
      | Some({state: Active(_), _} as slot) => enqueue(s, channel, slot, Refresh(Keep))
      | Some(_) => ()
      | None when Hashtbl.length(s.slots) >= 32 => terminal(s, channel, Busy)
      | None =>
        incr(next_generation);
        Hashtbl.add(s.slots, channel, {
          generation: next_generation^, state: Selected, running: false, finishing: false, pending: Queue.create(),
        });
        Delivery.set_strict(s.delivery, true);
        Lease.arm(s.lease);
      };
    };
  let attach = (s, request, channel, payload) =>
    switch (Hashtbl.find_opt(s.slots, channel)) {
    | Some({state: Selected, _}) when s.admissions >= 32 => reject(s, channel, Busy)
    | Some({state: Selected, _} as slot) =>
      s.admissions = s.admissions + 1;
      slot.state = Attaching;
      let push = enqueue(s, channel, slot);
      let target = {
        channel, generation: slot.generation, current: () => current(s, slot),
        emit: data => push(Event(Frame.custom_event(data, ~channel, ""))),
        refresh: (~credential=Frame.Keep, ()) => push(Refresh(credential)),
        finish: reason => switch (slot.state) {
        | Active(_) => push(Finish(reason))
        | _ => retire(s, channel, slot, Some(reason))
        },
      };
      Lwt.async(() => Lwt.catch(() => {
        /* Unsubscribing fences the slot, not the outstanding hook. */
        let* result = Lwt.finalize(
          () => s.config.attach(request, target, payload),
          () => {s.admissions = s.admissions - 1; Lwt.return_unit},
        );
        switch (result) {
        | Error(reason) => retire(s, channel, slot, Some(reason)); Lwt.return_unit
        | Ok(binding) when !current(s, slot) => detach(binding); Lwt.return_unit
        | Ok(binding) =>
          slot.state = Initializing(binding);
          slot.running = true;
          run(s, channel, slot, binding, () => {
            let* () = snapshot(s, channel, slot, binding, binding.credential);
            if (current(s, slot)) {slot.state = Active(binding)};
            Lwt.return_unit;
          });
        };
      }, _ => {retire(s, channel, slot, Some(Denied)); Lwt.return_unit}));
    | _ => reject(s, channel, Invalid_attach)
    };

  let command = (s, frame: Frame.command) => {
    let channel = frame.channel;
    switch (Hashtbl.find_opt(s.slots, channel)) {
    | None =>
      if (live(s) && private_channel(s, channel) && !Delivery.terminal_pending(s.delivery, channel)) {
        terminal(s, channel, Resync);
      };
      Lwt.return_unit;
    | Some({finishing: true, _}) => Lwt.return_unit
    | Some({state: Active(binding), _} as slot) =>
      run(s, channel, slot, binding, () => {
        let owner = binding.execution;
        let execution: Realtime_actions.execution = {
          ...owner,
          authorize: () => {
            let* allowed = owner.authorize();
            let authorized = switch (allowed) {
            | Ok(scope) => Action_guard.matches_scope(owner.cursor, scope)
            | Error(_) => false
            };
            if (slot.finishing) {
              Lwt.fail(Exit);
            } else if (!current(s, slot) || !authorized) {
              retire(s, channel, slot, Some(Revoked));
              Lwt.return(Error("revoked"));
            } else {Lwt.return(allowed)};
          },
          apply: (db, action) =>
            current(s, slot) && !slot.finishing ? owner.apply(db, action) : Lwt.return(Mutation_result.NoAck),
        };
        let* result = Realtime_actions.command(execution, frame);
        let ack = (~error=?, status) =>
          if (current(s, slot)) {
            let reply = Frame.ack(~channel, ~action_id=frame.action_id, ~status, ~error?, ());
            /* The next command can use the confirmed view as soon as ok
               arrives. Never stage behind a terminal that ends the FIFO. */
            if (status == "ok" && !slot.finishing && !Queue.is_empty(slot.pending)) {
              enqueue(s, channel, slot, Event(reply));
            } else {send(s, reply)};
          };
        let resync = () => if (!slot.finishing) {retire(s, channel, slot, Some(Resync))};
        switch (result) {
        | NoAck => resync(); Lwt.return_unit
        | Ack(Error(error)) =>
          if (result == Action_claim.conflict) {
            ack(~error, "error");
            resync();
          } else if (result == Action_claim.unavailable ||
                     Action_guard.last_processed(owner.cursor) < frame.sequence) {
            resync();
          } else {ack(~error, "error")};
          Lwt.return_unit;
        | Ack(Ok(())) => ack("ok"); Lwt.return_unit
        | Ack_after_commit(publish) =>
          /* Delivery loss never suppresses an already committed effect. */
          let* () = Lwt.catch(publish, exn => {
            /* The commit is known even if its notification failed. */
            if (current(s, slot)) {
              send(s, Frame.ack(~channel, ~action_id=frame.action_id, ~status="ok", ()));
            };
            Lwt.fail(exn);
          });
          ack("ok");
          Lwt.return_unit;
        };
      })
    | _ => reject(s, channel, Resync); Lwt.return_unit
    };
  };
};

type subscriber = {
  websocket: Dream.websocket,
  delivery: Delivery.t,
};
type t = {
  channels: Hashtbl.t(string, list(subscriber)),
  mutex: Lwt_mutex.t,
  managed: Hashtbl.t(int, Delivery.t),
  adapter: Adapter.packed,
  handle_disconnect: option((Realtime_actions.broadcast_fn, string) => Lwt.t(unit)),
  make_delivery: (int, Dream.websocket, unit => Lwt.t(unit)) => Delivery.t,
};

let create = (~adapter, ~handle_disconnect, ~make_delivery) => {
  channels: Hashtbl.create(32),
  mutex: Lwt_mutex.create(),
  managed: Hashtbl.create(8),
  adapter,
  handle_disconnect,
  make_delivery,
};

let manage = (t, id, delivery) => Hashtbl.replace(t.managed, id, delivery);
let release = (t, id) => Hashtbl.remove(t.managed, id);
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
    if (Option.is_none(find(t, websocket)) &&
        !Hashtbl.fold((_, d, found) => found || d === peer.delivery, t.managed, false)) {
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

let register = (t, ~connection_id, ~live, websocket, channel) =>
  Lwt_mutex.with_lock(t.mutex, () => {
    if (!live()) {raise(Exit)};

    let members = subscribers(t, channel);
    let peer = switch (find(t, websocket)) {
    | Some(peer) => peer
    | None => {
        websocket,
        delivery: switch (Hashtbl.find_opt(t.managed, connection_id)) {
          | Some(queue) => queue
          | None => t.make_delivery(connection_id, websocket, () => failed(t, websocket))
        },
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

let subscribe = (t, ~connection_id, ~live=() => true, ~load_snapshot, ~snapshot_revision=?, websocket, channel) =>
  Lwt.catch(
    () => {
      /* LISTEN first: changes during snapshot loading must reach this peer. */
      let* peer = register(t, ~connection_id, ~live, websocket, channel);
      if (!live()) {raise(Exit)};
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
    fun
    | Exit => Lwt.return_none
    | exn => {
      Printf.eprintf("[resync] subscribe failed: %s\n%!", Printexc.to_string(exn));
      Lwt.return_none;
    },
  );
