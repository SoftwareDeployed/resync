[@melange_only]
let mutationFrameString = (actionId: string, action: StoreJson.json) =>
  StoreJson.stringify(
    json => json,
    StoreJson.Object.make(dict => {
      StoreJson.Object.setString(dict, "type", "mutation");
      StoreJson.Object.setString(dict, "actionId", actionId);
      StoreJson.Object.setJson(dict, "action", action);
    }),
  );

[@native_only]
let mutationFrameString = (_actionId, _action) => "";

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

  let subscribeSynced =
      (~subscription: string,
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
};

[@melange_only]
module Socket = {
  type websocket = WebSocket.t;

  external setInterval: (unit => unit, int) => int = "setInterval";
  external clearInterval: int => unit = "clearInterval";
  external setTimeout: (unit => unit, int) => int = "setTimeout";
  external clearTimeout: int => unit = "clearTimeout";
  [@mel.scope "window"] external window: Webapi.Dom.Window.t = "window";
  type response;
  [@mel.get] external responseOk: response => bool = "ok";
  external fetch: string => Js.Promise.t(response) = "fetch";

  type ready_probe = {mutable delay: int, mutable timer: option(int), mutable probing: bool};
  let readyProbeState: ref(Js.Dict.t(ready_probe)) = ref(Js.Dict.empty());

