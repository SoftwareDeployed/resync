let setActionId = (dict, actionId) => {
  if (!UUID.isValidKey(actionId)) {
    invalid_arg("actionId must be a valid UUID");
  };
  StoreJson.Object.setString(dict, "actionId", actionId);
};

[@melange_only]
let mutationFrameString = (~channel=?, actionId: string, action: StoreJson.json) =>
  StoreJson.stringify(
    json => json,
    StoreJson.Object.make(dict => {
      StoreJson.Object.setString(dict, "type", "mutation");
      Option.iter(StoreJson.Object.setString(dict, "channel"), channel);
      setActionId(dict, actionId);
      StoreJson.Object.setJson(dict, "action", action);
    }),
  );

/* A session command explicitly names its subscription. It is never
   accepted by the ordinary, durable mutation dispatch path. */
let positionedCommandFrameString = (~channel, ~actionId, ~sequence, ~action) =>
  StoreJson.stringify(
    json => json,
    StoreJson.Object.make(dict => {
      StoreJson.Object.setString(dict, "type", "command");
      StoreJson.Object.setString(dict, "channel", channel);
      setActionId(dict, actionId);
      StoreJson.Object.setFloat(dict, "sequence", sequence);
      StoreJson.Object.setJson(dict, "action", action);
    }),
  );

let commandFrameString = (~channel, ~actionId, ~sequence, ~action) =>
  positionedCommandFrameString(~channel, ~actionId, ~sequence=float_of_int(sequence), ~action);

[@native_only]
let mutationFrameString = (~channel as _=?, _actionId, _action) => "";

[@melange_only]
let selectFrameString = (subscription: string, updatedAt: float) =>
  StoreJson.stringify(
    json => json,
    StoreJson.Object.make(dict => {
      StoreJson.Object.setString(dict, "type", "select");
      StoreJson.Object.setString(dict, "subscription", subscription);
      StoreJson.Object.setFloat(dict, "updatedAt", updatedAt);
    }),
  );

[@native_only]
let selectFrameString = (_subscription, _updatedAt) => "";

[@melange_only]
let unsubscribeFrameString = (channel: string) =>
  StoreJson.stringify(
    json => json,
    StoreJson.Object.make(dict => {
      StoreJson.Object.setString(dict, "type", "unsubscribe");
      StoreJson.Object.setString(dict, "channel", channel);
    }),
  );

[@native_only]
let unsubscribeFrameString = (_channel: string) => "";

[@melange_only]
let pingFrameString = () =>
  StoreJson.stringify(
    json => json,
    StoreJson.Object.make(dict => StoreJson.Object.setString(dict, "type", "ping")),
  );

[@native_only]
let pingFrameString = () => "";

let channelIdOfSubscription = (subscription: string): string =>
  {
    let length = String.length(subscription);
    let rec findColon = index =>
      if (index >= length) {
        None;
      } else if (String.get(subscription, index) == ':') {
        Some(index);
      } else {
        findColon(index + 1);
      };
    switch (findColon(0)) {
    | Some(index) => String.sub(subscription, index + 1, length - index - 1)
    | None => subscription
    };
  };

let connectionStateKey = (~eventUrl: string, ~baseUrl: string): string =>
  string_of_int(String.length(baseUrl)) ++ ":" ++ baseUrl ++ eventUrl;

type recovery = Automatic | Manual;

type sessionBinding = {
  attach: unit => StoreJson.json,
  onEnvelope: StoreJson.json => bool,
  ready: unit => bool,
};

type select_request = (string, float);

let hasSelectRequest = (~subscription: string, requests: array(select_request)) =>
  requests->Js.Array.some(~f=((existingSubscription, _updatedAt)) =>
    existingSubscription == subscription
  );

let uniqueSelectRequests = (requests: array(select_request)): array(select_request) =>
  requests->Js.Array.reduce(
    ~f=(acc, ((subscription, _updatedAt) as request)) =>
      if (hasSelectRequest(~subscription, acc)) {
        acc;
      } else {
        acc->Js.Array.concat(~other=[|request|]);
      },
    ~init=[||],
  );

[@native_only]
module Socket = {
  type websocket = unit;

  type websocket_state = {
    last_ping: float,
    last_pong: float,
  };

  type connection_handle = {
    websocketRef: ref(option(websocket)),
    send: string => bool,
    pingIntervalRef: ref(option(int)),
    reconnectTimeoutRef: ref(option(int)),
    connectionState: ref(websocket_state),
    disposedRef: ref(bool),
  };

  let makeHandle = () => {
    let websocketRef = ref(None);
    let pingIntervalRef = ref(None);
    let reconnectTimeoutRef = ref(None);
    let connectionState =
      ref({last_ping: 0.0, last_pong: 0.0});
    let disposedRef = ref(false);

    {
      websocketRef,
      send: _message => false,
      pingIntervalRef,
      reconnectTimeoutRef,
      connectionState,
      disposedRef,
    };
  };

  let disposeHandle = handle => {
    handle.disposedRef := true;
    handle.websocketRef := None;
    handle.pingIntervalRef := None;
    handle.reconnectTimeoutRef := None;
  };

  let sendAction = (~handle: connection_handle, ~actionId: string, ~action: StoreJson.json) => {
    let _ = actionId;
    let _ = action;
    let _ = handle;
    false;
  };

