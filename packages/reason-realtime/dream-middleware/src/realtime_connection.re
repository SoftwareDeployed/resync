/* The connection owns Dream I/O and diagnostic accounting, never channel
   membership. A failed queued write and receive termination can race. */
open Lwt.Syntax;
module Delivery = Realtime_delivery;

/* One timer per socket, independent of receive and application promises.
   A late, buffered ping cannot win a race with a delayed timer callback. */
module Lease = {
  let monotonic = () => Mtime.Span.to_float_ns(Mtime_clock.elapsed()) /. 1e9;
  type t = {
    now: unit => float,
    sleep: float => Lwt.t(unit),
    duration: float,
    expire: unit => unit,
    mutable deadline: option(float),
    mutable timer: option(Lwt.t(unit)),
    mutable expired: bool,
  };
  let create = (~now=monotonic, ~sleep=Lwt_unix.sleep, ~lease_ms=15000, expire) => {
    if (lease_ms <= 0) {invalid_arg("lease_ms must be positive")};
    {now, sleep, duration: float_of_int(lease_ms) /. 1000., expire,
     deadline: None, timer: None, expired: false};
  };
  let disarm = t => {
    t.deadline = None;
    Option.iter(Lwt.cancel, t.timer);
    t.timer = None;
  };
  let live = t => switch (t.deadline) {
  | Some(at) when t.now() >= at =>
    t.expired = true;
    disarm(t);
    t.expire();
    false;
  | _ => !t.expired
  };
  let rec watch = t =>
    switch (t.deadline) {
    | Some(at) when live(t) =>
      let timer = t.sleep(max(0., at -. t.now()));
      t.timer = Some(timer);
      let* () = timer;
      if (!Option.fold(~none=false, ~some=x => x === timer, t.timer)) {
        Lwt.return_unit;
      } else {
        t.timer = None;
        watch(t);
      };
    | _ => Lwt.return_unit
    };
  let arm = t =>
    if (!t.expired && Option.is_none(t.deadline)) {
      t.deadline = Some(t.now() +. t.duration);
      Lwt.async(() => Lwt.catch(() => watch(t), _ => Lwt.return_unit));
    };
  let ping = t => {
    let ok = live(t);
    if (ok && Option.is_some(t.deadline)) {t.deadline = Some(t.now() +. t.duration)};
    ok;
  };
};

/* A socket keeps the request that opened it, and with it whoever that
   request was, for as long as it stays open. Whatever identified the request
   can put a watcher on it. The watcher is called once per socket, before
   anything is read from it, with a function that closes the socket with a
   code. It may call that at once. It returns what to call when the socket
   has ended. A session uses it to take its sockets along when it ends. */
type watcher = (int => unit) => (unit => unit);
let watcher: Dream.field(watcher) =
  Dream.new_field(~name="resync.realtime.watcher", ());
let watch = (request, close) =>
  switch (Dream.field(request, watcher)) {
  | Some(watch) => watch(close)
  | None => (() => ())
  };

let connections = Hashtbl.create(128);
let next_id = ref(0);
let message_count = ref(0);
let last_log_time = ref(0.);

let opened = () => {
  incr(next_id);
  Hashtbl.add(connections, next_id^, ());
  next_id^;
};

let detached = id => Hashtbl.remove(connections, id);
let active = () => Hashtbl.length(connections);

let received = (~channels) => {
  incr(message_count);
  let now = Unix.gettimeofday();
  if (now -. last_log_time^ > 10.) {
    Printf.eprintf(
      "[resync %.6f] stats connections=%d channels=%d messages=%d\n%!",
      now, active(), channels, message_count^,
    );
    last_log_time := now;
    message_count := 0;
  };
};

let send = (websocket, message) =>
  Delivery.send(message => Dream.send(websocket, message), message);

let make_delivery = (id, websocket, on_failure) =>
  Delivery.create(
    ~write=send(websocket),
    ~on_failure=() => {
      detached(id);
      on_failure();
    },
    (),
  );

