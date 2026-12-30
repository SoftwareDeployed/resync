/* One Durable Object per enabled application, not per Dream process.
   Attachments survive hibernation. PostgreSQL remains the source of truth. */
module W = Workers;
module P = Js.Promise;
module Protocol = EdgeProtocol;

let (let*) = (promise, f) => P.then_(f, promise);

type app = {
  id: string,
  prefix: string,
  origin: string,
  mount: string,
  scope: Js.Undefined.t(string),
};

type config = {app: app, prefix: string, token: string};
type t = {
  ctx: W.context,
  env: W.env,
  config: option(config),
  mutable queue: P.t(unit),
  mutable pending: int,
};

let cloudflareEnabled = env =>
  W.variable(env, "RESYNC_CLOUDFLARE")->Js.Json.decodeString == Some("true");

let validToken = Js.Re.fromString("^[a-zA-Z0-9_-]{32,128}$");
let edgeToken = (app: app, env) => {
  let variable = suffix => W.variable(env, app.prefix ++ suffix)->Js.Json.decodeString;
  switch (app.scope->Js.Undefined.toOption, variable("_REALTIME"), variable("_EDGE_TOKEN")) {
  | (Some(_), Some("cloudflare"), Some(token)) when cloudflareEnabled(env) && validToken->Js.Re.test(~str=token) =>
    Some(token)
  | _ => None
  };
};

let configured = (apps, env, matches) =>
  apps->Js.Array.find(~f=app => Option.is_some(app.scope->Js.Undefined.toOption) && matches(app))
  ->Option.bind(app =>
      switch (app.scope->Js.Undefined.toOption, edgeToken(app, env)) {
      | (Some(scope), Some(token)) => Some({app, token, prefix: scope ++ ":"})
      | _ => None
      }
    );

/* A service binding may request a re-read of one subscribed scope after a
   commit. There is no public invalidation route or caller-supplied payload. */
let committed = (apps, env, appId, channelId) => {
  let app = configured(apps, env, app => Some(app.id) == Js.Json.decodeString(appId));
  switch (app, Js.Json.decodeString(channelId)->Option.bind(Protocol.channel)) {
  | (Some({app, _}), Some(id)) =>
    W.refresh(W.getByName(W.realtime(env), app.id), id)
  | _ => Js.Exn.raiseTypeError("Expected an enabled app and a channel UUID")
  };
};

let ping = {|{"type":"ping"}|};
let pong = {|{"type":"pong"}|};

let make = (apps, ctx, env) => {
  let config = configured(apps, env, app =>
    W.equals(W.objectId(ctx), W.idFromName(W.realtime(env), app.id))
  );
  W.setAutoResponse(ctx, W.autoResponse(ping, pong));
  {ctx, env, config, queue: P.resolve(), pending: 0};
};

let upgradeSocket = (hub, request) => {
  let header = name => W.header(W.headers(request), name)->Js.Null.toOption;
  let upgrade = header("upgrade") |> Option.map(Js.String.toLowerCase);
  switch (hub.config) {
  | Some({app, _})
      when W.method_(request) == "GET"
        && W.url(request) == app.origin ++ app.mount ++ "/_events"
        && header("origin") == Some(app.origin)
        && upgrade == Some("websocket") =>
    let (client, server) = W.pair();
    W.accept(hub.ctx, server);
    W.attach(server, [||]);
    W.upgrade(Js.null, {"status": 101, "webSocket": client})
  | _ => W.empty(Js.null, {"status": 403})
  };
};

let channels = socket =>
  W.attachment(socket)->Js.Nullable.toOption->Option.value(~default=[||]);

let send = (socket, message) =>
  if (W.readyState(socket) == 1) {
    try (W.send(socket, message)) {
    | _ => W.close(socket, 1011, "Reconnect for current state")
    };
  };

let resubscribe = socket => W.close(socket, 1012, "Resubscribe for current state");
let subscribers = (hub, id, f) =>
  W.peers(hub.ctx)->Js.Array.forEach(~f=peer =>
    if (channels(peer)->Js.Array.includes(~value=id)) {
      f(peer);
    }
  );

let publish = (hub, id, snapshot) => subscribers(hub, id, peer => send(peer, snapshot));

/* Serialize snapshots with writes so an earlier read cannot overwrite a
   newer broadcast. A rejected operation must not poison the next one. */
let ordered = (hub, run) => {
  hub.pending = hub.pending + 1;
  let result = P.then_(run, hub.queue);
  let release = _ => {
    hub.pending = hub.pending - 1;
    P.resolve();
  };
  hub.queue = result |> P.then_(release) |> P.catch(release);
  result;
};

