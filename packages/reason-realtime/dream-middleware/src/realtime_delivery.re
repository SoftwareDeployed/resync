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
let batch_size = 32;

type t = {
  pending: Queue.t(string),
  write: string => Lwt.t(outcome),
  schedule: (unit => Lwt.t(unit)) => unit,
  on_failure: unit => Lwt.t(unit),
  mutable finishing: option((Lwt.t(unit), Lwt.u(unit))),
  mutable draining: bool,
  mutable closed: bool,
};

let schedule_drain = drain =>
  Lwt.async(() => {
    let* () = Lwt_unix.sleep(0.01);
    drain();
  });

let create = (~schedule=schedule_drain, ~write, ~on_failure, ()) => {
  pending: Queue.create(),
  write,
  schedule,
  on_failure,
  finishing: None,
  draining: false,
  closed: false,
};

let is_closed = queue => queue.closed;

let close = queue => {
  queue.closed = true;
  queue.draining = false;
  Queue.clear(queue.pending);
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

let next = queue => {
  let count = min(batch_size, Queue.length(queue.pending));
  Realtime_frame.batch(List.init(count, _ => Queue.take(queue.pending)));
};

let rec drain = queue =>
  switch (next(queue)) {
  | None =>
    queue.draining = false;
    if (Option.is_some(queue.finishing)) {close(queue)};
    Lwt.return_unit;
  | Some(payload) =>
    let* result = queue.write(payload);
    switch (result) {
    | `Sent => drain(queue)
    | `Timeout | `Error =>
      /* A normal detach may have closed this queue during the write. */
      if (queue.closed) {
        Lwt.return_unit;
      } else {
        close(queue);
        queue.on_failure();
      }
    };
  };

let enqueue = (queue, payload) => {
  if (!queue.closed && Option.is_none(queue.finishing)) {
    if (Queue.length(queue.pending) >= max_pending) {
      ignore(Queue.take(queue.pending));
    };
    Queue.add(payload, queue.pending);
    if (!queue.draining) {
      queue.draining = true;
      queue.schedule(() => drain(queue));
    };
  };
  Lwt.return_unit;
};
