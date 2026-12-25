// QueryCache.re - Client-side query cache with WebSocket subscription
// Stores type-erased data (query_result(StoreJson.json)).

open QueryRegistryTypes;

type loaded_result = {
  key: query_key,
  channel: string,
  rows: array(StoreJson.json),
};
type loaded_result_listener = loaded_result => unit;
type loaded_result_listener_id = StoreEvents.listener_id;

type subscription_handle =
  | Standalone(RealtimeClient.Socket.connection_handle)
  | Shared(
      RealtimeClientMultiplexed.Multiplexed.t,
      RealtimeClientMultiplexed.Multiplexed.subscription_handle,
    );

let notifyLoadedResult =
    (
      ~registry: StoreEvents.callback_registry(loaded_result),
      ~key: query_key,
      ~channel: string,
      ~rows: array(StoreJson.json),
    ) => {
  StoreEvents.Callback.emit(
    ~registry,
    {key, channel, rows},
  );
};

let decodeJsonRows = (json: StoreJson.json): option(array(StoreJson.json)) =>
  StoreJson.tryDecode(
    Melange_json.Primitives.array_of_json(rowJson => rowJson),
    json,
  );

// Cache entry stores type-erased JSON data
// The decoder is provided at access time, not storage time
type cache_entry = {
  key: query_key,
  mutable data: query_result(StoreJson.json),
  mutable signal: Tilia.Core.signal(query_result(StoreJson.json)),
  mutable setSignal: query_result(StoreJson.json) => unit,
  mutable subscriptionHandle: option(subscription_handle),
  mutable subscriptionChannel: option(string),
  mutable lastUpdated: float,
  mutable resyncTimeoutId: option(int),
  mutable refCount: int,
};

module Owner = RealtimeClientMultiplexed.Owner;

// Cache type with configurable WebSocket URLs
type t = {
  mutable entries: Js.Dict.t(cache_entry),
  mutable owner: option(Owner.t),
  mutable disposed: bool,
  mutable unwatch: unit => unit,
  mutable eventUrl: string,
  mutable baseUrl: string,
  mutable sharedConnection: option(RealtimeClientMultiplexed.Multiplexed.t),
  loadedResultListenersRef: StoreEvents.callback_registry(loaded_result),
};

let make = () => {
  entries: Js.Dict.empty(),
  eventUrl: "",
  baseUrl: "",
  sharedConnection: None,
  owner: None,
  disposed: false,
  unwatch: () => (),
  loadedResultListenersRef: ref([||]),
};

let ensureLive = t =>
  if (t.disposed) {invalid_arg("Query cache is disposed")};

let checkOwner = (~owner, t) => {
  ensureLive(t);
  switch (owner, t.owner) {
  | (None, None) => ()
  | (Some(expected), Some(actual)) when expected === actual => ()
  | _ => invalid_arg("A store with queries must use the same owner as UseQuery")
  };
};

let ensureIsolated = t => {
  ensureLive(t);
  if (Option.is_some(t.owner)) {
    invalid_arg("Cannot replace the transport of an owner-bound query cache");
  };
};

let listenLoadedResults = (~t: t, listener: loaded_result_listener): loaded_result_listener_id =>
  StoreEvents.Callback.listen(~registry=t.loadedResultListenersRef, listener);

let unlistenLoadedResults = (~t: t, listenerId: loaded_result_listener_id) =>
  StoreEvents.Callback.unlisten(~registry=t.loadedResultListenersRef, listenerId);

let shouldUseTransport = (~eventUrl: string, ~baseUrl as _: string) =>
  eventUrl != "";

[@melange_only]
external setTimeout: (unit => unit, int) => int = "setTimeout";
[@melange_only]
external clearTimeout: int => unit = "clearTimeout";

[@melange_only]
let clearPendingResync = (entry: cache_entry) => {
  switch (entry.resyncTimeoutId) {
  | Some(timeoutId) =>
    clearTimeout(timeoutId);
    entry.resyncTimeoutId = None;
  | None => ()
  };
};