let command = (hub, config, channel, command) => {
  let {app, token, prefix} = config;
  let request = W.post(app.origin ++ app.mount ++ "/api/resync/frame", {
    "method": "POST",
    "redirect": "manual",
    "signal": W.timeout(15000),
    "headers": {"content-type": "application/json", "x-resync-edge-token": token},
    "body": Protocol.body(~subscription=prefix ++ channel, command),
  });
  let* response = W.fetch(W.getByName(W.containers(hub.env), app.id), request);
  if (W.status(response) != 200) {
    Js.Exn.raiseError("Native command unavailable");
  };
  let* payload = W.json(response);
  P.resolve(Protocol.reply(~channel, ~command, payload));
};

let select = (hub, config, id) => {
  let* result = command(hub, config, id, Select);
  switch (result) {
  | Selected(snapshot) => P.resolve(snapshot)
  | _ => Js.Exn.raiseError("Expected a snapshot")
  };
};

let handle = (hub, config, socket, message) => {
  let current = channels(socket);
  let prefix = config.prefix;
  let invalid = reason => P.resolve(W.close(socket, 1008, reason));
  if (W.readyState(socket) != 1) {
    P.resolve();
  } else {
    switch (message: Protocol.message) {
    | Unsubscribe(target) =>
      W.attach(socket, current->Js.Array.filter(~f=id => target != id && target != prefix ++ id));
      P.resolve()
    | Subscribe(subscription) =>
      switch (Protocol.selection(~prefix, ~current, subscription)) {
      | None => invalid("Invalid selection")
      | Some(id) =>
        /* Dream must accept the scope before granting membership. */
        let* snapshot = select(hub, config, id);
        if (W.readyState(socket) == 1) {
          let others = current->Js.Array.filter(~f=other => other != id);
          W.attach(socket, [|id|]->Js.Array.concat(~other=others));
          send(socket, snapshot);
        };
        P.resolve()
      }
    | Write(target, action) when prefix == "list:" =>
      switch (Protocol.writeChannel(~current, target)) {
      | None => invalid("Not subscribed")
      | Some(id) =>
        command(hub, config, id, Mutate(action))
        |> P.then_(result => {
             switch (result: Protocol.reply) {
             | Committed(snapshot, ack) =>
               publish(hub, id, snapshot);
               send(socket, ack);
             | Rejected(ack) => send(socket, ack)
             | Selected(_) => Js.Exn.raiseError("Missing acknowledgment")
             };
             P.resolve();
           })
        |> P.catch(_ => P.resolve(subscribers(hub, id, resubscribe)))
      }
    | _ => invalid("Unsupported command")
    };
  };
};

let webSocketMessage = (hub, socket, data) =>
  switch (hub.config, Protocol.parse(data)) {
  | (None, _) => P.resolve(resubscribe(socket))
  | (_, Ping) => P.resolve(send(socket, pong))
  | (_, Invalid(code, reason)) => P.resolve(W.close(socket, code, reason))
  | (_, _) when hub.pending >= 64 => P.resolve(W.close(socket, 1013, "Busy"))
  | (Some(config), message) =>
    ordered(hub, () => handle(hub, config, socket, message))
    |> P.catch(_ => P.resolve(resubscribe(socket)))
  };

let refresh = (hub, channel) =>
  ordered(hub, () => {
    let target = Js.Undefined.toOption(channel);
    let active = Js.Set.make();
    W.peers(hub.ctx)->Js.Array.forEach(~f=peer =>
      channels(peer)->Js.Array.forEach(~f=id =>
        if (target == None || target == Some(id)) {
          active->Js.Set.add(~value=id)->ignore;
        }
      )
    );
    /* One read per active scope; none while the app has no subscribers. */
    let ids = Js.Set.toArray(active);
    let rec next = (index, count) =>
      if (index == Array.length(ids)) {
        P.resolve(count);
      } else {
        let id = ids[index];
        let* refreshed =
          select(hub, Option.get(hub.config), id)
          |> P.then_(snapshot => {
               publish(hub, id, snapshot);
               P.resolve(1);
             })
          |> P.catch(_ => {
               subscribers(hub, id, resubscribe);
               if (Option.is_some(target)) {
                 Js.Exn.raiseError("Snapshot refresh failed");
               };
               P.resolve(0);
             });
        next(index + 1, count + refreshed);
      };
    next(0, 0);
  });

let webSocketClose = (socket, code) =>
  if (code != 1006) {
    W.close(socket, code == 1005 ? 1000 : code, "");
  };

let webSocketError = socket => W.close(socket, 1011, "Socket error");