  let closeOnPageHide = (socket: websocket) => {
    let close = _event =>
      if (socket->WebSocket.readyState == 0 || socket->WebSocket.readyState == 1) {
        socket->WebSocket.close;
      };
    Webapi.Dom.Window.addEventListenerWithOptions(
      "pagehide",
      close,
      {"capture": false, "once": true, "passive": true},
      window,
    );
    Webapi.Dom.Window.addEventListenerWithOptions(
      "beforeunload",
      close,
      {"capture": false, "once": true, "passive": true},
      window,
    );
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

  let rec openWhenReady = (href, openSocket) => {
    let probes = readyProbeState.contents;
    let probe =
      switch (Js.Dict.get(probes, href)) {
      | Some(probe) => probe
      | None =>
        let probe = {delay: 250, timer: None, probing: false};
        Js.Dict.set(probes, href, probe);
        readyProbeState := probes;
        probe;
      };
    if (!probe.probing) {
      let retry = () => {
        switch (probe.timer) {
        | Some(timer) => clearTimeout(timer)
        | None => ()
        };
        let delay = probe.delay;
        probe.delay = min(max(probe.delay * 2, 500), 10000);
        probe.timer =
          Some(
            setTimeout(
              () => {
                probe.timer = None;
                openWhenReady(href, openSocket);
              },
              delay,
            ),
          );
      };
      probe.probing = true;
      fetch(readyUrlOfHref(href))
      |> Js.Promise.then_(response => {
           probe.probing = false;
           if (responseOk(response)) {
             probe.delay = 250;
             openSocket();
           } else {
             retry();
           };
           Js.Promise.resolve();
         })
      |> Js.Promise.catch(_error => {
           probe.probing = false;
           retry();
           Js.Promise.resolve();
         })
      |> ignore;
    };
  };

  let resetReadyBackoff = href =>
    switch (Js.Dict.get(readyProbeState.contents, href)) {
    | Some(probe) => probe.delay = 250
    | None => ()
    };

  let pingIntervalMs = 5000.0;
  let pingTimeoutMs = 15000.0;

  /* Subscription callbacks for a single channel */
  type subscription_callbacks = {
    id: string,
    onOpen: unit => unit,
    onClose: unit => unit,
    onPatch: (~payload: StoreJson.json, ~timestamp: float) => unit,
    onSnapshot: StoreJson.json => unit,
    onAck: (string, string, option(string)) => unit,
    onCustom: option(StoreJson.json => unit),
    onMedia: option(StoreJson.json => unit),
    onError: option(string => unit),
    updatedAt: float,
    subscription: string,
    channel: string,
    disposed: ref(bool),
  };

  /* Connection state for ping/pong tracking */
  type connection_state = {
    mutable last_ping: float,
    mutable last_pong: float,
  };

  /* An ordered session stream uses the same transport as query subscriptions,
     but its server negotiates sessions instead of select/unsubscribe frames. */
  type stream = {onFrame: StoreJson.json => unit, onDisconnect: int => unit};
  type closeEvent;
  [@mel.get] external closeCode: closeEvent => int = "code";

  /* Multiplexed connection state - shared across all subscriptions */
  type multiplexed_state = {
    key: string,
    mutable websocket: option(websocket),
    mutable stream: option(stream),
    mutable pingIntervalId: option(int),
    mutable reconnectTimeoutId: option(int),
    subscriptions: Js.Dict.t(array(subscription_callbacks)),
    mutable connectionState: connection_state,
    mutable eventUrl: string,
    mutable baseUrl: string,
    mutable isConnecting: bool,
    mutable isClosing: bool,
  };

  [@mel.scope "Reflect"] external deleteState: (Js.Dict.t(multiplexed_state), string) => bool = "deleteProperty";

  /* Global websocket state per URL combination */
  let globalStatesRef: ref(Js.Dict.t(multiplexed_state)) = ref(Js.Dict.empty());

  let getOrCreateStateByKey = (~key: string, ~eventUrl: string, ~baseUrl: string) => {
    switch (globalStatesRef.contents->Js.Dict.get(key)) {
    | Some(state) => state
    | None =>
      let state = {
        key,
        websocket: None,
        stream: None,
        pingIntervalId: None,
        reconnectTimeoutId: None,
        subscriptions: Js.Dict.empty(),
        connectionState: {
          last_ping: Js.Date.now(),
          last_pong: Js.Date.now(),
        },
        eventUrl,
        baseUrl,
        isConnecting: false,
        isClosing: false,
      };
      globalStatesRef.contents->Js.Dict.set(key, state);
      state
    };
  };

  let getOrCreateState = (~eventUrl: string, ~baseUrl: string) =>
    getOrCreateStateByKey(
      ~key=connectionStateKey(~eventUrl, ~baseUrl),
      ~eventUrl,
      ~baseUrl,
    );

  let clearPingInterval = state =>
    switch (state.pingIntervalId) {
    | Some(intervalId) =>
      clearInterval(intervalId);
      state.pingIntervalId = None;
    | None => ()
    };

  let clearReconnectTimeout = state =>
    switch (state.reconnectTimeoutId) {
    | Some(timeoutId) => {
        clearTimeout(timeoutId);
        state.reconnectTimeoutId = None;
      }
    | None => ()
    };

  let isCurrentWebSocket = (state, ws) =>
    switch (state.websocket) {
    | Some(current) => current == ws
    | None => false
    };

  let disposeState = state => {
    state.isClosing = true;
    clearPingInterval(state);
    clearReconnectTimeout(state);
    switch (state.websocket) {
    | Some(ws) => {
        state.websocket = None;
        ws->WebSocket.close;
      }
    | None => ()
    };
  };

  let sendFrame = (state, frame: string) =>
    switch (state.websocket) {
    | Some(ws) =>
      if (ws->WebSocket.readyState == 1) {
        ws->WebSocket.send_string(frame);
        true;
      } else {
        false;
      }
    | None => false
    };

  let updateLastPong = state => {
    state.connectionState = {
      ...state.connectionState,
      last_pong: Js.Date.now(),
    };
  };

  let updateLastPing = state => {
    state.connectionState = {
      ...state.connectionState,
      last_ping: Js.Date.now(),
    };
  };

  let activeCallbacks = callbacks =>
    callbacks->Js.Array.filter(~f=callbacks => !callbacks.disposed.contents);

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
          messages->Js.Array.forEach(~f=message => routeMessage(state, message))
        | None => ()
        }
      | None => ()
      }
    | Some("pong") => updateLastPong(state)
    | _ when state.stream != None => Option.iter(stream => stream.onFrame(json), state.stream)
    | _ =>
      switch (StoreJson.field(json, "channel")) {
      | Some(rawChannel) =>
        switch (StoreJson.tryDecode(Melange_json.Primitives.string_of_json, rawChannel)) {
        | Some(channel) =>
          switch (Js.Dict.get(state.subscriptions, channel)) {
          | Some(callbacks) =>
            let callbacks = activeCallbacks(callbacks);
            callbacks->Js.Array.forEach(~f=callbacks =>
              switch (messageKind) {
              | Some("pong") => updateLastPong(state)
              | Some("patch") =>
                let payload =
                  switch (StoreJson.field(json, "payload")) {
                  | Some(payload) => payload
                  | None => json
                  };
                let timestamp =
                  switch (StoreJson.optionalField(~json, ~fieldName="timestamp", ~decode=Melange_json.Primitives.float_of_json)) {
                  | Some(value) => value
                  | None => Js.Date.now()
                  };
                callbacks.onPatch(~payload, ~timestamp);
              | Some("snapshot") =>
                let payload = StoreJson.requiredField(~json, ~fieldName="payload", ~decode=value => value);
                callbacks.onSnapshot(payload);
              | Some("ack") =>
                let actionId = StoreJson.requiredField(~json, ~fieldName="actionId", ~decode=Melange_json.Primitives.string_of_json);
                let status = StoreJson.requiredField(~json, ~fieldName="status", ~decode=Melange_json.Primitives.string_of_json);
                let error = StoreJson.optionalField(~json, ~fieldName="error", ~decode=Melange_json.Primitives.string_of_json);
                callbacks.onAck(actionId, status, error);
              | Some("custom") =>
                let payload = StoreJson.requiredField(~json, ~fieldName="payload", ~decode=value => value);
                switch (callbacks.onCustom) {
                | Some(handler) => handler(payload)
                | None => ()
                }
              | Some("media") =>
                let payload = StoreJson.requiredField(~json, ~fieldName="payload", ~decode=value => value);
                switch (callbacks.onMedia) {
                | Some(handler) => handler(payload)
                | None => ()
                }
              | Some("error") =>
                let message = StoreJson.requiredField(~json, ~fieldName="message", ~decode=Melange_json.Primitives.string_of_json);
                switch (callbacks.onError) {
                | Some(handler) => handler(message)
                | None => ()
                }
              | _ => ()
              }
            )
          | None => ()
          }
        | None => ()
        }
      | None => ()
      };
    };
  };

  /* Close websocket if no active subscriptions */
  let release = state => {
    disposeState(state);
    deleteState(globalStatesRef.contents, state.key)->ignore;
  };

  let finishStream = (state, code) =>
    switch (state.stream) {
    | None => ()
    | Some(stream) =>
      state.stream = None;
      release(state);
      stream.onDisconnect(code);
    };

  let maybeClose = state => {
    let hasActive = ref(false);
    let subs = Js.Dict.entries(state.subscriptions);
    for (i in 0 to Array.length(subs) - 1) {
      let (_, callbacks) = subs[i];
      if (Array.length(activeCallbacks(callbacks)) > 0) {
        hasActive := true;
      };
    };
    if (!hasActive.contents) {
      release(state);
    };
  };

  let heartbeatExpired = (lastPing, lastPong) => lastPing -. lastPong > pingTimeoutMs;

  let receiveFrame = (state, data) => {
    if (state.stream == None) {updateLastPong(state)};
    switch (StoreJson.tryParse(data)) {
    | Some(json) => routeMessage(state, json)
    | None => ()
    };
  };

  let rec connect = state => {
    if (!state.isConnecting && !state.isClosing) {
      switch (state.websocket) {
      | Some(ws) =>
        switch (ws->WebSocket.readyState) {
        | 0
        | 1 => () /* Already connecting or connected */
        | _ =>
          state.websocket = None;
          state.isConnecting = false;
          state.isClosing = false;
          connect(state);
        }
      | None =>
        state.isConnecting = true;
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
        let openSocket = () => {
        switch (state.websocket) {
        | Some(_) => ()
        | None when state.isClosing => ()
        | None =>
        let ws: websocket = WebSocket.make(href);
        state.websocket = Some(ws);
        closeOnPageHide(ws);

        let sendPing = () => {
          if (isCurrentWebSocket(state, ws) && ws->WebSocket.readyState == 1) {
            let _ = sendFrame(state, pingFrameString());
            updateLastPing(state);
          };
          let connState = state.connectionState;
          if (isCurrentWebSocket(state, ws) && heartbeatExpired(connState.last_ping, connState.last_pong)) {
            Js.Console.warn("RealtimeClient: Ping timeout, closing connection");
            switch (state.stream) {
            | Some(_) => finishStream(state, 1006)
            | None => ws->WebSocket.close
            };
          };
        };

        WebSocket.onOpen(ws, () => {
          if (isCurrentWebSocket(state, ws)) {
            resetReadyBackoff(href);
            state.connectionState = {last_ping: Js.Date.now(), last_pong: Js.Date.now()};
            state.isConnecting = false;
            clearPingInterval(state);
            state.pingIntervalId = Some(setInterval(sendPing, Float.to_int(pingIntervalMs)));
            /* Opt into the server's heartbeat lease before a session can
               acquire a seat, even if the very first interval is missed. */
            if (state.stream != None) {sendPing()};
            /* Send select for all active subscriptions */
            let subs = Js.Dict.entries(state.subscriptions);
            for (i in 0 to Array.length(subs) - 1) {
              let (_, callbacks) = subs[i];
              let callbacks = activeCallbacks(callbacks);
              if (Array.length(callbacks) > 0) {
                callbacks
                ->Js.Array.map(~f=callback => (callback.subscription, callback.updatedAt))
                ->uniqueSelectRequests
                ->Js.Array.forEach(~f=((subscription, updatedAt)) => {
                    let _ = sendFrame(state, selectFrameString(subscription, updatedAt));
                    ();
                  });
                callbacks->Js.Array.forEach(~f=callbacks => callbacks.onOpen());
              };
            };
          };
        });

        if (state.stream != None) {
          WebSocket.addEventListener(ws, "error", () => {
            if (isCurrentWebSocket(state, ws)) {finishStream(state, 1006)};
          });
        };
        WebSocket.onClose(ws, (event: closeEvent) => {
          if (isCurrentWebSocket(state, ws) && state.stream != None) {
            finishStream(state, closeCode(event));
          } else if (isCurrentWebSocket(state, ws)) {
            state.websocket = None;
            state.isConnecting = false;
            clearPingInterval(state);
            if (!state.isClosing) {
              /* Notify all subscriptions of close */
              let subs = Js.Dict.entries(state.subscriptions);
              for (i in 0 to Array.length(subs) - 1) {
                let (_, callbacks) = subs[i];
                activeCallbacks(callbacks)
                ->Js.Array.forEach(~f=callbacks => callbacks.onClose());
              };
              /* Reconnect after delay */
              clearReconnectTimeout(state);
              state.reconnectTimeoutId = Some(
                setTimeout(
                  () => {
                    state.reconnectTimeoutId = None;
                    connect(state);
                  },
                  1000,
                ),
              );
            };
          };
        });

        WebSocket.onMessage(ws, event => {
          if (isCurrentWebSocket(state, ws)) {
            let data: string = event##data;
            receiveFrame(state, data);
          };
        });
        };
        };
        /* Session endpoints negotiate directly and need not expose /readyz. */
        switch (state.stream) {
        | Some(_) => openSocket()
        | None => openWhenReady(href, openSocket)
        };
      };
    };
  };

  type stream_handle = {
    ready: unit => bool,
    sendText: string => unit,
    close: unit => unit,
  };

  let openStream = (~eventUrl, ~onFrame, ~onDisconnect): stream_handle => {
    let state = getOrCreateState(~eventUrl, ~baseUrl="");
    if (state.stream != None || Array.length(Js.Dict.keys(state.subscriptions)) > 0) {
      invalid_arg("RealtimeClient: endpoint already in use");
    };
    state.stream = Some({onFrame, onDisconnect});
    let close = () =>
      if (state.stream != None) {
        state.stream = None;
        release(state);
      };
    try (connect(state)) {
    | exn => close(); raise(exn)
    };
    {
      ready: () =>
        switch (state.websocket) {
        | Some(ws) => ws->WebSocket.readyState == 1
        | None => false
        },
      sendText: frame => sendFrame(state, frame)->ignore,
      close,
    };
  };

  /* Per-subscription connection handle */
  type connection_handle = {
    channel: string,
    channelId: string,
    callbackId: string,
    send: string => bool,
    dispose: unit => unit,
    disposedRef: ref(bool),
  };

  let subscribeSynced =
      (~subscription: string,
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
    let callbackId = UUID.make();
    let disposedRef = ref(false);

    let channelId = channelIdOfSubscription(subscription);
    let state = getOrCreateState(~eventUrl, ~baseUrl);
    if (state.stream != None) {
      invalid_arg("RealtimeClient: endpoint reserved for a session stream");
    };

    let callbacks = {
      id: callbackId,
      onOpen,
      onClose,
      onPatch,
      onSnapshot,
      onAck,
      onCustom,
      onMedia,
      onError,
      updatedAt,
      subscription,
      channel: channelId,
      disposed: disposedRef,
    };

    /* Register subscription with channel ID as key. Multiple query entries can
       share a broadcast channel and all must receive snapshots/patches. */
    let existing =
      switch (Js.Dict.get(state.subscriptions, channelId)) {
      | Some(callbacks) => callbacks
      | None => [||]
      };
    let hadActiveSubscription = Array.length(activeCallbacks(existing)) > 0;
    Js.Dict.set(
      state.subscriptions,
      channelId,
      existing->Js.Array.concat(~other=[|callbacks|]),
    );

    /* Route changes can dispose the last old query and mount the next route's
       queries in the same passive-effect flush. New subscriptions should be
       able to reopen the shared query socket even if the previous route just
       marked it as closing. */
    state.isClosing = false;

    /* Ensure connection is established */
    connect(state);

    /* Send select immediately if already connected */
    switch (state.websocket) {
    | Some(ws) =>
      if (ws->WebSocket.readyState == 1) {
        if (!hadActiveSubscription) {
          let _ = sendFrame(state, selectFrameString(subscription, updatedAt));
          ();
        };
        onOpen();
      }
    | None => ()
    };

    {
      channel: subscription,
      channelId,
      callbackId,
      send: frame => sendFrame(state, frame),
      dispose: () => {
        if (!disposedRef.contents) {
          disposedRef := true;
          let remaining =
            switch (Js.Dict.get(state.subscriptions, channelId)) {
            | Some(callbacks) =>
              callbacks->Js.Array.filter(~f=callbacks =>
                callbacks.id != callbackId && !callbacks.disposed.contents
              )
            | None => [||]
            };
          Js.Dict.set(state.subscriptions, channelId, remaining);
          if (Array.length(remaining) == 0) {
            let _ = sendFrame(state, unsubscribeFrameString(channelId));
          };
          maybeClose(state);
        };
      },
      disposedRef,
    };
  };

  let sendAction = (~handle: connection_handle, ~actionId: string, ~action: StoreJson.json) =>
    handle.send(mutationFrameString(actionId, action));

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