[@native_only]
let clearPendingResync = (_entry: cache_entry) => ();

module InternalForTests = {
  let loadedResultListenerCount = (~t: t) =>
    Array.length(t.loadedResultListenersRef.contents);

  let shouldUseTransport = shouldUseTransport;
};

[@melange_only]
let getOrCreateEntry =
    (~t: t, ~key: query_key, ~updatedAt: float=0.0, ()): cache_entry => {
  switch (t.entries->Js.Dict.get(key)) {
  | Some(existing) => existing
  | None =>
    let (signal, setSignal) = Tilia.Core.signal(Loading);
    let newEntry = {
      key,
      data: Loading,
      signal,
      setSignal,
      subscriptionHandle: None,
      subscriptionChannel: None,
      lastUpdated: updatedAt,
      resyncTimeoutId: None,
      refCount: 0,
    };
    t.entries->Js.Dict.set(key, newEntry);
    newEntry;
  };
};

[@native_only]
let getOrCreateEntry =
    (~t: t, ~key: query_key, ~updatedAt as _: float=0.0, ()): cache_entry => {
  switch (t.entries->Js.Dict.get(key)) {
  | Some(existing) => existing
  | None =>
    let (signal, setSignal) = Tilia.Core.signal(Loading);
    let newEntry = {
      key,
      data: Loading,
      signal,
      setSignal,
      subscriptionHandle: None,
      subscriptionChannel: None,
      lastUpdated: 0.0,
      resyncTimeoutId: None,
      refCount: 0,
    };
    t.entries->Js.Dict.set(key, newEntry);
    newEntry;
  };
};

let getSignal = (~t: t, ~key: query_key): Tilia.Core.signal(query_result(StoreJson.json)) => {
  let entry = getOrCreateEntry(~t, ~key, ());
  entry.signal;
};

let setEntryResult =
    (
      ~t: t,
      ~entry: cache_entry,
      ~channel: string,
      ~result: query_result(StoreJson.json),
      ~lastUpdated: float,
    ) => {
  entry.data = result;
  entry.setSignal(result);
  entry.lastUpdated = lastUpdated;
  switch (result) {
  | Loaded(rows) =>
    notifyLoadedResult(
      ~registry=t.loadedResultListenersRef,
      ~key=entry.key,
      ~channel,
      ~rows,
    )
  | Loading
  | Error(_) => ()
  };
};