let close = websocket =>
  Lwt.catch(
    () => Lwt.pick([Dream.close_websocket(websocket), Lwt_unix.sleep(1.)]),
    exn => {
      Printf.eprintf("[resync] close failed: %s\n%!", Printexc.to_string(exn));
      Lwt.return_unit;
    },
  );

let rec receive = (~handle, ~detach, ~stopped, websocket, id, channels) => {
  let* message = Dream.receive(websocket);
  switch (message) {
  /* Dream hands over a message that the close cut short as if it were whole.
     Whoever sent it is gone. */
  | _ when stopped^ => detach(websocket, id)
  /* A client that has closed waits for the server to close as well. */
  | None
  | Some("") =>
    let* () = detach(websocket, id);
    close(websocket);
  | Some(payload) =>
    let* next = Lwt.catch(
      () => handle(websocket, id, channels, payload),
      exn => {
        Printf.eprintf("[resync] conn=%d handler failed: %s\n%!", id, Printexc.to_string(exn));
        Lwt.return(channels);
      },
    );
    let* () = Lwt.pause();
    receive(~handle, ~detach, ~stopped, websocket, id, next);
  };
};

/* While a handler is running, later inputs wait in arrival order. Once this
   many inputs or bytes are waiting the reader stops reading. The input that
   reaches a mark is kept, so one more frame of any accepted size (16 MiB)
   can wait on top of the byte mark. */
let max_buffered_inputs = 32;
let max_buffered_bytes = 1048576;
type input = Frame(string) | Oversized | End;
/* Sockets whose reader has not finished, by connection id. Diagnostic. */
let reading: Hashtbl.t(int, unit) = Hashtbl.create(128);

/* Private handlers never pass application exceptions to Dream's logger.
   The close path fences synchronously, even during a noncancelable commit.

   Reading does not wait for the running handler: a command that outlasts
   the lease would leave the client's pings unread and expire a live session.
   A ping ([heartbeat]) that arrives while other work is unfinished is handled
   at once. Every other input, and the end of input, keeps its arrival order
   and runs one at a time. Reading does pause, pings included, while the
   inbox is at a mark, until the worker takes an input.

   Stopping drops what is waiting and wakes both loops. A handler that is
   already running is left to finish, and so is an eviction the worker is
   waiting for; nothing starts after either. */