  let sendFrame = (~handle: connection_handle, ~frame: string) => {
    let _ = handle;
    let _ = frame;
    false;
  };

  let subscribeChecked =
      (~subscription: string,
       ~recovery as _: option(recovery)=?,
       ~onSnapshotConfirmed as _=?,
       ~session as _: option(sessionBinding)=?,
       ~updatedAt: float,
       ~onOpen=() => (),
       ~onClose=() => (),
       ~onPatch,
       ~onCustom=?,
       ~onMedia=?,
       ~onError=?,
       ~onSnapshot,
       ~onAck,
       ~eventUrl: string,
       ~baseUrl: string,
       ()) => {
    let _ = subscription;
    let _ = updatedAt;
    let _ = onOpen;
    let _ = onClose;
    let _ = onPatch;
    let _ = onCustom;
    let _ = onMedia;
    let _ = onError;
    let _ = onSnapshot;
    let _ = onAck;
    let _ = eventUrl;
    let _ = baseUrl;
    makeHandle();
  };

  let subscribeSynced = (
    ~subscription, ~updatedAt, ~onOpen=?, ~onClose=?, ~onPatch, ~onCustom=?,
    ~onMedia=?, ~onError=?, ~onSnapshot, ~onAck, ~eventUrl, ~baseUrl, ~owner as _=?, (),
  ) =>
    subscribeChecked(
      ~subscription, ~updatedAt, ~onOpen?, ~onClose?, ~onCustom?, ~onMedia?, ~onError?,
      ~onPatch, ~onSnapshot, ~onAck, ~eventUrl, ~baseUrl, (),
    );

  let losses = () => 0;
  let sessionChecked = (~changed as _, ~losses as _) => ();
};

[@melange_only]
module Socket = {
  type websocket = WebSocket.t;

  external setInterval: (unit => unit, int) => int = "setInterval";
  external clearInterval: int => unit = "clearInterval";
  external setTimeout: (unit => unit, int) => int = "setTimeout";
  external clearTimeout: int => unit = "clearTimeout";
  type response;
  [@mel.get] external responseOk: response => bool = "ok";
  type controller;
  type signal;
  [@mel.new] external controller: unit => controller = "AbortController";
  [@mel.get] external signal: controller => signal = "signal";
  [@mel.send] external abort: controller => unit = "abort";
  external fetch: (string, {. "signal": signal}) => Js.Promise.t(response) = "fetch";

  [@mel.scope "window"] external listen: (string, unit => unit) => unit = "addEventListener";
  [@mel.scope "window"] external unlisten: (string, unit => unit) => unit = "removeEventListener";

  [@mel.scope "document"] external hidden: bool = "hidden";
  [@mel.scope "document"] external listenDocument: (string, unit => unit) => unit = "addEventListener";
  [@mel.scope "document"] external unlistenDocument: (string, unit => unit) => unit = "removeEventListener";

  let pageListeners = (socket: websocket, wake) => {
    let visible = () => if (!hidden) {wake()};
    let close = _event =>
      if (socket->WebSocket.readyState == 0 || socket->WebSocket.readyState == 1) {
        socket->WebSocket.close;
      };
    listen("pageshow", wake);
    listenDocument("visibilitychange", visible);
    listen("pagehide", close);
    listen("beforeunload", close);
    () => {
      unlisten("pageshow", wake);
      unlistenDocument("visibilitychange", visible);
      unlisten("pagehide", close);
      unlisten("beforeunload", close);
    };
  };

  let readyUrlOfHref = href => {
    /* Dream serves /readyz beside /_events, including under a proxy mount. */
    let socket = Webapi.Url.make(href);
    let probe = String.ends_with(Webapi.Url.pathname(socket), ~suffix="/_events") ? "./readyz" : "/readyz";
    let url = Webapi.Url.makeWith(probe, ~base=href);
    Webapi.Url.setProtocol(url, Webapi.Url.protocol(url) == "wss:" ? "https:" : "http:");
    Webapi.Url.setSearch(url, "");
    Webapi.Url.setHash(url, "");
    Webapi.Url.href(url);
  };

  let pingIntervalMs = 5000.0;
  let pingTimeoutMs = 15000.0;

  module Events = RealtimeEventWindow;

  /* Subscription callbacks for a single channel */
  type subscription_callbacks = {
    id: string,
    recovery: recovery,
    mutable closeNotified: bool,
    mutable selectPending: bool,
    mutable serverEnded: bool,
    session: option(sessionBinding),
    onOpen: unit => unit,
    onClose: unit => unit,
    onPatch: (~payload: StoreJson.json, ~timestamp: float) => bool,
    onSnapshot: StoreJson.json => bool,
    onSnapshotConfirmed: unit => unit,
    onAck: (string, string, option(string)) => unit,
    onCustom: option(StoreJson.json => unit),
    onMedia: option(StoreJson.json => unit),
    onError: option(string => unit),
    updatedAt: float,
    subscription: string,
    channel: string,
    disposed: ref(bool),
    events: Events.t,
  };

  /* A socket, with the listeners on the page that belong to it. */
  type wire = {
    socket: websocket,
    unlisten: unit => unit,
  };

  /* One try to connect: ask the server whether it is ready, then open a
     socket. The timer [deadline] ends both. */
  type attempt = {
    controller: controller,
    deadline: int,
    mutable nextProbe: option(int),
    mutable handshake: option(wire),
  };

