/* Optional request/response transport for snapshot-based stores. The edge
   owns the sockets. Only Dream resolves subscriptions, executes actions and
   renders authoritative snapshots. No subscription or socket lives here. */
open Lwt.Syntax;

let reply = fields =>
  Dream.json(
    ~headers=[("Cache-Control", "no-store")],
    Yojson.Basic.to_string(`Assoc(fields)),
  );

let snapshot = (t: Middleware.t, request, channel) => {
  let* data = t.load_snapshot(request, channel);
  Lwt.return((
    "snapshot",
    Yojson.Basic.from_string(Middleware.wrap_snapshot(~snapshot_revision=?t.snapshot_revision, ~channel, data)),
  ));
};

let mutate = (t: Middleware.t, request, channel, frame) => {
  /* Use the normal validation, SQL transaction, action ledger and ack path.
     An unknown outcome must never be turned into a successful ack. */
  let result = ref(None);
  let* () =
    Realtime_dispatch.mutation(
      ~execute=t.execute,
      ~channel,
      request,
      Realtime_frame.decode_mutation(frame),
      ~send=
        message => {
          result := Some(Yojson.Basic.from_string(message));
          Lwt.return_unit;
        },
      ~close=() => Lwt.return_unit,
    );
  switch (result^) {
  | Some(ack) when Middleware.assoc_string("type", ack) == Some("ack") =>
    if (Middleware.assoc_string("status", ack) == Some("ok")) {
      let* state = snapshot(t, request, channel);
      reply([("ack", ack), state]);
    } else {
      reply([("ack", ack)]);
    }
  | _ => Dream.respond(~status=`Internal_Server_Error, "")
  };
};

let handle = (t: Middleware.t, ~token, request) =>
  switch (Dream.header(request, "X-Resync-Edge-Token")) {
  | Some(supplied)
      when String.length(token) >= 32 && Eqaf.equal(token, supplied) =>
    let* body = Dream.body(request);
    let frame =
      try(Yojson.Basic.from_string(body)) {
      | Yojson.Json_error(_) => `Null
      };

    switch (
      Middleware.assoc_string("type", frame),
      Middleware.assoc_string("subscription", frame),
    ) {
    | (Some("mutation"), _) when Middleware.action_id_of_frame(frame) == None =>
      Dream.respond(~status=`Bad_Request, "")
    | (_, Some(selection)) when Middleware.private_channel(t, selection) =>
      Dream.respond(~status=`Forbidden, "")
    | (Some(("select" | "mutation") as kind), Some(selection)) =>
      let* resolved = t.resolve_subscription(request, selection);
      switch (resolved) {
      | None => Dream.respond(~status=`Not_Found, "")
      | Some(channel) when Middleware.private_channel(t, channel) =>
        Dream.respond(~status=`Forbidden, "")
      | Some(channel) when kind == "select" =>
        let* state = snapshot(t, request, channel);
        reply([state]);
      | Some(channel) =>
        /* The resolved subscription is authoritative even for callers
           forwarding an explicit WebSocket reply channel. */
        switch (Realtime_frame.field("channel", frame)) {
        | None => mutate(t, request, channel, frame)
        | Some(`String(id)) when id == channel => mutate(t, request, channel, frame)
        | _ => Dream.respond(~status=`Bad_Request, "")
        }
      };
    | _ => Dream.respond(~status=`Bad_Request, "")
    };
  | _ => Dream.respond(~status=`Forbidden, "")
  };

let route = (t, ~token) =>
  Dream.post(UniversalRouter.Realtime.frame.path, handle(t, ~token));