let managed = (~heartbeat=_ => false, ~setup, request) =>
  Dream.websocket(~close=false, socket => {
    let id = opened();
    let stopped = ref(false);
    let cleanup = ref(() => Lwt.return_unit);
    let inbox = Queue.create();
    let buffered = ref(0);
    let arrived = Lwt_condition.create();
    let room = Lwt_condition.create();
    let ended = ref(() => ());
    let stop = code =>
      if (!stopped^) {
        stopped := true;
        detached(id);
        ended^();
        Queue.clear(inbox);
        buffered := 0;
        Lwt_condition.broadcast(arrived, ());
        Lwt_condition.broadcast(room, ());
        Lwt.async(() => Lwt.catch(cleanup^, _ => Lwt.return_unit));
        Lwt.async(() => Lwt.catch(() => Dream.close_websocket(~code, socket), _ => Lwt.return_unit));
      };
    ended := watch(request, stop);
    /* Stopped by the watcher itself, before there was anything to call. */
    if (stopped^) {ended^()};
    let serve = () => {
      /* A failed ordinary queue is evicted, not a transport failure.
         Wait for unlink before giving the next input a fresh FIFO. */
      let eviction = ref(None);
      let start = () => {
        let failure = ref(() => Lwt.return_unit);
        let delivery = Delivery.create(~write=send(socket), ~on_failure=() => failure^(), ());
        let (handle, detach) = setup(request, socket, id, delivery, stop);
        cleanup := () => detach(false);
        failure := () => {
          if (Delivery.is_strict(delivery)) {
            stop(1011);
            Lwt.return_unit;
          } else {
            let pending = detach(true);
            cleanup := () => pending;
            eviction := Some(pending);
            pending;
          };
        };
        handle;
      };
      let current = ref((start(), []));
      let running = ref(false);
      let busy = () =>
        (running^ || !Queue.is_empty(inbox)) && Option.is_none(eviction^);
      let full = () =>
        Queue.length(inbox) >= max_buffered_inputs || buffered^ >= max_buffered_bytes;
      let queue = input => {
        Queue.add(input, inbox);
        Lwt_condition.signal(arrived, ());
      };
      let rec wait_for_room = () =>
        if (full() && !stopped^) {
          let* () = Lwt_condition.wait(room);
          wait_for_room();
        } else {Lwt.return_unit};
      let rec read = () =>
        if (stopped^) {Lwt.return_unit} else {
          let* input = Dream.receive(socket);
          switch (input) {
          | _ when stopped^ => Lwt.return_unit
          | None | Some("") => queue(End); Lwt.return_unit
          | Some(payload) when String.length(payload) > 16777216 =>
            queue(Oversized); Lwt.return_unit
          | Some(payload) when busy() && heartbeat(payload) =>
            let (handle, channels) = current^;
            let* _ = handle(channels, payload);
            let* () = Lwt.pause();
            read();
          | Some(payload) =>
            buffered := buffered^ + String.length(payload);
            queue(Frame(payload));
            let* () = wait_for_room();
            let* () = Lwt.pause();
            read();
          };
        };
      let rec next = () =>
        if (stopped^) {Lwt.return(End)} else if (Queue.is_empty(inbox)) {
          let* () = Lwt_condition.wait(arrived);
          next();
        } else {Lwt.return(Queue.take(inbox))};
      let rec work = () => {
        let* input = next();
        switch (input) {
        | _ when stopped^ => Lwt.return_unit
        | End => stop(1000); Lwt.return_unit
        | Oversized => stop(1009); Lwt.return_unit
        | Frame(payload) =>
          buffered := buffered^ - String.length(payload);
          Lwt_condition.signal(room, ());
          let* () = switch (eviction^) {
          | None => Lwt.return_unit
          | Some(pending) =>
            let* () = pending;
            /* The reader can stop the socket during this wait. */
            if (!stopped^) {
              current := (start(), []);
              eviction := None;
            };
            Lwt.return_unit;
          };
          if (stopped^) {Lwt.return_unit} else {
            let (handle, channels) = current^;
            running := true;
            let* channels = Lwt.finalize(
              () => handle(channels, payload),
              () => {running := false; Lwt.return_unit},
            );
            current := (handle, channels);
            let* () = Lwt.pause();
            work();
          };
        };
      };
      Hashtbl.replace(reading, id, ());
      Lwt.async(() => Lwt.finalize(
        () => Lwt.catch(read, _ => {stop(1011); Lwt.return_unit}),
        () => {Hashtbl.remove(reading, id); Lwt.return_unit},
      ));
      work();
    };
    Lwt.catch(() => stopped^ ? Lwt.return_unit : serve(), _ => {stop(1011); Lwt.return_unit});
  });

let websocket = (~handle, ~detach, request) =>
  Dream.websocket(~close=false, socket => {
    let id = opened();
    /* Closing ends the reads below, which detach the socket as usual. */
    let stopped = ref(false);
    let ended = watch(request, code => {
      stopped := true;
      Lwt.async(() => Lwt.catch(() => Dream.close_websocket(~code, socket), _ => Lwt.return_unit));
    });
    Lwt.finalize(
      () => Lwt.catch(
        () => receive(~handle=handle(request), ~detach, ~stopped, socket, id, []),
        exn => {
          Printf.eprintf("[resync] conn=%d fatal error: %s\n%!", id, Printexc.to_string(exn));
          detached(id);
          Lwt.return_unit;
        },
      ),
      () => {ended(); Lwt.return_unit},
    );
  });