let isLoading = (result: query_result('row)) =>
  switch (result) {
  | Loading => true
  | Loaded(_)
  | Error(_) => false
  };

let uninitializedTransportMessage =
  "QueryCache transport is not initialized. Call UseQuery.initCache before subscribing to uncached queries.";

// Configure WebSocket URLs at initialization
[@melange_only]
let init = (~eventUrl: string, ~baseUrl: string, t: t) => {
  ensureIsolated(t);
  t.eventUrl = eventUrl;
  t.baseUrl = baseUrl;
};

[@native_only]
let init = (~eventUrl as _: string, ~baseUrl as _: string, _t: t) => ();

[@melange_only]
let sendSelectFrame = (~handle: subscription_handle, ~channel: string, ~updatedAt: float) =>
  switch (handle) {
  | Standalone(socketHandle) =>
    RealtimeClient.Socket.sendFrame(
      ~handle=socketHandle,
      ~frame=RealtimeClient.selectFrameString(channel, updatedAt),
    )
  | Shared(multiplexed, _) =>
    RealtimeClientMultiplexed.Multiplexed.sendFrame(
      ~frame=RealtimeClient.selectFrameString(channel, updatedAt),
      multiplexed,
    )
  };

[@melange_only]
let disposeSubscription = (handle: subscription_handle) =>
  switch (handle) {
  | Standalone(socketHandle) => RealtimeClient.Socket.disposeHandle(socketHandle)
  | Shared(multiplexed, subscriptionHandle) =>
    RealtimeClientMultiplexed.Multiplexed.unsubscribe(
      multiplexed,
      subscriptionHandle,
    )
  };

[@melange_only]
let releaseEntry = entry => {
  clearPendingResync(entry);
  let handle = entry.subscriptionHandle;
  entry.subscriptionHandle = None;
  entry.subscriptionChannel = None;
  Option.iter(disposeSubscription, handle);
};

[@melange_only]
let dispose = t =>
  if (!t.disposed) {
    t.disposed = true;
    t.unwatch();
    t.unwatch = () => ();
    t.loadedResultListenersRef := [||];
    t.owner = None;
    t.sharedConnection = None;
    let entries = t.entries;
    t.entries = Js.Dict.empty();
    Js.Dict.entries(entries)->Js.Array.forEach(~f=((_, entry)) => {
      releaseEntry(entry);
      entry.data = Loading;
      entry.setSignal(Loading);
    });
  };

[@native_only]
let dispose = (_t: t) => ();

[@melange_only]
let initWithOwner = (~owner, t) => {
  ensureIsolated(t);
  if (t.eventUrl != "" || Option.is_some(t.sharedConnection)
      || Array.length(t.loadedResultListenersRef^) > 0
      || Js.Dict.entries(t.entries)->Js.Array.some(~f=((_, entry)) => entry.refCount > 0)) {
    invalid_arg("Initialize a fresh query cache with its owner before subscribing");
  };
  t.unwatch = Owner.onRetire(owner, () => dispose(t));
  t.owner = Some(owner);
};

[@native_only]
let initWithOwner = (~owner as _: Owner.t, _t: t) => ();

[@melange_only]
let subscribeTransport =
    (~t: t, ~entry: cache_entry, ~channel: string)
    : option(subscription_handle) => {
  let onPatch = (~payload as _: StoreJson.json, ~timestamp: float) => {
    let previousUpdatedAt = entry.lastUpdated;
    entry.lastUpdated = timestamp;
    clearPendingResync(entry);
    entry.resyncTimeoutId =
      Some(
        setTimeout(
          () => {
            entry.resyncTimeoutId = None;
            let _ =
              switch (entry.subscriptionHandle) {
              | Some(handle) =>
                sendSelectFrame(~handle, ~channel, ~updatedAt=previousUpdatedAt)
              | None => false
              };
            ();
          },
          100,
        ),
      );
    true;
  };

  let onSnapshot = (json: StoreJson.json) => {
    clearPendingResync(entry);
    // Store raw JSON directly; UseQuery decodes rows on access.
    let result =
      switch (decodeJsonRows(json)) {
      | Some(jsonRows) => Loaded(jsonRows)
      | None => Error("Failed to decode snapshot data")
      };
    setEntryResult(
      ~t,
      ~entry,
      ~channel,
      ~result,
      ~lastUpdated=Js.Date.now(),
    );
    switch (result) {
    | Loaded(_) => true
    | Error(_) | Loading => false
    };
  };

  let shared = switch (t.owner) {
  | Some(owner) => Some(Owner.borrow(owner))
  | None => t.sharedConnection
  };
  switch (shared) {
  | Some(multiplexed) =>
    let handle =
      RealtimeClientMultiplexed.Multiplexed.subscribeChecked(
        ~channel,
        ~updatedAt=entry.lastUpdated,
        ~onPatch,
        ~onSnapshot,
        ~onAck=(_actionId: string, _status: string, _error: option(string)) =>
          (),
        ~onOpen=() => (),
        ~onClose=() => (),
        multiplexed,
      );
    Some(Shared(multiplexed, handle));
  | None =>
    if (shouldUseTransport(~eventUrl=t.eventUrl, ~baseUrl=t.baseUrl)) {
      let handle =
        RealtimeClient.Socket.subscribeChecked(
          ~subscription=channel,
          ~updatedAt=entry.lastUpdated,
          ~onPatch,
          ~onSnapshot,
          ~onAck=(_actionId: string, _status: string, _error: option(string)) =>
            (),
          ~onOpen=() => (),
          ~onClose=() => (),
          ~eventUrl=t.eventUrl,
          ~baseUrl=t.baseUrl,
          (),
        );
      Some(Standalone(handle));
    } else {
      if (isLoading(entry.data)) {
        setEntryResult(
          ~t,
          ~entry,
          ~channel,
          ~result=Error(uninitializedTransportMessage),
          ~lastUpdated=entry.lastUpdated,
        );
      };
      None;
    }
  };
};

[@melange_only]
let setConnectionHandle =
    (
      ~t: t,
      handle: option(RealtimeClientMultiplexed.Multiplexed.t),
    ) => {
  ensureIsolated(t);
  t.sharedConnection = handle;
  switch (handle) {
  | Some(_) =>
    t.entries
    ->Js.Dict.entries
    ->Js.Array.forEach(~f=((_, entry)) => {
        if (entry.refCount > 0) {
          clearPendingResync(entry);
          switch (entry.subscriptionHandle) {
          | Some(existing) => disposeSubscription(existing)
          | None => ()
          };
          entry.subscriptionHandle =
            switch (entry.subscriptionChannel) {
            | Some(channel) => subscribeTransport(~t, ~entry, ~channel)
            | None => None
            };
        };
      })
  | None => ()
  };
};

[@native_only]
let setConnectionHandle =
    (
      ~t as _: t,
      _handle: option(RealtimeClientMultiplexed.Multiplexed.t),
    ) => ();

// Subscribe to a query with type-erased storage.
// Store raw JSON directly; UseQuery decodes rows on access.
[@melange_only]
let subscribe =
    (
      ~t: t,
      ~key: query_key,
      ~channel: string,
      ~updatedAt: float=0.0,
      (),
    )
    : (Tilia.Core.signal(query_result(StoreJson.json)), unit => unit) => {
  ensureLive(t);
  let entry = getOrCreateEntry(~t, ~key, ~updatedAt, ());

  // Subscribe through the store-owned multiplexed connection when available.
  let handle =
    switch (entry.subscriptionHandle) {
    | Some(h) => Some(h)
    | None => subscribeTransport(~t, ~entry, ~channel)
    };

  // Count an observer only after its lease has been acquired.
  entry.refCount = entry.refCount + 1;
  entry.subscriptionChannel = Some(channel);
  entry.subscriptionHandle = handle;

  // Return signal and unsubscribe function
  let active = ref(true);
  let unsubscribe = () => {
    if (active.contents) {
      active := false;
      entry.refCount = max(0, entry.refCount - 1);
      if (entry.refCount == 0) {
        releaseEntry(entry);
      };
    };
  };

  (entry.signal, unsubscribe);
};

[@native_only]
let subscribe =
    (
      ~t as _: t,
      ~key as _: query_key,
      ~channel as _: string,
      ~updatedAt as _: float=0.0,
      (),
    )
    : (Tilia.Core.signal(query_result(StoreJson.json)), unit => unit) => {
  let (signal, _setSignal) = Tilia.Core.signal(Loading);
  (signal, () => ());
};

// Get cached result (type-erased)
[@melange_only]
let getResult =
    (~t: t, ~key: query_key): option(query_result(StoreJson.json)) => {
  switch (t.entries->Js.Dict.get(key)) {
  | Some(entry) => Some(entry.data)
  | None => None
  };
};

[@native_only]
let getResult =
    (~t as _: t, ~key as _: query_key): option(query_result(StoreJson.json)) => {
  None;
};

// Helper to serialize a single query result to JSON (native only for SSR)
[@native_only]
let result_to_json = (result: query_result(StoreJson.json)): StoreJson.json => {
  switch (result) {
  | Loading => StoreJson.Object.make(dict =>
      StoreJson.Object.setString(dict, "_tag", "Loading")
    )
  | Loaded(jsonArray) =>
    StoreJson.Object.make(dict => {
      StoreJson.Object.setString(dict, "_tag", "Loaded");
      StoreJson.Object.setJson(
        dict,
        "data",
        Melange_json.To_json.array(json => json)(jsonArray),
      );
    })
  | Error(msg) =>
    StoreJson.Object.make(dict => {
      StoreJson.Object.setString(dict, "_tag", "Error");
      StoreJson.Object.setString(dict, "message", msg);
    })
  };
};

// JS stub - client only decodes, doesn't encode
[@melange_only]
let result_to_json = (_result: query_result(StoreJson.json)): StoreJson.json => {
  Melange_json.To_json.unit();
};

// Helper to deserialize a single query result from JSON
let result_of_json = (json: StoreJson.json): query_result(StoreJson.json) => {
  switch (StoreJson.field(json, "_tag")) {
  | Some(tagJson) =>
    switch (
      StoreJson.tryDecode(Melange_json.Primitives.string_of_json, tagJson)
    ) {
    | Some("Loading") => Loading
    | Some("Loaded") =>
      switch (StoreJson.field(json, "data")) {
      | Some(data) =>
        switch (decodeJsonRows(data)) {
        | Some(rows) => Loaded(rows)
        | None => Error("Invalid data field in Loaded result")
        }
      | None => Error("Missing data field in Loaded result")
      }
    | Some("Error") =>
      switch (StoreJson.field(json, "message")) {
      | Some(msgJson) =>
        switch (
          StoreJson.tryDecode(Melange_json.Primitives.string_of_json, msgJson)
        ) {
        | Some(msg) => Error(msg)
        | None => Error("Invalid error message")
        }
      | None => Error("Missing message field in Error result")
      }
    | _ => Error("Unknown result tag")
    }
  | None => Error("Missing _tag field")
  };
};

let forEachSerializedResult =
    (
      ~jsonStr: string,
      ~f:
        (
          ~key: query_key,
          ~result: query_result(StoreJson.json),
        ) =>
        unit,
    )
    : unit => {
  switch (StoreJson.tryParse(jsonStr)) {
  | Some(json) =>
    let dict = StoreJson.Dict.of_json(x => x, json);
    let entries = Js.Dict.entries(dict);
    for (i in 0 to Array.length(entries) - 1) {
      let (key, resultJson) = entries[i];
      f(~key, ~result=result_of_json(resultJson));
    };
  | None => ()
  };
};

let forEachLoadedResult = (~jsonStr: string, ~f: loaded_result_listener): unit =>
  forEachSerializedResult(
    ~jsonStr,
    ~f=(~key, ~result) =>
      switch (result) {
      | Loaded(rows) => f({key, channel: channelOfKey(key), rows})
      | Loading
      | Error(_) => ()
      },
  );

// Hydrate cache from SSR-serialized JSON
[@melange_only]
let hydrate = (~t: t, ~jsonStr: string): unit => {
  forEachSerializedResult(
    ~jsonStr,
    ~f=(~key, ~result) => {
      let entry = getOrCreateEntry(~t, ~key, ());
      setEntryResult(
        ~t,
        ~entry,
        ~channel=channelOfKey(key),
        ~result,
        ~lastUpdated=entry.lastUpdated,
      );
    },
  );
};

[@native_only]
let hydrate = (~t as _: t, ~jsonStr as _: string) => ();

// Serialize cache to JSON string for SSR (native only - server serializes)
[@native_only]
let serialize = (t: t): string => {
  let dict = Js.Dict.empty();
  let entries = Js.Dict.entries(t.entries);
  for (i in 0 to Array.length(entries) - 1) {
    let (key, entry) = entries[i];
    dict->Js.Dict.set(key, result_to_json(entry.data));
  };
  StoreJson.stringify(json => json, StoreJson.Dict.to_json(json => json, dict));
};

[@melange_only]
let serialize = (_t: t): string => "";
