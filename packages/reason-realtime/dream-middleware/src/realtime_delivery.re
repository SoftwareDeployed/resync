/* One FIFO per subscribed connection. The writer and scheduler are
   injected so delivery never needs a channel registry or a Dream socket. */
open Lwt.Syntax;
type outcome = [ | `Sent | `Timeout | `Error];

let send = (~sleep=Lwt_unix.sleep, write, message): Lwt.t(outcome) =>
  Lwt.catch(
    () => Lwt.pick([
      {let* () = write(message); Lwt.return(`Sent);},
      {let* () = sleep(2.0); Lwt.return(`Timeout);},
    ]),
    _ => Lwt.return(`Error),
  );

let max_pending = 50;
let max_bytes = 16777216;
let batch_size = 32;

type t = {
  pending: Queue.t((string, option(string))),
  mutable writing: list(string),
  write: string => Lwt.t(outcome),
  schedule: (unit => Lwt.t(unit)) => unit,
  on_failure: unit => Lwt.t(unit),
  mutable finishing: option((Lwt.t(unit), Lwt.u(unit))),
  mutable draining: bool,
  mutable strict: bool,
  mutable protected_batch: bool,
  mutable bytes: int,
  mutable closed: bool,
};

let schedule_drain = drain =>
  Lwt.async(() => {
    let* () = Lwt_unix.sleep(0.01);
    drain();
  });

let create = (~schedule=schedule_drain, ~strict=false, ~write, ~on_failure, ()) => {
  pending: Queue.create(),
  writing: [],
  write,
  schedule,
  on_failure,
  finishing: None,
  draining: false,
  strict,
  protected_batch: false,
  bytes: 0,
  closed: false,
};

let set_strict = (queue, enabled) => {
  queue.strict = enabled;
  if (enabled && queue.draining) {queue.protected_batch = true};
};
let is_strict = queue => queue.strict || queue.protected_batch;
let is_closed = queue => queue.closed;

let close = queue => {
  queue.closed = true;
  queue.draining = false;
  Queue.clear(queue.pending);
  queue.writing = [];
  Option.iter(((_, release)) => Lwt.wakeup_later(release, ()), queue.finishing);
  queue.finishing = None;
};

/* Stop accepting broadcasts so they cannot evict a terminal error or
   keep the socket open. The existing writer still owns the last batch. */
let finish = queue =>
  switch (queue.finishing) {
  | Some((done_, _)) => done_
  | None when !queue.draining =>
    close(queue);
    Lwt.return_unit;
  | None =>
    let waiter = Lwt.wait();
    queue.finishing = Some(waiter);
    fst(waiter);
  };

let fail = queue =>
  if (queue.closed) {Lwt.return_unit} else {
    close(queue);
    queue.on_failure();
  };

let take = queue => {
  let (frame, channel) = Queue.take(queue.pending);
  Option.iter(id => queue.writing = [id, ...queue.writing], channel);
  queue.bytes = queue.bytes - String.length(frame);
  frame;
};

let next = queue => {
  let count = min(batch_size, Queue.length(queue.pending));
  Realtime_frame.batch(List.init(count, _ => take(queue)));
};

let rec drain = queue =>
  switch (next(queue)) {
  | None =>
    queue.draining = false;
    queue.protected_batch = false;
    if (Option.is_some(queue.finishing)) {close(queue)};
    Lwt.return_unit;
  | Some(payload) =>
    let* result = Lwt.catch(() => queue.write(payload), _ => Lwt.return(`Error));
    queue.writing = [];
    switch (result) {
    | `Sent => drain(queue)
    | `Timeout | `Error =>
      fail(queue)
    };
  };

/* Keep a finishing channel fenced only through its terminal write.
   The bounded FIFO and current batch are the entire retention window. */
let terminal_pending = (queue, channel) =>
  List.mem(channel, queue.writing) ||
  Queue.fold((found, (_, id)) => found || id == Some(channel), false, queue.pending);

let push = (queue, channel, payload) => {
  let full = Queue.length(queue.pending) >= max_pending;
  if (queue.closed || Option.is_some(queue.finishing)) {
    Lwt.return_unit;
  } else if (is_strict(queue)
             && (full || queue.bytes + String.length(payload) > max_bytes)) {
    fail(queue);
  } else {
    if (full) {ignore(take(queue))};
    /* A terminal frame is still protected after the last slot retires. */
    if (queue.strict) {queue.protected_batch = true};
    Queue.add((payload, channel), queue.pending);
    queue.bytes = queue.bytes + String.length(payload);
    try {
      if (!queue.draining) {
        queue.draining = true;
        queue.schedule(() => drain(queue));
      };
      Lwt.return_unit;
    } {
    | _ => fail(queue)
    };
  };
};
let enqueue = (queue, payload) => push(queue, None, payload);
let enqueue_terminal = (queue, channel, payload) => push(queue, Some(channel), payload);