  type live = {
    wire: wire,
    ping: int,
    mutable lastPing: float,
    mutable lastPong: float,
  };

  /* What a connection is doing. Each phase holds the socket and the timers it
     needs, and [disposeState] gives them up. */
  type phase =
    /* Nobody has subscribed yet. */
    | Idle
    | Connecting(attempt)
    | Open(live)
    /* Lost. The timer [retry] connects again. */
    | Waiting({retry: int})
    /* Lost or released. The next subscriber connects again, but a manual owner
       has to be replaced. */
    | Closed;

  type closeEvent;
  [@mel.get] external closeCode: closeEvent => int = "code";

  /* One write belongs to one subscription, even when several callbacks
     share a broadcast channel. Keep no action payloads here. */
  type pending_ack = {
    actionId: string,
    origin: subscription_callbacks,
    expiry: int,
  };

  /* Multiplexed connection state - shared across all subscriptions */
  type multiplexed_state = {
    key: string,
    mutable phase: phase,
    /* How long to wait when the server is not ready. An attempt that runs out
       of time leaves it to the next one. */
    mutable readyDelay: int,
    mutable onConnected: unit => unit,
    pendingAcks: Hashtbl.t((string, string), pending_ack),
    mutable shared: bool,
    mutable manual: bool,
    /* The code with which the connection was last lost. */
    mutable closeCode: int,
    subscriptions: Js.Dict.t(array(subscription_callbacks)),
    mutable eventUrl: string,
    mutable baseUrl: string,
  };

