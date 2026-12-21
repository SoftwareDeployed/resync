/* The connection owns Dream I/O and diagnostic accounting, never channel
   membership. A failed queued write and receive termination can race. */
open Lwt.Syntax;
module Delivery = Realtime_delivery;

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

let rec receive = (~handle, ~detach, websocket, id, channels) => {
  let* message = Dream.receive(websocket);
  switch (message) {
  | None => detach(websocket, id)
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
    receive(~handle, ~detach, websocket, id, next);
  };
};

let websocket = (~handle, ~detach, request) =>
  Dream.websocket(~close=false, socket => {
    let id = opened();
    Lwt.catch(
      () => receive(~handle=handle(request), ~detach, socket, id, []),
      exn => {
        Printf.eprintf("[resync] conn=%d fatal error: %s\n%!", id, Printexc.to_string(exn));
        detached(id);
        Lwt.return_unit;
      },
    );
  });