  [@mel.scope "Reflect"] external deleteState: (Js.Dict.t('a), string) => bool = "deleteProperty";

  /* Global websocket state per URL combination */
  let globalStatesRef: ref(Js.Dict.t(multiplexed_state)) = ref(Js.Dict.empty());

  /* Every connection that somebody is subscribed on, whoever owns it. */
  let subscribed: Js.Set.t(multiplexed_state) = Js.Set.make();

  /* How many connections this page has lost. A socket stays whoever its
     cookies said when it opened, and a page cannot read them. But the server
     closes the sockets of a session that ends. So after a loss, any socket of
     the page may belong to somebody else, until the page has asked again who
     is signed in. */
  let lossCount = ref(0);
  let losses = () => lossCount^;
  /* How many of them an answer has settled. */
  let settledCount = ref(0);

  /* Store owners are explicitly shared with queries, never pooled across
     authenticated scopes. Only legacy standalone queries use the URL map. */
  let createOwner = (~key, ~eventUrl, ~baseUrl) => {
    key, eventUrl, baseUrl,
    phase: Idle,
    readyDelay: 250,
    shared: false,
    manual: false,
    closeCode: 1006,
    onConnected: () => (),
    pendingAcks: Hashtbl.create(8),
    subscriptions: Js.Dict.empty(),
  };

  let getOrCreateStateByKey = (~key: string, ~eventUrl: string, ~baseUrl: string) =>
    switch (globalStatesRef.contents->Js.Dict.get(key)) {
    | Some(state) => state
    | None =>
      let state = createOwner(~key, ~eventUrl, ~baseUrl);
      globalStatesRef.contents->Js.Dict.set(key, state);
      state;
    };

  let getOrCreateState = (~eventUrl: string, ~baseUrl: string) =>
    getOrCreateStateByKey(
      ~key=connectionStateKey(~eventUrl, ~baseUrl),
      ~eventUrl,
      ~baseUrl,
    );

  /* The socket of a connection, which may still be opening. */
  let websocket = state =>
    switch (state.phase) {
    | Connecting({handshake, _}) => Option.map(wire => wire.socket, handshake)
    | Open({wire, _}) => Some(wire.socket)
    | Idle
    | Waiting(_)
    | Closed => None
    };

  let isCurrentWebSocket = (state, ws) =>
    switch (websocket(state)) {
    | Some(current) => current === ws
    | None => false
    };

  let isCurrentAttempt = (state, attempt) =>
    switch (state.phase) {
    | Connecting(current) => current === attempt
    | _ => false
    };

  /* A manual connection that is lost stays lost. */
  let setManual = state => {
    state.manual = true;
    switch (state.phase) {
    | Waiting({retry}) =>
      clearTimeout(retry);
      state.phase = Closed;
    | _ => ()
    };
  };

  /* Probe ownership follows the connection, not the URL: two independent
     stores with the same endpoint must both be allowed to open. */
  let rec openWhenReady = (state, attempt, href, openSocket) => {
    let retry = () =>
      if (isCurrentAttempt(state, attempt)) {
        let delay = state.readyDelay;
        state.readyDelay = min(delay * 2, 10000);
        attempt.nextProbe = Some(setTimeout(() => {
          attempt.nextProbe = None;
          openWhenReady(state, attempt, href, openSocket);
        }, delay));
      };
    fetch(readyUrlOfHref(href), {"signal": signal(attempt.controller)})
    |> Js.Promise.then_(response => {
         if (isCurrentAttempt(state, attempt)) {
           if (responseOk(response)) {state.readyDelay = 250; openSocket()} else {retry()};
         };
         Js.Promise.resolve();
       })
    |> Js.Promise.catch(_ => {retry(); Js.Promise.resolve()})
    |> ignore;
  };

  let forgetAcks = (state, matches) =>
    Hashtbl.filter_map_inplace((_, pending) =>
      if (matches(pending.origin)) {
        clearTimeout(pending.expiry);
        None;
      } else {
        Some(pending);
      },
      state.pendingAcks,
    );

  let hangUp = ({socket, unlisten}) => {
    unlisten();
    socket->WebSocket.close;
  };

  /* Ends the present phase and gives up what belongs to it. */
  let disposeState = state => {
    let phase = state.phase;
    state.phase = Closed;
    forgetAcks(state, _ => true);
    switch (phase) {
    | Idle
    | Closed => ()
    | Waiting({retry}) => clearTimeout(retry)
    | Connecting({controller, deadline, nextProbe, handshake}) =>
      clearTimeout(deadline);
      Option.iter(clearTimeout, nextProbe);
      abort(controller);
      Option.iter(hangUp, handshake);
    | Open({wire, ping, _}) =>
      clearInterval(ping);
      hangUp(wire);
    };
  };

  let sendFrame = (state, frame: string) =>
    switch (state.phase) {
    | Open({wire: {socket, _}, _}) when socket->WebSocket.readyState == 1 =>
      try {
        socket->WebSocket.send_string(frame);
        true;
      } {
      | _ => false
      }
    | _ => false
    };

  let updateLastPong = state =>
    switch (state.phase) {
    | Open(live) => live.lastPong = Js.Date.now()
    | _ => ()
    };

  let updateLastPing = state =>
    switch (state.phase) {
    | Open(live) => live.lastPing = Js.Date.now()
    | _ => ()
    };

  let activeCallbacks = callbacks =>
    callbacks->Js.Array.filter(~f=callbacks => !callbacks.disposed.contents);

  /* Only UUID channels are canonicalized by edge selections. */
  let ackKey = (channel, id) => (
    UUID.hasValidFormat(channel) ? String.lowercase_ascii(channel) : channel,
    String.lowercase_ascii(id),
  );

  let sendWrite = (state, origin: subscription_callbacks, ~actionId, ~sequence, ~action) => {
    let key = ackKey(origin.channel, actionId);
    let previous = Hashtbl.find_opt(state.pendingAcks, key);
    switch (previous) {
    | _ when origin.disposed^ || (state.manual || origin.recovery == Manual) != Option.is_some(sequence) => false
    | _ when Option.is_some(sequence) && Events.needsSnapshot(origin.events) => false
    | Some(pending) when pending.origin !== origin => false
    | _ =>
      let channel = origin.channel;
      let frame = switch (sequence) {
      | Some(sequence) => positionedCommandFrameString(~channel, ~actionId, ~sequence, ~action)
      | None => mutationFrameString(~channel, actionId, action)
      };
      if (sendFrame(state, frame)) {
        /* Store retries own their deadlines. Also bound unanswered writes
           for standalone clients without a store (e.g. NoAck). */
        Option.iter(pending => clearTimeout(pending.expiry), previous);
        let expiry = setTimeout(
          () => Hashtbl.remove(state.pendingAcks, key),
          StoreActionLedger.ackTimeoutMs * (StoreActionLedger.maxRetries + 1),
        );
        let original = switch (previous) {
        | Some(pending) => pending.actionId
        | None => actionId
        };
        Hashtbl.replace(state.pendingAcks, key, {actionId: original, origin, expiry});
        true;
      } else {
        false;
      };
    };
  };

  let routeAck = (state, json) => {
    let text = name =>
      Option.bind(StoreJson.field(json, name), StoreJson.tryDecode(Melange_json.Primitives.string_of_json));
    switch (text("actionId"), text("channel"), text("status")) {
    | (Some(id), Some(channel), Some(("ok" | "error") as status)) when UUID.isValidKey(id) =>
      let key = ackKey(channel, id);
      switch (Hashtbl.find_opt(state.pendingAcks, key)) {
      | Some({actionId, origin, expiry}) when !origin.disposed^ =>
        /* Consume before calling user code: a duplicate in this very batch
           must not reach either this caller or a sibling. */
        Hashtbl.remove(state.pendingAcks, key);
        clearTimeout(expiry);
        origin.onAck(actionId, status, text("error"));
      | _ => ()
      }
    | _ => ()
    };
  };

  /* The first gap triggers one select per channel, not one per listener.
     A dropped or overtaken recovery snapshot is retried on the existing
     heartbeat. No new timer or replay queue outlives the owner. */
  let requestSnapshot = (state, callbacks) =>
    callbacks->Js.Array.find(~f=callback =>
      !callback.disposed^ && Events.needsSnapshot(callback.events)
    ) |> Option.iter(callback => {
      callback.selectPending = sendFrame(state, selectFrameString(callback.subscription, 0.));
      ();
    });

  let safely = f =>
    try {f()} {
    | _ => Js.Console.warn("RealtimeClient: invalid response")
    };

  /* Attach is a one-shot write on the selected manual origin. Never put
     its payload in a retry queue or report a user callback's exception. */
  let selected = (state, callback: subscription_callbacks) =>
    switch (callback.session) {
    | None => callback.onOpen()
    | Some(session) =>
      let sent = callback.selectPending && try {
        let payload = session.attach();
        let frame = StoreJson.Object.make(dict => {
          StoreJson.Object.setString(dict, "type", "attach");
          StoreJson.Object.setString(dict, "channel", callback.channel);
          StoreJson.Object.setJson(dict, "payload", payload);
        });
        !callback.disposed^ && sendFrame(state, StoreJson.stringify(x => x, frame));
      } {
      | _ => false
      };
      if (sent) {safely(callback.onOpen)}
      else {Option.iter(handler => handler("transport"), callback.onError)};
    };

  let routeChannel = (state, callbacks, kind, json) => {
    let each = f => callbacks->Js.Array.forEach(~f=callback =>
      if (!callback.disposed^) {safely(() => f(callback))}
    );
    let payload = () =>
      StoreJson.requiredField(~json, ~fieldName="payload", ~decode=value => value);
    switch (kind) {
    | "patch" =>
      let data = Option.value(StoreJson.field(json, "payload"), ~default=json);
      let timestamp = switch (StoreJson.optionalField(
        ~json, ~fieldName="timestamp", ~decode=Melange_json.Primitives.float_of_json,
      )) {
      | Some(value) => value
      | None => Js.Date.now()
      };
      /* During a rolling upgrade older Dream servers nest the entire
         PostgreSQL patch. Never use arbitrary row IDs as event metadata. */
      let envelope =
        if (StoreJson.field(json, "eventId") == None
            && StoreJson.field(data, "type") == Some(Melange_json.Primitives.string_to_json("patch"))) {
          data;
        } else {
          json;
        };
      let id = Events.identity(envelope);
      let revision = Option.bind(id, _ => Events.revision(envelope));
      let gap = ref(false);
      each(callback => switch (Events.accept(callback.events, id, ~revision)) {
      | Deliver =>
        let applied = try {callback.onPatch(~payload=data, ~timestamp)} {
        | _ =>
          Js.Console.warn("RealtimeClient: patch handler failed");
          false;
        };
        if (!applied && !callback.disposed^) {
          Option.iter(n => {
            Events.requireSnapshot(callback.events, n);
            gap := true;
          }, revision);
        };
      | RequestSnapshot => gap := true
      | Ignore => ()
      });
      if (gap^) {requestSnapshot(state, callbacks)};
    | "snapshot" =>
      /* Complete the select before any listener can reject or subscribe again. */
      each(callback => callback.selectPending = false);
      each(callback => {
        /* Rotate credentials even if the accompanying view is stale.
           Full session views carry their revision inside the payload. */
        let accepted = switch (callback.session) {
        | None => true
        | Some(binding) => binding.onEnvelope(json)
        };
        if (accepted && !callback.disposed^) {
          let data = payload();
          let revision = Events.revision(Option.is_some(callback.session) ? data : json);
          if (Events.acceptsSnapshot(callback.events, revision)
              && callback.onSnapshot(data) && !callback.disposed^) {
            Events.confirmedSnapshot(callback.events, revision);
            callback.onSnapshotConfirmed();
          };
        };
      });
    | "custom" =>
      let data = payload();
      let id = Events.identity(json);
      each(callback => Option.iter(handler =>
        if (Option.fold(~none=true, ~some=binding => binding.ready(), callback.session)
            && Events.accept(callback.events, id, ~revision=None) == Deliver) {handler(data)},
        callback.onCustom,
      ));
    | "media" =>
      let data = payload();
      each(callback => Option.iter(handler => handler(data), callback.onMedia));
    | "error" =>
      let message = StoreJson.requiredField(
        ~json, ~fieldName="message", ~decode=Melange_json.Primitives.string_of_json,
      );
      each(callback => {
        /* The server already released this binding. Only locally initiated
           endings (including deadlines) need to send an unsubscribe. */
        if (Option.is_some(callback.session)) {callback.serverEnded = true};
        Option.iter(handler => handler(message), callback.onError);
      });
    | _ => ()
    };
  };

  /* Route message to the correct subscription based on channel */
  let rec routeMessage = (state, json: StoreJson.json) => {
    let messageKind =
      switch (StoreJson.field(json, "type")) {
      | Some(rawType) =>
        StoreJson.tryDecode(Melange_json.Primitives.string_of_json, rawType)
      | None => None
      };
    switch (messageKind) {
    | Some("batch") =>
      switch (StoreJson.field(json, "messages")) {
      | Some(rawMessages) =>
        switch (StoreJson.tryDecode(Melange_json.Primitives.array_of_json(message => message), rawMessages)) {
        | Some(messages) =>
          /* A callback can release and reopen the same owner synchronously. */
          let phase = state.phase;
          messages->Js.Array.forEach(~f=message =>
            if (state.phase === phase) {safely(() => routeMessage(state, message))}
          )
        | None => ()
        }
      | None => ()
      }
    | Some("pong") => updateLastPong(state)
    | Some("ack") => routeAck(state, json)
    | Some(kind) =>
      let channel = Option.bind(
        StoreJson.field(json, "channel"), StoreJson.tryDecode(Melange_json.Primitives.string_of_json),
      );
      switch (Option.bind(channel, name => Js.Dict.get(state.subscriptions, name))) {
      | Some(callbacks) => routeChannel(state, callbacks, kind, json)
      | None => ()
      };
    | None => ()
    };
  };

  /* Close websocket if no active subscriptions */
  let release = state => {
    subscribed->Js.Set.delete(~value=state)->ignore;
    disposeState(state);
    switch (Js.Dict.get(globalStatesRef.contents, state.key)) {
    | Some(current) when current === state => deleteState(globalStatesRef.contents, state.key)->ignore
    | _ => ()
    };
  };

  let hasSubscriptions = state =>
    Js.Dict.entries(state.subscriptions)
    ->Js.Array.some(~f=((_, callbacks)) => Array.length(activeCallbacks(callbacks)) > 0);

  let maybeClose = state => if (!hasSubscriptions(state)) {
    release(state);
    /* A new lease starts fresh. Only a retry inherits probe backoff. */
    if (state.shared) {state.readyDelay = 250};
  };

  /* A consumer joining during backoff has not yet received a close. Mark
     before calling user code: a close handler can retire the owner. */
  let notifyClosed = callback =>
    if (!callback.disposed^ && !callback.closeNotified) {
      callback.closeNotified = true;
      safely(callback.onClose);
    };

  let heartbeatExpired = (lastPing, lastPong) => lastPing -. lastPong > pingTimeoutMs;

  let receiveFrame = (state, data) => {
    if (!state.manual && !state.shared) {updateLastPong(state)};
    switch (StoreJson.tryParse(data)) {
    | Some(json) => safely(() => routeMessage(state, json))
    | None => ()
    };
  };

  /* Detach first: the native close event can arrive much later than a
     timeout, after the application has already opened a replacement. */
  let rec disconnected = (~lost=true, state, code) =>
    switch (state.phase) {
    | Waiting(_)
    | Closed => ()
    | Idle
    | Connecting(_)
    | Open(_) =>
      state.closeCode = code;
      /* An owner that nobody has used yet has nothing to lose. */
      switch (state.phase) {
      | Connecting(_)
      | Open(_) when lost => incr(lossCount)
      | _ => ()
      };
      disposeState(state);
      let subs = Js.Dict.entries(state.subscriptions);
      /* Install the single retry before invoking user code. A reentrant
         join shares it; a reentrant last release cancels it. */
      if (!state.manual && subs->Js.Array.some(~f=((_, callbacks)) =>
        callbacks->Js.Array.some(~f=cb => !cb.disposed^ && cb.recovery == Automatic)
      )) {
        state.phase = Waiting({retry: setTimeout(() => connect(state), 1000)});
      };
      subs->Js.Array.forEach(~f=((_, callbacks)) =>
        callbacks->Js.Array.forEach(~f=notifyClosed)
      );
    }

  and connect = state =>
    switch (state.phase) {
    | Connecting(_)
    | Open(_) => ()
    | Idle
    | Waiting(_)
    | Closed =>
      Js.Dict.entries(state.subscriptions)->Js.Array.forEach(~f=((_, callbacks)) =>
        callbacks->Js.Array.forEach(~f=callback => {
          callback.closeNotified = false;
          callback.selectPending = false;
        })
      );
      let url =
        if (state.baseUrl == "") {
          let loc = Webapi.Dom.window->Webapi.Dom.Window.location;
          let protocol = loc->Webapi.Dom.Location.protocol;
          let host = loc->Webapi.Dom.Location.host;
          let wsProtocol = protocol == "https:" ? "wss:" : "ws:";
          Webapi.Url.make(wsProtocol ++ "//" ++ host ++ state.eventUrl);
        } else {
          Webapi.Url.makeWith(state.eventUrl, ~base=state.baseUrl);
        };
      let isSecure = Webapi.Url.protocol(url) == "https:" || Webapi.Url.protocol(url) == "wss:";
      url->Webapi.Url.setProtocol(isSecure ? "wss" : "ws");
      let href = url->Webapi.Url.href;
      let attempt = {
        controller: controller(),
        /* Include readiness and the opening handshake in the recovery bound. */
        deadline: setTimeout(() => disconnected(state, 1006), 15000),
        nextProbe: None,
        handshake: None,
      };
      state.phase = Connecting(attempt);
      let openSocket = () =>
        if (isCurrentAttempt(state, attempt)) {
          let ws: websocket = WebSocket.make(href);

          let sendPing = () =>
            switch (state.phase) {
            | Open(live) when live.wire.socket === ws =>
              if (ws->WebSocket.readyState == 1) {
                let _ = sendFrame(state, pingFrameString());
                live.lastPing = Js.Date.now();
                Js.Dict.entries(state.subscriptions)->Js.Array.forEach(~f=((_, callbacks)) =>
                  requestSnapshot(state, callbacks)
                );
              };
              if (heartbeatExpired(live.lastPing, live.lastPong)) {
                Js.Console.warn("RealtimeClient: Ping timeout, closing connection");
                disconnected(state, 1006);
              };
            | _ => ()
            };

          let unlisten = pageListeners(ws, () =>
            switch (state.phase) {
            | Open(live) when live.wire.socket === ws =>
              if (heartbeatExpired(Js.Date.now(), live.lastPong)) {
                disconnected(state, 1006);
              } else {
                sendPing();
              }
            | _ => ()
            }
          );
          let wire = {socket: ws, unlisten};
          attempt.handshake = Some(wire);

          WebSocket.onOpen(ws, () => {
            if (isCurrentAttempt(state, attempt)) {
              clearTimeout(attempt.deadline);
              /* Only the status of the readiness answer counted. */
              abort(attempt.controller);
              let now = Js.Date.now();
              state.phase = Open({
                wire,
                ping: setInterval(sendPing, Float.to_int(pingIntervalMs)),
                lastPing: now,
                lastPong: now,
              });
              /* Opt into the server's heartbeat lease before a session can
                 acquire a seat, even if the very first interval is missed. */
              if (state.manual || state.shared) {
                sendFrame(state, pingFrameString())->ignore;
                updateLastPing(state);
              };
              /* Send select for all active subscriptions */
              let subs = Js.Dict.entries(state.subscriptions);
              for (i in 0 to Array.length(subs) - 1) {
                let (_, callbacks) = subs[i];
                let callbacks = activeCallbacks(callbacks);
                if (isCurrentWebSocket(state, ws) && Array.length(callbacks) > 0) {
                  let recovery = callbacks->Js.Array.some(~f=cb => Events.needsSnapshot(cb.events));
                  callbacks
                  ->Js.Array.map(~f=callback => (callback.subscription, recovery ? 0. : callback.updatedAt))
                  ->uniqueSelectRequests
                  ->Js.Array.forEach(~f=((subscription, updatedAt)) => {
                      let sent = sendFrame(state, selectFrameString(subscription, updatedAt));
                      callbacks->Js.Array.forEach(~f=cb =>
                        if (cb.subscription == subscription) {cb.selectPending = sent}
                      );
                    });
                  callbacks->Js.Array.forEach(~f=callback => if (!callback.disposed^ && isCurrentWebSocket(state, ws)) {safely(() => selected(state, callback))});
                };
              };
              if (isCurrentWebSocket(state, ws)) {state.onConnected()};
            };
          });

          WebSocket.addEventListener(ws, "error", () => {
            if (isCurrentWebSocket(state, ws)) {disconnected(state, 1006)};
          });
          WebSocket.onClose(ws, (event: closeEvent) => {
            if (isCurrentWebSocket(state, ws)) {disconnected(state, closeCode(event))};
          });
          WebSocket.onMessage(ws, event => {
            if (isCurrentWebSocket(state, ws)) {
              let data: string = event##data;
              receiveFrame(state, data);
            };
          });
        };
      openWhenReady(state, attempt, href, openSocket);
    };

  /* Per-subscription connection handle */
  type connection_handle = {
    channel: string,
    channelId: string,
    callbackId: string,
    sendWrite: (~actionId: string, ~sequence: option(float), ~action: StoreJson.json) => bool,
    send: string => bool,
    dispose: unit => unit,
    disposedRef: ref(bool),
    needsSnapshot: unit => bool,
  };

  let subscribeChecked =
      (~subscription: string,
       ~onSnapshotConfirmed=() => (),
       ~session=?,
       ~updatedAt: float,
       ~onOpen=() => (),
       ~onClose=() => (),
       ~onPatch,
       ~onCustom=?,
       ~onMedia=?,
       ~onError=?,
       ~onSnapshot,
       ~onAck,
       ~eventUrl: string,
       ~baseUrl: string,
       ~owner=?,
       ~recovery=?,
       ~onRegistered=_ => (),
       ()) => {
    let callbackId = UUID.make();
    let disposedRef = ref(false);

    let channelId = channelIdOfSubscription(subscription);
    let state = switch (owner) {
    | Some(owner) => owner
    | None => getOrCreateState(~eventUrl, ~baseUrl)
    };
    switch (state.phase) {
    | Closed when state.manual =>
      invalid_arg("RealtimeClient: closed manual owner must be replaced")
    | _ => ()
    };

    let callbacks = {
      id: callbackId,
      closeNotified: false,
      selectPending: false,
      serverEnded: false,
      session,
      recovery: Option.value(recovery, ~default=state.manual ? Manual : Automatic),
      onOpen,
      onClose,
      onPatch,
      onSnapshot,
      onSnapshotConfirmed,
      onAck,
      onCustom,
      onMedia,
      onError,
      updatedAt,
      subscription,
      channel: channelId,
      disposed: disposedRef,
      events: Events.create(),
    };

    /* Register subscription with channel ID as key. Multiple query entries can
       share a broadcast channel and all must receive snapshots/patches. */
    let existing =
      switch (Js.Dict.get(state.subscriptions, channelId)) {
      | Some(callbacks) => callbacks
      | None => [||]
      };
    if ((Option.is_some(session) && (callbacks.recovery != Manual || channelId != subscription))
        || existing->Js.Array.some(~f=cb =>
          !cb.disposed^ && (Option.is_some(session) || Option.is_some(cb.session))
        )) {
      invalid_arg("A private session needs its own manual channel");
    };
    if (state.shared && existing->Js.Array.some(~f=cb =>
      !cb.disposed^ && cb.recovery != callbacks.recovery
    )) {
      invalid_arg("Cannot mix manual and automatic listeners on one channel");
    };
    /* An independent late consumer cannot use another listener's cached
       state. Share an in-flight select, but request a new baseline once
       the previous one has already arrived. */
    let shareSelect = activeCallbacks(existing)->Js.Array.some(~f=callback =>
      callback.subscription == subscription &&
      (!state.shared || callback.recovery == Manual || callback.selectPending)
    );
    Js.Dict.set(
      state.subscriptions,
      channelId,
      existing->Js.Array.concat(~other=[|callbacks|]),
    );
    subscribed->Js.Set.add(~value=state)->ignore;

    let handle = {
      channel: subscription,
      channelId,
      callbackId,
      sendWrite: sendWrite(state, callbacks),
      needsSnapshot: () => Events.needsSnapshot(callbacks.events),
      send: frame => !disposedRef.contents && sendFrame(state, frame),
      dispose: () => {
        if (!disposedRef.contents) {
          disposedRef := true;
          Events.clear(callbacks.events);
          forgetAcks(state, origin => origin === callbacks);
          let remaining =
            switch (Js.Dict.get(state.subscriptions, channelId)) {
            | Some(callbacks) =>
              callbacks->Js.Array.filter(~f=callbacks =>
                callbacks.id != callbackId && !callbacks.disposed.contents
              )
            | None => [||]
            };
          if (Array.length(remaining) == 0) {
            deleteState(state.subscriptions, channelId)->ignore;
            if (!callbacks.serverEnded) {
              sendFrame(state, unsubscribeFrameString(channelId))->ignore;
            };
          } else {
            Js.Dict.set(state.subscriptions, channelId, remaining);
          };
          maybeClose(state);
        };
      },
      disposedRef,
    };
    /* A hot subscription may open synchronously. Its owner and consumer
       must both be able to release it from within that first callback. */
    try {
      onRegistered(handle);
      if (!disposedRef^) {
        switch (state.phase) {
        | Idle
        | Closed => connect(state)
        | Open({wire, _}) when wire.socket->WebSocket.readyState == 1 =>
          callbacks.selectPending = shareSelect || sendFrame(state, selectFrameString(subscription, updatedAt));
          selected(state, callbacks);
        | Open(_)
        | Connecting(_)
        | Waiting(_) => ()
        };
      };
      handle;
    } {
    | exn => handle.dispose(); raise(exn)
    };
  };

  /* Existing consumers use unit callbacks. Checked consumers can decline
     a delta or snapshot without throwing or advancing a recovery cursor. */
  let subscribeSynced = (
    ~subscription, ~updatedAt, ~onOpen=?, ~onClose=?, ~onPatch, ~onCustom=?,
    ~onMedia=?, ~onError=?, ~onSnapshot, ~onAck, ~eventUrl, ~baseUrl, ~owner=?, (),
  ) =>
    subscribeChecked(
      ~subscription, ~updatedAt, ~onOpen?, ~onClose?, ~onCustom?, ~onMedia?, ~onError?,
      ~onPatch=(~payload, ~timestamp) => {onPatch(~payload, ~timestamp); true;},
      ~onSnapshot=data => {onSnapshot(data); true;},
      ~onAck, ~eventUrl, ~baseUrl, ~owner?, (),
    );

  /* Whether everything on a connection comes back by itself after it closed.
     A store with the PrivateOnline policy does not, with or without a private
     session. */
  let recovers = state =>
    !state.manual
    && !Js.Dict.values(state.subscriptions)->Js.Array.some(~f=callbacks =>
         activeCallbacks(callbacks)->Js.Array.some(~f=callback => callback.recovery == Manual)
       );

  /* The page has asked the server who is signed in. [changed] says that it is
     somebody else now, or the same user in a new session. Then every
     connection opens again, and also after a loss: the session may have ended
     and begun anew in another tab, and a socket opened in between is nobody's.
     [losses] is how many losses the answer settles: those there had been when
     the page asked, because a later one may be newer than the answer, or all
     of them after a sign-in or a sign-out. A connection that carries a store
     which would not come back stays as it is, with everything on it. That is
     asked of each one in its turn, because closing one can add such a store to
     the next. */
  let sessionChecked = (~changed, ~losses as known) => {
    let doubtful = changed || known > settledCount^;
    settledCount := max(settledCount^, known);
    if (doubtful) {
      Js.Set.toArray(subscribed)
      ->Js.Array.forEach(~f=state =>
          if (recovers(state)) {
            switch (state.phase) {
            | Connecting(_)
            | Open(_) => disconnected(~lost=false, state, 1000)
            | Idle
            | Waiting(_)
            | Closed => ()
            };
          }
        );
    };
  };

  let sendAction = (~handle: connection_handle, ~actionId: string, ~action: StoreJson.json) =>
    handle.sendWrite(~actionId, ~sequence=None, ~action);

  let sendCommand = (~handle: connection_handle, ~actionId, ~sequence, ~action) =>
    handle.sendWrite(~actionId, ~sequence=Some(float_of_int(sequence)), ~action);

  let sendOwnedFrame = sendFrame;
  let sendFrame = (~handle: connection_handle, ~frame: string) =>
    handle.send(frame);

  let disposeHandle = handle => {
    handle.dispose();
  };

  module InternalForTests = {
    let touchState = (~eventUrl, ~baseUrl) => {
      let _ = getOrCreateState(~eventUrl, ~baseUrl);
      ();
    };

    let activeStateCount = () =>
      Array.length(globalStatesRef.contents->Js.Dict.keys);

    let resetStates = () => {
      globalStatesRef.contents
      ->Js.Dict.entries
      ->Js.Array.forEach(~f=((_, state)) => disposeState(state));
      globalStatesRef := Js.Dict.empty();
    };
  };
};

[@native_only]
module Multiplexed = {
  type t = unit;
  type subscription_handle = { channel: string, id: int };
  let make = (~eventUrl as _, ~baseUrl as _) => ();
  let subscribe = (~channel as _, ~updatedAt as _, ~onOpen as _, ~onClose as _, ~onPatch as _, ~onSnapshot as _, ~onAck as _, _t) => { channel: "", id: 0 };
  let unsubscribe = (_t, _handle) => ();
  let sendAction = (~actionId as _, ~action as _, _t) => false;
  let dispose = (_t) => ();
};
