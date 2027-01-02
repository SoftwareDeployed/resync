module type StoreHookRuntime = {
  type store;
  type action;
  let useStore: unit => store;
  let dispatchForMutation: action => Js.Promise.t(unit);
};

module MakeStoreHooks = (Runtime: StoreHookRuntime) => {
  let queryResult = (
    type p,
    type r,
    module Q: QueryRegistryTypes.QueryModule with type params = p and type row = r,
    params: p,
    ~skip=false,
    (),
  ) =>
    UseQuery.useQuery((module Q), params, ~skip, ());

  let queryResultOption = (
    type p,
    type r,
    module Q: QueryRegistryTypes.QueryModule with type params = p and type row = r,
    params: option(p),
    (),
  ) =>
    UseQuery.useQueryOption((module Q), params, ());

  let queryStore = (
    type p,
    type r,
    module Q: QueryRegistryTypes.QueryModule with type params = p and type row = r,
    params: p,
    ~skip=false,
    (),
  ) => {
    let _ = queryResult((module Q), params, ~skip, ());
    Runtime.useStore();
  };

  let queryStoreOption = (
    type p,
    type r,
    module Q: QueryRegistryTypes.QueryModule with type params = p and type row = r,
    params: option(p),
    (),
  ) => {
    let _ = queryResultOption((module Q), params, ());
    Runtime.useStore();
  };

  let query = queryResult;
  let queryOption = queryResultOption;

  let isQueryLoading = (
    type p,
    type r,
    module Q: QueryRegistryTypes.QueryModule with type params = p and type row = r,
    params: p,
  ) => UseQuery.useIsQueryLoading((module Q), params);

  let isQueryLoadingOption = (
    type p,
    type r,
    module Q: QueryRegistryTypes.QueryModule with type params = p and type row = r,
    params: option(p),
  ) => UseQuery.useIsQueryLoadingOption((module Q), params);

  let mutationResult = (
    type p,
    module M: QueryRegistryTypes.MutationModuleWithAction
      with type params = p and type action = Runtime.action,
    (),
  ) => {
    UseMutation.make(
      (module M),
      ~onDispatch=params => Runtime.dispatchForMutation(M.toAction(params)),
      (),
    );
  };

  let mutation = (
    type p,
    module M: QueryRegistryTypes.MutationModuleWithAction
      with type params = p and type action = Runtime.action,
    (),
  ) => {
    UseMutation.makeFn(
      (module M),
      ~onDispatch=params => Runtime.dispatchForMutation(M.toAction(params)),
      (),
    );
  };

  let mutationFn = mutation;

  module Public = {
    let useQuery = query;
    let useQueryResult = queryResult;
    let useQueryStore = queryStore;
    let useQueryOption = queryOption;
    let useQueryResultOption = queryResultOption;
    let useQueryStoreOption = queryStoreOption;
    let useIsQueryLoading = isQueryLoading;
    let useIsQueryLoadingOption = isQueryLoadingOption;
    let useMutation = mutation;
    let useMutationFn = mutationFn;
    let useMutationResult = mutationResult;
  };
};

let useLifecycleStatus = lifecycle => {
  let current = () => StoreRuntimeLifecycle.status(lifecycle);
  let (status, setStatus) = React.useState(current);
  React.useEffect0(() => {
    let publish = next => setStatus(_ => next);
    let id = StoreRuntimeLifecycle.subscribeStatus(lifecycle, publish);
    /* Boot may finish between render and subscription. */
    publish(current());
    Some(() => StoreRuntimeLifecycle.unsubscribeStatus(lifecycle, id));
  });
  status;
};

module type StoreContextRuntime = {
  type t;
  let empty: t;
};

module MakeStoreContext = (Runtime: StoreContextRuntime) => {
  let context = React.createContext(Runtime.empty);

  module Provider = {
    type props = Js.t({. value: Runtime.t, children: React.element});
    let makeProps = (~value, ~children, ()) => {
      "value": value,
      "children": children,
    };
    [@melange_only]
    let make = React.Context.provider(context);
    [@native_only]
    let make = (props: props) => React.Context.provider(context)(props);
  };

  let useStore = () => React.useContext(context);
};

module StoreBroadcast = {
  type channel = BroadcastChannel.t;

  let openChannel = (name: string) => BroadcastChannel.make(name);

  let postMessage = (channel: channel, message: string) =>
    BroadcastChannel.postMessage(channel, message);

  [@melange_only]
  let setHandler = (channel: channel, handler: string => unit) =>
    BroadcastChannel.setOnmessage(channel, event => handler(event##data));

  [@native_only]
  let setHandler = (_channel, _handler) => ();
};

module Local = {
  type queriesConfig('state) = {
    applyQueryResult: (~state: 'state, ~channel: string, ~rows: array(StoreJson.json)) => 'state,
  };

  let applyLoadedQueryResult = (
    ~queriesConfig: queriesConfig('state),
    ~confirmedStateRef: ref('state),
    ~refreshOptimisticState: unit => unit,
    ~channel: string,
    ~rows: array(StoreJson.json),
    (),
  ) => {
    let newState = queriesConfig.applyQueryResult(
      ~state=confirmedStateRef.contents,
      ~channel,
      ~rows,
    );
    confirmedStateRef := newState;
    refreshOptimisticState();
  };

  let replaceLoadedQueryResultListener = (
    ~listenerIdRef: ref(option(QueryCache.loaded_result_listener_id)),
    ~queryCache: QueryCache.t,
    ~queriesConfig: option(queriesConfig('state)),
    ~confirmedStateRef: ref('state),
    ~refreshOptimisticState: unit => unit,
    (),
  ) => {
    switch (listenerIdRef.contents) {
    | Some(listenerId) => QueryCache.unlistenLoadedResults(~t=queryCache, listenerId)
    | None => ()
    };
    listenerIdRef :=
      switch (queriesConfig) {
      | Some(config) =>
        Some(
          QueryCache.listenLoadedResults(~t=queryCache, loadedResult =>
            applyLoadedQueryResult(
              ~queriesConfig=config,
              ~confirmedStateRef,
              ~refreshOptimisticState,
              ~channel=loadedResult.QueryCache.channel,
              ~rows=loadedResult.QueryCache.rows,
              (),
            )
          ),
        )
      | None => None
      };
  };

  module type Schema = {
    type state;
    type action;
    type store;

    let reduce: (~state: state, ~action: action) => state;
    let emptyState: state;
    let storeName: string;
    let stateElementId: string;
    let scopeKeyOfState: state => string;
    let timestampOfState: state => float;
    let state_of_json: StoreJson.json => state;
    let state_to_json: state => StoreJson.json;
    let action_of_json: StoreJson.json => action;
    let action_to_json: action => StoreJson.json;
    let makeStore:
      (~state: state, ~derive: Tilia.Core.deriver(store)=?, unit) => store;
    let validate: option((~state: state, ~action: action) => StoreRuntimeTypes.guardResult);
    let queries: option(queriesConfig(state));
    let cache: [ | `IndexedDB | `None ];
  };

  module Make = (Schema: Schema) => {
    type state = Schema.state;
    type action = Schema.action;
    type t = Schema.store;
    type stream_event = unit;
    type streaming_state = unit;
    type listener_id = StoreEvents.listener_id;
    type store_event = StoreEvents.store_event(action);
    type listener = StoreEvents.listener(action);

    let streaming = ();
    let useStreaming = () => streaming;

    let lifecycle = StoreRuntimeLifecycle.make(~storeName=Schema.storeName, ());
    StoreRuntimeLifecycle.markConnectionNotApplicable(lifecycle);

    type broadcast_channel = StoreBroadcast.channel;

    /* Cache adapter instantiation based on Schema.cache selection */
    module IDBCache = StoreCache.IndexedDB(Schema);
    module NoOpCache = StoreCache.NoCache(Schema);
    module Cache =
      (val (
        switch (Schema.cache) {
        | `IndexedDB =>
          (
            module IDBCache:
              StoreCache.Adapter
                with type state = state
                and type action = action
          )
        | `None =>
          (
            module NoOpCache:
              StoreCache.Adapter
                with type state = state
                and type action = action
          )
        }
      ));

    let sourceRef: ref(option(StoreSource.actions(state))) = ref(None);
    let confirmedStateRef: ref(state) = ref(Schema.emptyState);
    let channelRef: ref(option(broadcast_channel)) = ref(None);
    let queryResultListenerIdRef:
      ref(option(QueryCache.loaded_result_listener_id)) = ref(None);
    let listenersRef: StoreEvents.registry(action) = ref([||]);

    let empty = Schema.makeStore(~state=Schema.emptyState, ());

    let createStore = (state: state) => Schema.makeStore(~state, ());

    let serializeState = (state: state) =>
      StoreJson.stringify(Schema.state_to_json, state);

    let serializeSnapshot = serializeState;

    let writeStateRecord = (state: state) =>
      switch%platform () {
      | Melange =>
        let _ =
          StoreRuntimeLifecycle.trackPersistenceOp(lifecycle, () => Cache.setState(
              ~storeName=Schema.storeName,
              {
                scopeKey: Schema.scopeKeyOfState(state),
                state,
                timestamp: Schema.timestampOfState(state),
              },
            ),);
        ()
      | Native => ()
      };

    let broadcastState = (state: state) =>
      switch%platform () {
      | Melange =>
        switch (channelRef.contents) {
        | Some(channel) =>
          StoreBroadcast.postMessage(
            channel,
            StoreJson.stringify(
              json => json,
              StoreJson.Object.make(dict => {
                StoreJson.Object.setString(dict, "scopeKey", Schema.scopeKeyOfState(state));
                StoreJson.Object.setFloat(dict, "timestamp", Schema.timestampOfState(state));
                StoreJson.Object.setJson(dict, "state", Schema.state_to_json(state));
              }),
            ),
          )
        | None => ()
        }
      | Native => ()
      };

    /* Publication belongs to this update, not the next source notification. */
    let commit = (~origin, actions: StoreSource.actions(state), nextState) => {
      confirmedStateRef := nextState;
      actions.set(nextState);
      switch (origin) {
      | `Local =>
        writeStateRecord(nextState);
        broadcastState(nextState);
      | `Peer => writeStateRecord(nextState)
      | `Cache => ()
      };
    };

    let refreshOptimisticState = () =>
      switch (sourceRef.contents) {
      | Some(actions) => commit(~origin=`Local, actions, confirmedStateRef.contents)
      | None => ()
      };

    [@melange_only]
    let subscribeToPeers = (actions: StoreSource.actions(state)) => {
      let channel =
        StoreBroadcast.openChannel("resync.store." ++ Schema.storeName);
      channelRef := Some(channel);
      StoreBroadcast.setHandler(channel, message => {
        switch (StoreJson.tryParse(message)) {
        | Some(json) =>
          let scopeKey =
            StoreJson.requiredField(
              ~json,
              ~fieldName="scopeKey",
              ~decode=Melange_json.Primitives.string_of_json,
            );
          let timestamp =
            StoreJson.requiredField(
              ~json,
              ~fieldName="timestamp",
              ~decode=Melange_json.Primitives.float_of_json,
            );
          if (scopeKey == Schema.scopeKeyOfState(actions.get())
              && timestamp > Schema.timestampOfState(actions.get())) {
            let nextState =
              StoreJson.requiredField(
                ~json,
                ~fieldName="state",
                ~decode=Schema.state_of_json,
              );
            if (Schema.scopeKeyOfState(nextState) == scopeKey
                && Schema.timestampOfState(nextState) == timestamp) {
              commit(~origin=`Peer, actions, nextState);
            };
          };
        | None => ()
        }
      });
    };

    let reconcilePersistedState = (actions: StoreSource.actions(state)) =>
      switch%platform () {
      | Melange =>
        let scopeKey = Schema.scopeKeyOfState(actions.get());
        Js.Promise.then_(
          (persisted: option(StoreCache.state_record(state))) => {
            let current = actions.get();
            if (Schema.scopeKeyOfState(current) == scopeKey) {
              switch (persisted) {
              | Some(record) when record.timestamp > Schema.timestampOfState(current)
                  && Schema.scopeKeyOfState(record.state) == scopeKey =>
                commit(~origin=`Cache, actions, record.state)
              | _ => writeStateRecord(current)
              };
            };
            Js.Promise.resolve();
          },
          Cache.getState(~storeName=Schema.storeName, ~scopeKey, ()),
        )
      | Native => Js.Promise.resolve()
      };

    let hydrateStore = () => {
      let initialState =
        switch%platform () {
        | Melange =>
          switch (
            Hydration.parseState(
              ~stateElementId=Schema.stateElementId,
              ~decodeState=Schema.state_of_json,
            )
          ) {
          | Some(state) => state
          | None => Schema.emptyState
          }
        | Native => Schema.emptyState
        };

      confirmedStateRef := initialState;

      switch%platform () {
      | Melange =>
        let source =
          StoreSource.make(
            ~mount=
              actions => {
                sourceRef := Some(actions);
                replaceLoadedQueryResultListener(
                  ~listenerIdRef=queryResultListenerIdRef,
                  ~queryCache=UseQuery.getQueryCache(),
                  ~queriesConfig=Schema.queries,
                  ~confirmedStateRef,
                  ~refreshOptimisticState,
                  (),
                );
                subscribeToPeers(actions);
                let _ =
                  StoreRuntimeLifecycle.trackBoot(
                    lifecycle,
                    reconcilePersistedState(actions),
                  )
                  |> Js.Promise.catch(_ => Js.Promise.resolve());
                ();
              },
            initialState,
          );
        StoreComputed.make(
          ~client=
            derive => Schema.makeStore(~state=source.value, ~derive, ()),
          ~server=() => Schema.makeStore(~state=initialState, ()),
        );
      | Native => Schema.makeStore(~state=initialState, ())
      };
    };

    let executeDispatch = (actions: StoreSource.actions(state), action) => {
      let currentState = actions.get();
      let guardResult =
        StoreRuntimeHelpers.validateAction(
          ~state=currentState,
          ~action,
          ~validate=Schema.validate,
        );
      switch (guardResult) {
      | Deny(reason) => Error(reason)
      | Allow =>
        commit(~origin=`Local, actions, Schema.reduce(~state=currentState, ~action));
        Ok()
      };
    };

    let dispatch = (action: action) =>
      switch (sourceRef.contents) {
      | Some(actions) =>
        let _ = executeDispatch(actions, action);
        ();
      | None => ()
      };

    module Events = {
      let listen = (listener: listener) =>
        StoreEvents.Events.listen(~registry=listenersRef, listener);

      let unlisten = (listenerId: listener_id) =>
        StoreEvents.Events.unlisten(~registry=listenersRef, listenerId);
    };

    module Context = MakeStoreContext({
      type nonrec t = t;
      let empty = empty;
    });

    module HookRuntime = {
      type store = t;
      type action = Schema.action;
      let useStore = Context.useStore;
      let dispatchForMutation = action => {
        try({
          switch (sourceRef.contents) {
          | Some(actions) =>
            switch (executeDispatch(actions, action)) {
            | Ok(()) => Js.Promise.resolve()
            | Error(reason) => Js.Promise.reject(Failure(reason))
            }
          | None => Js.Promise.reject(Failure("Store is not mounted"))
          };
        }) {
        | error => Js.Promise.reject(error)
        };
      };
    };

    module RuntimeHooks = MakeStoreHooks(HookRuntime);

    include RuntimeHooks.Public;
    let useConnectionStatus = () => useLifecycleStatus(lifecycle);

    module Hooks = {
      include RuntimeHooks.Public;
      let useStore = Context.useStore;
      let useStreaming = useStreaming;
      let useConnectionStatus = useConnectionStatus;
    };

    let flushCache = () => StoreRuntimeLifecycle.whenIdle(lifecycle);
    let whenReady = () => StoreRuntimeLifecycle.whenReady(lifecycle);
    let whenIdle = () => StoreRuntimeLifecycle.whenIdle(lifecycle);
    let status = () => StoreRuntimeLifecycle.status(lifecycle);

    type connection_status = StoreRuntimeTypes.connection_status;
    type status = StoreRuntimeTypes.status;
    type status_listener_id = StoreEvents.listener_id;
    let subscribeStatus = callback =>
      StoreRuntimeLifecycle.subscribeStatus(lifecycle, callback);
    let unsubscribeStatus = id =>
      StoreRuntimeLifecycle.unsubscribeStatus(lifecycle, id);
  };
};

module Synced = {
  type queriesConfig('state) = Local.queriesConfig('state);

  type broadcast_channel = StoreBroadcast.channel;
  module Mux = RealtimeClientMultiplexed.Multiplexed;
  type connection = (Mux.t, Mux.subscription_handle);

  [@melange_only]
  external setTimeout: (unit => unit, int) => int = "setTimeout";

  [@native_only]
  let setTimeout = (_callback, _timeout) => 0;

  [@melange_only] external clearTimeout: int => unit = "clearTimeout";

  [@native_only]
  let clearTimeout = _id => ();

  /* SyncController: centralized sync state and listener management.
     Owns connection state, ack timers, typed listener registry, and
     queued nested dispatch behavior. */
  module type SyncController = {
    type action;
    type store_event = StoreEvents.store_event(action);
    type listener = StoreEvents.listener(action);
    type listener_id = StoreEvents.listener_id;

    /* Connection state owned by controller */
    let getConnectionHandle: unit => option(connection);
    let setConnectionHandle: option(connection) => unit;
    let setBorrowedConnection: connection => unit;
    let disposeConnectionHandle: unit => unit;

    /* Channels of other scopes, which the connection is subscribed to as well
       while the same person has unsent actions there. */
    let joined: string => option(Mux.subscription_handle);
    let join: (string, Mux.subscription_handle) => unit;
    let leave: string => unit;
    let leaveAll: unit => unit;

    let getHasOpened: unit => bool;
    let setHasOpened: bool => unit;

    /* Cross-tab broadcast channel */
    let getBroadcastChannel: unit => option(broadcast_channel);
    let setBroadcastChannel: option(broadcast_channel) => unit;

    /* Ack timers */
    let clearAckTimeout: string => unit;
    let awaitingAck: string => bool;
    let scheduleAckTimeout: (string, unit => unit) => unit;

    /* Typed listener registry with queued dispatch */
    let subscribe: listener => listener_id;
    let unsubscribe: listener_id => unit;
    let emit: store_event => unit;

    /* Pending dispatch queue for nested dispatch safety */
    let queueDispatch: (unit => unit) => unit;
    let isEmitting: unit => bool;
  };

  module MakeSyncController = (Config: {type action;}) : (SyncController with type action = Config.action) => {
    type action = Config.action;
    type store_event = StoreEvents.store_event(action);
    type listener = StoreEvents.listener(action);
    type listener_id = StoreEvents.listener_id;

    /* Connection state */
    let connectionHandleRef: ref(option(connection)) = ref(None);
    let hasOpenedRef: ref(bool) = ref(false);

    let getConnectionHandle = () => connectionHandleRef.contents;
    let borrowed = ref(false);
    let setConnectionHandle = handle => {
      borrowed := false;
      connectionHandleRef := handle;
    };
    let setBorrowedConnection = connection => {
      borrowed := true;
      connectionHandleRef := Some(connection);
    };

    let others: Hashtbl.t(string, Mux.subscription_handle) = Hashtbl.create(4);
    let joined = channel => Hashtbl.find_opt(others, channel);
    let join = (channel, subscription) => Hashtbl.replace(others, channel, subscription);
    let leave = channel =>
      switch (connectionHandleRef^, joined(channel)) {
      | (Some((handle, _)), Some(subscription)) =>
        Hashtbl.remove(others, channel);
        Mux.unsubscribe(handle, subscription);
      | _ => ()
      };
    let leaveAll = () => Hashtbl.iter((channel, _) => leave(channel), Hashtbl.copy(others));

    let disposeConnectionHandle = () => {
      leaveAll();
      switch (connectionHandleRef.contents) {
      | Some((handle, origin)) =>
        connectionHandleRef := None;
        if (borrowed^) {Mux.unsubscribe(handle, origin)} else {Mux.dispose(handle)};
      | None => ()
      };
    };

    let getHasOpened = () => hasOpenedRef.contents;
    let setHasOpened = value => hasOpenedRef := value;

    /* Cross-tab broadcast channel */
    let channelRef: ref(option(broadcast_channel)) = ref(None);
    let getBroadcastChannel = () => channelRef.contents;
    let setBroadcastChannel = channel => channelRef := channel;

    /* Ack timers */
    let timers: Hashtbl.t(string, int) = Hashtbl.create(8);

    let awaitingAck = actionId => Hashtbl.mem(timers, actionId);

    let clearAckTimeout = actionId => {
      switch (Hashtbl.find_opt(timers, actionId)) {
      | Some(timerId) =>
        clearTimeout(timerId);
        Hashtbl.remove(timers, actionId);
      | None => ()
      };
    };

    let scheduleAckTimeout = (actionId, callback) => {
      clearAckTimeout(actionId);
      let timerId = setTimeout(callback, StoreActionLedger.ackTimeoutMs);
      Hashtbl.replace(timers, actionId, timerId);
    };

    /* Typed listener registry */
    let listenersRef: StoreEvents.registry(Config.action) = ref([||]);

    let subscribe = (listener: listener): listener_id =>
      StoreEvents.Events.listen(~registry=listenersRef, listener);

    let unsubscribe = (listenerId: listener_id) =>
      StoreEvents.Events.unlisten(~registry=listenersRef, listenerId);

    /* Queued nested dispatch: when emit is active, dispatches are queued
       and drained after the current listener batch completes. This prevents
       reentrancy while preserving FIFO ordering. */
    let pendingDispatchesRef: ref(array(unit => unit)) = ref([||]);
    let isEmittingRef: ref(bool) = ref(false);

    let isEmitting = () => isEmittingRef.contents;

    let queueDispatch = (dispatchFn: unit => unit) => {
      pendingDispatchesRef.contents =
        pendingDispatchesRef.contents->Js.Array.concat(~other=[|dispatchFn|]);
    };

    let drainPendingDispatches = () => {
      let toDrain = pendingDispatchesRef.contents;
      pendingDispatchesRef.contents = [||];
      toDrain->Js.Array.forEach(~f=fn => fn());
    };

    let finishEmit = () => {
      isEmittingRef := false;
      drainPendingDispatches();
    };

    let emit = (event: store_event) => {
      /* Capture stable snapshot of listeners before iteration.
         listen/unlisten during emit affect subsequent batches only. */
      let snapshot = listenersRef.contents;
      isEmittingRef := true;

      try({
        snapshot->Js.Array.forEach(~f=((_, listener)) => listener(event));
        finishEmit();
      }) {
      | error =>
        finishEmit();
        raise(error);
      };
    };
  };

  module type Schema = {
    type state;
    type action;
    type store;
    type subscription;
    type patch;
    type stream_event;
    type streaming_state;

    let reduce: (~state: state, ~action: action) => state;
    let emptyState: state;
    let storeName: string;
    let stateElementId: string;
    let scopeKeyOfState: state => string;
    let timestampOfState: state => float;
    let setTimestamp: (~state: state, ~timestamp: float) => state;
    let state_of_json: StoreJson.json => state;
    let state_to_json: state => StoreJson.json;
    let action_of_json: StoreJson.json => action;
    let action_to_json: action => StoreJson.json;
    let makeStore:
      (~state: state, ~derive: Tilia.Core.deriver(store)=?, unit) => store;
    let subscriptionOfState: state => option(subscription);
    let encodeSubscription: subscription => string;
    let eventUrl: string;
    let baseUrl: string;
    let decodePatch: StoreJson.json => option(patch);
    let updateOfPatch: (patch, state) => state;
    let streams: option(StoreRuntimeTypes.streamsConfig(patch, stream_event, streaming_state));
    let emptyStreamingState: streaming_state;
    /* Legacy compatibility hooks. New code should prefer Runtime.Events.listen and
       the narrow StoreEvents.store_event surface instead of raw per-frame callback
       registration. */
    let onActionError: string => unit;
    let onActionAck: option((~dispatch: action => unit, ~action: action, ~actionId: string) => unit);
    let onCustom: option(StoreJson.json => unit);
    let onMedia: option(StoreJson.json => unit);
    let onError: option((~dispatch: action => unit) => string => unit);
    let onOpen: option((~dispatch: action => unit) => unit);
    /* Optional hook called when a multiplexed handle is created. Allows external
       code (e.g., video-chat media transport) to access the handle for sending
       raw frames without storing singleton state in RealtimeClient. */
    let onMultiplexedHandle: option(RealtimeClientMultiplexed.Multiplexed.t => unit);
    let validate: option((~state: state, ~action: action) => StoreRuntimeTypes.guardResult);
    let queries: option(queriesConfig(state));
    let cache: [ | `IndexedDB | `None ];
  };

  /* One policy selects all the safety properties together. NoCache alone
     still permits optimistic replay, retries, and cross-tab propagation. */
  type policy('state) =
    | OfflineFirst
    | PrivateOnline({onConfirmed: 'state => unit, onDisconnect: int => unit});

  type session = {
    attach: unit => StoreJson.json,
    onCredential: option(StoreJson.json) => unit,
    onEnded: string => unit,
  };

  module type PolicySchema = {
    include Schema;
    let policy: policy(state);
  };

  module Owner = RealtimeClientMultiplexed.Owner;
  module MakeConfigured = (Schema: {
    include PolicySchema;
    let owner: option(Owner.t);
    let session: option(session);
    let identityOfState: option(state => option(string));
  }) => {
    let () = Option.iter(owner => {
      if (Option.is_some(Schema.onMultiplexedHandle)) {
        invalid_arg("Cannot combine an explicit owner with onMultiplexedHandle");
      };
      Owner.checkEndpoint(~eventUrl=Schema.eventUrl, ~baseUrl=Schema.baseUrl, owner);
    }, Schema.owner);
    let retired = () => Option.fold(~none=false, ~some=Owner.isRetired, Schema.owner);
    let unwatch = ref(() => ());
    let privateOnline = switch (Schema.policy) {
    | OfflineFirst => false
    | PrivateOnline(_) => true
    };

    type state = Schema.state;
    type action = Schema.action;
    type t = Schema.store;
    type stream_event = Schema.stream_event;
    type streaming_state = Schema.streaming_state;
    type listener_id = StoreEvents.listener_id;
    type store_event = StoreEvents.store_event(action);
    type listener = StoreEvents.listener(action);

    let lifecycle = StoreRuntimeLifecycle.make(~storeName=Schema.storeName, ());

    /* Cache adapter instantiation based on Schema.cache selection */
    module IDBCache = StoreCache.IndexedDB(Schema);
    module NoOpCache = StoreCache.NoCache(Schema);
    module Cache =
      (val (
        switch (privateOnline ? `None : Schema.cache) {
        | `IndexedDB =>
          (
            module IDBCache:
              StoreCache.Adapter
                with type state = state
                and type action = action
          )
        | `None =>
          (
            module NoOpCache:
              StoreCache.Adapter
                with type state = state
                and type action = action
          )
        }
      ));

    let cacheGetState = (~scopeKey, ()) =>
      Cache.getState(~storeName=Schema.storeName, ~scopeKey, ());

    let cacheSetState = (record: StoreCache.state_record(state)) =>
      Cache.setState(~storeName=Schema.storeName, record);

    let cachePutAction = (record: StoreCache.action_record(action)) =>
      Cache.putAction(~storeName=Schema.storeName, record);

    let cacheGetActionsByScope = (~scopeKey, ()) =>
      Cache.getActionsByScope(~storeName=Schema.storeName, ~scopeKey, ());

    let cacheGetSendable = (~scopeKey, ~identity, ()) =>
      Cache.getSendable(~storeName=Schema.storeName, ~scopeKey, ~identity, ());

    let identityOf = state => Option.bind(Schema.identityOfState, f => f(state));

    let cacheDeleteActions = (~ids, ()) =>
      Cache.deleteActions(~storeName=Schema.storeName, ~ids, ());

    /* Hydration and source state stay outside the controller */
    let sourceRef: ref(option(StoreSource.actions(state))) = ref(None);
    let confirmedStateRef: ref(state) = ref(Schema.emptyState);
    let queryResultListenerIdRef:
      ref(option(QueryCache.loaded_result_listener_id)) = ref(None);
    let listenerCache: ref(option(QueryCache.t)) = ref(None);
    let removeQueryListener = () => {
      Option.iter(cache => Option.iter(id =>
        QueryCache.unlistenLoadedResults(~t=cache, id), queryResultListenerIdRef^
      ), listenerCache^);
      listenerCache := None;
      queryResultListenerIdRef := None;
    };
    let streamingRef: ref(Schema.streaming_state) = ref(Schema.emptyStreamingState);
    [@melange_only]
    let streamingRevisionRef = ref(0);
    [@melange_only]
    let streamingRevisionSignal = Tilia.Core.signal(0);
    let replayInProgressRef: ref(bool) = ref(false);
    let replayNeededRef: ref(bool) = ref(false);
    let scopeGenerationRef: ref(int) = ref(0);
    let pendingScopeReadyRef: ref(option((int, unit => unit))) = ref(None);
    /* Last scope for which handleScopeChange actually ran. Optimistic state
       updates trail confirmed updates asynchronously, so a stale replay can
       briefly re-set a scope the confirmed state already left; comparing
       against the confirmed scope would then fire a spurious scope change
         (dispose + reconnect + resubscribe) that resurrects the stale scope's
         snapshot. */
    let lastHandledScopeRef: ref(option(string)) = ref(None);

    /* Initialize the SyncController that owns connection state, timers,
       listeners, and queued dispatch behavior. */
    module Controller = MakeSyncController({type action = Schema.action;});

    let empty = Schema.makeStore(~state=Schema.emptyState, ());

    let createStore = (state: state) => Schema.makeStore(~state, ());

    let streaming = streamingRef.contents;

    let serializeState = (state: state) =>
      privateOnline ? "null" : StoreJson.stringify(Schema.state_to_json, state);

    let serializeSnapshot = serializeState;

    /* Promise completion belongs to the dispatch, not to the current scope's
       event listeners. A late ack must still settle its original caller. */
    let mutationWaiters: Hashtbl.t(string, result(unit, string) => unit) =
      Hashtbl.create(8);

    let finishMutation = (actionId, outcome) =>
      switch (Hashtbl.find_opt(mutationWaiters, actionId)) {
      | None => ()
      | Some(finish) =>
        Hashtbl.remove(mutationWaiters, actionId);
        finish(outcome);
      };

    let pendingActions: Hashtbl.t(string, StoreCache.action_record(action)) =
      Hashtbl.create(8);
    /* Only rows known to have reached IndexedDB can later be pruned. */
    let durableActions: Hashtbl.t(string, unit) = Hashtbl.create(8);
    let settledActionIdsRef: ref(array(string)) = ref([||]);

    let hasSettledActionId = actionId =>
      settledActionIdsRef.contents->Js.Array.some(~f=id => id == actionId);

    let rememberSettledActionId = actionId =>
      if (!hasSettledActionId(actionId)) {
        let next =
          settledActionIdsRef.contents->Js.Array.concat(~other=[|actionId|]);
        let length = Array.length(next);
        settledActionIdsRef.contents =
          if (length > 200) {
            Js.Array.slice(~start=length - 200, ~end_=length, next);
          } else {
            next;
          };
      };

    let putPendingActionRecord = (record: StoreCache.action_record(action)) =>
      Hashtbl.replace(pendingActions, record.id, record);

    let markActionSettledInMemory = actionId => {
      Hashtbl.remove(pendingActions, actionId);
      Hashtbl.remove(durableActions, actionId);
      rememberSettledActionId(actionId);
    };

    /* The number of the last scan of the ledger, and whether it is under way.
       Only that one counts: an older read can end after a reconnect. */
    let lastScan = ref(0);
    let scanning = ref(false);

    let isCurrentScope = (record: StoreCache.action_record('a)) =>
      record.scopeKey == Schema.scopeKeyOfState(confirmedStateRef^);
    let isOpen = () =>
      StoreRuntimeLifecycle.status(lifecycle).connection == StoreRuntimeTypes.Open;

    /* An action of another scope goes over the channel that was recorded with it.
       Two actions of one scope can have different ones. */
    let otherChannelOf = (record: StoreCache.action_record('a)) =>
      isCurrentScope(record) ? None : record.subscription;
    let joinedFor = record => Option.bind(otherChannelOf(record), Controller.joined);

    /* The joined channels that the server has not answered for yet. */
    let awaited: Hashtbl.t(string, unit) = Hashtbl.create(4);

    /* What is still unsent over the channel waits for a later connection. */
    let leaveChannel = channel => {
      Hashtbl.remove(awaited, channel);
      Hashtbl.iter(
        (id, row) =>
          if (otherChannelOf(row) == Some(channel)) {
            Controller.clearAckTimeout(id);
          },
        pendingActions,
      );
      Controller.leave(channel);
    };

    /* A joined channel is left once no action over it waits for an answer. */
    let leaveWhenAnswered = (record: StoreCache.action_record(action)) =>
      Option.iter(
        channel => {
          let waits =
            Hashtbl.fold(
              (id, row, found) =>
                found || otherChannelOf(row) == Some(channel) && Controller.awaitingAck(id),
              pendingActions,
              false,
            );
          if (!waits) {
            leaveChannel(channel);
          };
        },
        otherChannelOf(record),
      );

    /* How often in a row the server has closed the connection over a channel, and
       when it last did. After a few times the channel is left alone for a while.
       Then none of that counts any more. */
    let refusals: Hashtbl.t(string, (int, float)) = Hashtbl.create(4);
    let refusalPauseMs = 300000.;
    let refusalsOf = channel =>
      switch (Hashtbl.find_opt(refusals, channel)) {
      | Some((times, last)) when Js.Date.now() -. last < refusalPauseMs => times
      | _ => 0
      };

    /* Whether the person who did this still uses the page. */
    let isAuthorHere = (record: StoreCache.action_record(action)) =>
      sourceRef^ != None
      && Option.is_some(record.identity)
      && record.identity == identityOf(confirmedStateRef^);

    /* Emit through the controller for stable snapshot and queued dispatch */
    let emitEvent = (event: store_event) => Controller.emit(event);

    /* Command IDs live only until a reply or disconnect. In particular,
       do not put the action (which may contain a credential) in a ledger. */
    let hasSession = Option.is_some(Schema.session);
    let () = if (hasSession && !privateOnline) {
      invalid_arg("A session requires PrivateOnline");
    };
    let mounted = ref(false);
    let ended = ref(false);
    let endReason = ref("transport");
    let attachTimer = ref(None);
    let clearAttachTimer = () => {
      Option.iter(clearTimeout, attachTimer^);
      attachTimer := None;
    };
    let disposed = ref(false);

    /* JS integers wrap at 32 bits. Keep wire positions as safe doubles. */
    let commandSequence = ref(0.);
    let commandReady = ref(false);
    let commands: Hashtbl.t(string, action) = Hashtbl.create(4);

    let settleCommand = (id, outcome) =>
      switch (Hashtbl.find_opt(commands, id)) {
      | None => None
      | Some(action) =>
        Hashtbl.remove(commands, id);
        Controller.clearAckTimeout(id);
        finishMutation(id, outcome);
        StoreRuntimeLifecycle.markActionSettled(lifecycle, id);
        Some(action);
      };

    let stopCommands = () => {
      commandReady := false;
      commandSequence := 0.;
      Hashtbl.iter((id, _) =>
        settleCommand(id, Error("Session ended; command outcome unknown"))->ignore,
        Hashtbl.copy(commands),
      );
    };

    /* Settlement synchronously notifies status observers. Claim the reason
       first so a nested dispose cannot replace it or settle a command twice. */
    let endCommands = reason =>
      switch (Schema.session) {
      | None => stopCommands()
      | Some(_) when ended^ => ()
      | Some(session) =>
        ended := true;
        clearAttachTimer();
        stopCommands();
        if (reason == "revoked" || reason == "left") {
          try {session.onCredential(None)} { | _ => () };
        };
        try {session.onEnded(reason)} { | _ => () };
      };

    let endCommandSubscription = (~reason="transport", handle, subscription) => {
      endReason := reason;
      if (hasSession || Option.is_some(Schema.owner)) {
        Mux.endSubscription(handle, subscription);
      } else {
        Mux.disconnect(handle);
      };
    };

    let terminate = reason =>
      Option.iter(((mux, origin)) => endCommandSubscription(~reason, mux, origin),
        Controller.getConnectionHandle());

    let binding = Option.map((session: session): RealtimeClient.sessionBinding => {
      attach: () => {
        attachTimer := Some(setTimeout(() => terminate("timeout"), 15000));
        session.attach();
      },
      ready: () => commandReady^,
      onEnvelope: json => {
        let position = Option.bind(StoreJson.field(json, "lastProcessed"),
          StoreJson.tryDecode(Melange_json.Primitives.float_of_json));
        switch (position) {
        | Some(n) when n >= 0. && n <= 9007199254740991. && Float.floor(n) == n =>
          commandSequence := max(commandSequence^, n);
          try {
            Option.iter(value => session.onCredential(
              switch (Melange_json.classify(value)) {
              | `Null => None
              | _ => Some(value)
              }
            ), StoreJson.field(json, "credential"));
            !ended^;
          } {
          | _ => terminate("transport"); false
          };
        | _ => terminate("transport"); false
        };
      },
    }, Schema.session);

    let encodeAction = action =>
      try(Ok(Schema.action_to_json(action))) {
      | error => Error(Printexc.to_string(error))
      };

    let sendCommand = (id, action) =>
      switch (Controller.getConnectionHandle()) {
      | Some((_, subscription)) when Mux.needsSnapshot(subscription) =>
        /* No send was attempted. Leave the socket and its other listeners
           alive to receive the pending recovery snapshot. */
        Error("Waiting for an authoritative snapshot")
      | Some((handle, subscription)) when commandReady^ =>
        switch (encodeAction(action)) {
        | Error(reason) => Error(reason)
        | Ok(payload) =>
          let sequence = commandSequence^ +. 1.;
          let sent = try {
            sequence <= 9007199254740991. && Mux.sendPositionedCommand(
              ~subscription, ~actionId=id, ~sequence, ~action=payload, handle,
            );
          } {
          | _ => false
          };
          if (sent) {
            commandSequence := sequence;
            Hashtbl.replace(commands, id, action);
            Controller.scheduleAckTimeout(id, () =>
              if (Hashtbl.mem(commands, id)) {endCommandSubscription(~reason="timeout", handle, subscription)}
            );
            StoreRuntimeLifecycle.markActionPending(lifecycle, id);
            Ok(id);
          } else {
            endCommandSubscription(handle, subscription);
            Error(hasSession ? "Session ended; command outcome unknown" : "Command was not sent");
          };
        };
      | _ => Error("No confirmed session")
      };

    let clearPendingScopeReady = scopeGeneration =>
      switch (pendingScopeReadyRef.contents) {
      | Some((pendingGeneration, _)) when pendingGeneration == scopeGeneration =>
        pendingScopeReadyRef := None
      | _ => ()
      };

    let resolvePendingScopeReady = () =>
      switch (pendingScopeReadyRef.contents) {
      | Some((_, resolveReady)) =>
        pendingScopeReadyRef := None;
        resolveReady();
      | None => ()
      };

    let nextScopeGeneration = () => {
      resolvePendingScopeReady();
      let nextGeneration = scopeGenerationRef.contents + 1;
      scopeGenerationRef := nextGeneration;
      incr(lastScan);
      scanning := false;
      nextGeneration;
    };

    let isCurrentScopeGeneration = scopeGeneration =>
      StoreRuntimeHelpers.shouldApplyScopeGeneration(
        ~startedGeneration=scopeGeneration,
        ~currentGeneration=scopeGenerationRef.contents,
      );

    [@melange_only]
    let notifyStreamingChanged = () => {
      let (_signal, setStreamingRevisionSignal) = streamingRevisionSignal;
      streamingRevisionRef := streamingRevisionRef.contents + 1;
      setStreamingRevisionSignal(streamingRevisionRef.contents);
    };

    [@native_only]
    let notifyStreamingChanged = () => ();

    let updateStreamingState = reducer => {
      streamingRef := reducer(streamingRef.contents);
      notifyStreamingChanged();
    };

    /* The server does not repeat events. One that was missed can be the end of a
       stream, so the state never outlives the connection that it came over. */
    let forgetStreams = () =>
      if (streamingRef^ !== Schema.emptyStreamingState) {
        updateStreamingState(_ => Schema.emptyStreamingState);
      };

    let broadcastOptimisticAction = (record: StoreCache.action_record(action)) =>
      switch%platform () {
      | Melange =>
        switch (Controller.getBroadcastChannel()) {
        | Some(channel) =>
          StoreBroadcast.postMessage(
            channel,
            StoreJson.stringify(
              json => json,
              StoreJson.Object.make(dict => {
                StoreJson.Object.setString(dict, "type", "optimistic_action");
                StoreJson.Object.setString(dict, "scopeKey", record.scopeKey);
                StoreJson.Object.setString(dict, "actionId", record.id);
              }),
            ),
          )
        | None => ()
        }
      | Native => ()
      };

    let broadcastConfirmedState = (state: state) =>
      switch%platform () {
      | Melange =>
        switch (Controller.getBroadcastChannel()) {
        | Some(channel) =>
          StoreBroadcast.postMessage(
            channel,
            StoreJson.stringify(
              json => json,
              StoreJson.Object.make(dict => {
                StoreJson.Object.setString(dict, "type", "confirmed_state");
                StoreJson.Object.setString(dict, "scopeKey", Schema.scopeKeyOfState(state));
                StoreJson.Object.setFloat(dict, "timestamp", Schema.timestampOfState(state));
                StoreJson.Object.setJson(dict, "state", Schema.state_to_json(state));
              }),
            ),
          )
        | None => ()
        }
      | Native => ()
      };

    let persistConfirmedState = (~broadcast: bool=true, state: state) =>
      switch%platform () {
      | Melange =>
        let _ =
          StoreRuntimeLifecycle.trackPersistenceOp(lifecycle, () => cacheSetState({
              scopeKey: Schema.scopeKeyOfState(state),
              state,
              timestamp: Schema.timestampOfState(state),
            }),);
        if (broadcast) {
          broadcastConfirmedState(state);
        };
        ();
      | Native => ()
      };

    /* An ack is authoritative even if the local ledger is unavailable.
       Do not let a failed write strand the caller or reapply a settled row. */
    let tryLedgerWrite = write =>
      try(write()) {
      | error => Js.Promise.reject(error)
      }
      |> Js.Promise.catch(_error => {
           Js.log("StoreRuntime: action persistence failed for " ++ Schema.storeName);
           Js.Promise.resolve();
         });

    let persistPending = (record: StoreCache.action_record(action)) =>
      tryLedgerWrite(() =>
        cachePutAction(record)
        |> Js.Promise.then_(() => {
             if (Schema.cache == `IndexedDB && Hashtbl.mem(pendingActions, record.id)) {
               Hashtbl.replace(durableActions, record.id, ());
             };
             Js.Promise.resolve();
           })
      );

    let replayCachedActions = (~actions: StoreSource.actions(state), ~confirmed, records) => {
      let idsToDelete =
        StoreRuntimeHelpers.getPrunableAckedActionIds(
          ~confirmedTimestamp=Schema.timestampOfState(confirmed),
          ~records,
        );
      let remaining =
        records->Js.Array.filter(~f=(record: StoreCache.action_record(option(action))) =>
          !hasSettledActionId(record.id)
        );
      actions.set(
        StoreRuntimeHelpers.replayActions(
          ~confirmed,
          ~records=remaining,
          ~reduce=(state, record) =>
            switch (record.action) {
            | Some(action) => Schema.reduce(~state, ~action)
            | None => state
            },
        ),
      );
      if (Array.length(idsToDelete) > 0) {
        let _ = tryLedgerWrite(() => cacheDeleteActions(~ids=idsToDelete, ()));
        ();
      };
    };

    let rec refreshOptimisticState = () =>
      switch%platform () {
      | Melange =>
        if (replayInProgressRef.contents) {
          replayNeededRef := true;
          ();
        } else {
          switch (sourceRef.contents) {
          | Some(actions) =>
            replayInProgressRef := true;
            let confirmedState = confirmedStateRef.contents;
            let generation = scopeGenerationRef.contents;
            let stillCurrent = () =>
              StoreRuntimeHelpers.shouldApplyReplay(
                ~startedGeneration=generation,
                ~currentGeneration=scopeGenerationRef.contents,
                ~confirmed=confirmedState,
                ~current=confirmedStateRef.contents,
                ~superseded=replayNeededRef.contents,
              );
            let _ =
              Js.Promise.then_(
                records => {
                  if (stillCurrent()) {
                    replayCachedActions(~actions, ~confirmed=confirmedState, records);
                  };
                  Js.Promise.resolve();
                },
                cacheGetActionsByScope(
                  ~scopeKey=Schema.scopeKeyOfState(confirmedState),
                  (),
                ),
              )
              |> Js.Promise.catch(_err => {
                   /* On IDB failure, fall back to confirmed state without optimistic overlay */
                   Js.log(
                     "StoreRuntime: refreshOptimisticState failed for "
                     ++ Schema.storeName
                     ++ ", falling back to confirmed state",
                   );
                   if (stillCurrent()) {
                     actions.set(confirmedState);
                   };
                   Js.Promise.resolve();
                 })
              |> Js.Promise.then_(() => {
                   replayInProgressRef := false;
                   if (replayNeededRef.contents) {
                     replayNeededRef := false;
                     refreshOptimisticState();
                   };
                   Js.Promise.resolve();
                 });
            ();
          | None => ()
          };
        }
      | Native => ()
      };

    let applyExternalConfirmedState =
        (~actions: StoreSource.actions(state), nextState: state) => {
      confirmedStateRef := nextState;
      actions.set(nextState);
      refreshOptimisticState();
    };

    let sendToTransport = (record: StoreCache.action_record(action)) =>
      switch (Controller.getConnectionHandle()) {
      /* A malformed persisted key cannot be repaired by reconnecting. */
      | _ when !UUID.isValidKey(record.id) => Error("actionId must be a valid UUID")
      | None => Ok(false)
      | Some((handle, own)) =>
        let subscription = isCurrentScope(record) ? Some(own) : joinedFor(record);
        switch (encodeAction(record.action), subscription) {
        | (Error(message), _) => Error(message)
        | (Ok(_), None) => Ok(false)
        | (Ok(payload), Some(subscription)) =>
          /* A socket can close between readyState and send. Keep the
             durable action pending for reconnect in that case. */
          try(Ok(Mux.sendMutation(
            ~subscription,
            ~actionId=record.id,
            ~action=payload,
            handle,
          ))) {
          | _ => Ok(false)
          }
        }
      };

    let rec dispatch = (action: action) => {
      let run = () => {
        let _ = executeDispatchWithId(UUID.make(), action);
        ();
      };
      Controller.isEmitting() ? Controller.queueDispatch(run) : run();
    }

    and sendQueuedRecord = (record: StoreCache.action_record(action)) => {
      /* The scope can change while persisting a dispatch or waiting to retry.
         Leave its ledger row for the next connection that covers the scope. */
      let currentScope = () => isCurrentScope(record);
      let covered = currentScope() || Option.is_some(joinedFor(record));
      /* A dispatch's initial ledger write can complete during the very
         same open that reads it back. Only one path may arm a retry. */
      if (sourceRef^ == None || !covered || hasSettledActionId(record.id)
          || Controller.awaitingAck(record.id)) {
        Js.Promise.resolve();
      } else {
        switch (sendToTransport(record)) {
        | Error(message) =>
          settleAction(~shouldApplySideEffects=currentScope, record, Error(message))
        | Ok(sent) =>
          let status = sent ? StoreActionLedger.Syncing : StoreActionLedger.Pending;
          let nextRecord = {...record, status: StoreActionLedger.statusToString(status)};
          putPendingActionRecord(nextRecord);
          if (sent) {
            Controller.scheduleAckTimeout(record.id, () => handleAckTimeout(record.id));
          } else if (currentScope() && isOpen()) {
            /* Another store of the page is sending it already, and only that one
               gets the answer. So this one asks again later. That is no retry:
               it has not sent anything itself. */
            Controller.scheduleAckTimeout(record.id, () => {
              Controller.clearAckTimeout(record.id);
              sendQueuedRecord(nextRecord)->ignore;
            });
          } else {
            leaveWhenAnswered(record);
          };
          persistPending(nextRecord);
        };
      };
    }

    and finishAction = (~shouldApplySideEffects, ~actionId, ~action, outcome) => {
      finishMutation(actionId, outcome);
      StoreRuntimeLifecycle.markActionSettled(lifecycle, actionId);
      if (shouldApplySideEffects()) {
        switch (outcome) {
        | Ok(()) =>
          emitEvent(StoreEvents.ActionAcked({actionId, action}));
          switch (action, Schema.onActionAck) {
          | (Some(action), Some(onAck)) => onAck(~dispatch, ~action, ~actionId)
          | _ => ()
          };
        | Error(message) =>
          refreshOptimisticState();
          emitEvent(StoreEvents.ActionFailed({actionId, action, message}));
          Schema.onActionError(message);
        };
      };
    }

    and settleAction = (~shouldApplySideEffects, record: StoreCache.action_record(action), outcome) => {
      let actionId = record.id;
      /* The page can open another scope while the ledger is written. An author
         hears of a failure in any of their scopes. */
      let isTold = () =>
        shouldApplySideEffects() || outcome != Ok(()) && isAuthorHere(record);
      if (!hasSettledActionId(actionId)
          && StoreActionLedger.shouldAcceptAck(StoreActionLedger.statusOfString(record.status))) {
        Controller.clearAckTimeout(actionId);
        markActionSettledInMemory(actionId);
        Option.iter(Hashtbl.remove(refusals), record.subscription);
        leaveWhenAnswered(record);
        let (status, error) = switch (outcome) {
        | Ok(()) => (StoreActionLedger.Acked, None)
        | Error(message) => (StoreActionLedger.Failed, Some(message))
        };
        tryLedgerWrite(() => cachePutAction({
          ...record, status: StoreActionLedger.statusToString(status), error,
        }))
        |> Js.Promise.then_(() => {
             finishAction(
               ~shouldApplySideEffects=isTold,
               ~actionId,
               ~action=Some(record.action),
               outcome,
             );
             Js.Promise.resolve();
           });
      } else {
        Js.Promise.resolve();
      };
    }

    and handleAckTimeout = actionId =>
      switch%platform () {
      | Melange =>
        Controller.clearAckTimeout(actionId);
        /* Only sends with an in-memory pending record schedule a timer.
           Settlement removes it synchronously, so a late timer is a no-op. */
        switch (Hashtbl.find_opt(pendingActions, actionId)) {
        | None => ()
        | Some(record) =>
          let _ =
            if (record.retryCount < StoreActionLedger.maxRetries) {
              sendQueuedRecord({...record, retryCount: record.retryCount + 1});
            } else if (isCurrentScope(record)) {
              settleAction(
                ~shouldApplySideEffects=() => isCurrentScope(record),
                record,
                Error("Timed out waiting for acknowledgement"),
              );
            } else {
              /* Nobody here waits for it. A later connection tries as often
                 again. */
              let record = {
                ...record,
                status: StoreActionLedger.statusToString(Pending),
                retryCount: 0,
              };
              putPendingActionRecord(record);
              leaveWhenAnswered(record);
              persistPending(record);
            };
          ();
        };
      | Native => ()
      }

    and executeDispatchWithId = (actionId: string, action: action) =>
      switch (sourceRef.contents) {
      | _ when retired() => Error("Connection owner retired")
      | _ when !UUID.isValidKey(actionId) => Error("actionId must be a valid UUID")
      | Some(actions) =>
        let currentState = actions.get();
        let validationResult =
          StoreRuntimeHelpers.validateAction(
            ~state=currentState,
            ~action,
            ~validate=Schema.validate,
          );
        /* Offline dispatch may never reach the transport, so check the codec
           before publishing an optimistic action. */
        let enqueue = () => {
          let nextState = Schema.reduce(~state=currentState, ~action);
          let identity = identityOf(nextState);
          /* Another scope of the same person sends it over this subscription. An
             action that ends the last one still goes over that. */
          let subscription =
            Option.bind(identity, _ =>
              switch (Schema.subscriptionOfState(nextState)) {
              | None => Schema.subscriptionOfState(currentState)
              | next => next
              }
            );
          let ledgerRecord =
            StoreActionLedger.make(
              ~id=actionId,
              ~scopeKey=Schema.scopeKeyOfState(nextState),
              ~identity?,
              ~subscription=?Option.map(Schema.encodeSubscription, subscription),
              ~action,
              (),
            );
          StoreRuntimeLifecycle.markActionPending(lifecycle, actionId);
          putPendingActionRecord(ledgerRecord);
          actions.set(nextState);
          let _ =
            persistPending(ledgerRecord)
            /* A new mount may already have a source for this same scope.
               Only its own ledger scan may resume a detached dispatch. A scan
               that is under way sends this one too, after what came before. */
            |> Js.Promise.then_(() =>
                 Hashtbl.mem(pendingActions, actionId) && !scanning^
                   ? sendQueuedRecord(ledgerRecord) : Js.Promise.resolve()
               )
            |> Js.Promise.then_(() => {
                 if (Hashtbl.mem(pendingActions, actionId)) {
                   broadcastOptimisticAction(ledgerRecord);
                 };
                 Js.Promise.resolve();
               });
          Ok(actionId);
        };
        switch (validationResult) {
        | Deny(reason) => Error(reason)
        | Allow when privateOnline => sendCommand(actionId, action)
        | Allow =>
          switch (encodeAction(action)) {
          | Error(reason) =>
            /* Nothing was applied. Report it as a failed action: a plain
               dispatch has no promise to carry the error. */
            emitEvent(StoreEvents.ActionFailed({actionId, action: Some(action), message: reason}));
            Schema.onActionError(reason);
            Error(reason);
          | Ok(_) => enqueue()
          }
        };
      | None => Error("Store is not mounted")
      };

    let dispatchForMutation = (action: action): Js.Promise.t(unit) =>
      Js.Promise.make((~resolve, ~reject) => {
        let actionId = UUID.make();
        let run = () => {
          Hashtbl.replace(mutationWaiters, actionId, outcome =>
            switch (outcome) {
            | Ok(value) => resolve(. value)
            | Error(message) => reject(. Failure(message))
            }
          );
          try({
            switch (executeDispatchWithId(actionId, action)) {
            | Ok(_) => ()
            | Error(reason) => finishMutation(actionId, Error(reason))
            };
          }) {
          | error =>
            Hashtbl.remove(mutationWaiters, actionId);
            reject(. error);
          };
        };
        Controller.isEmitting() ? Controller.queueDispatch(run) : run();
      });

    /* Whether the server has answered for the open scope over this connection. */
    let ownAnswered = ref(false);

    /* The edge transport refuses a scope or an action by closing the connection
       with one of these codes. It takes what it gets in order, so the first
       action without an answer is to blame. */
    let countRefusal = code => {
      let waiting =
        Hashtbl.fold(
          (id, row: StoreCache.action_record(action), rows) =>
            Controller.awaitingAck(id) ? rows->Js.Array.concat(~other=[|row|]) : rows,
          pendingActions,
          [||],
        );
      if (ownAnswered^ && (code == 1008 || code == 1012) && Array.length(waiting) > 0) {
        let first: StoreCache.action_record(action) =
          StoreActionLedger.sortByEnqueuedAt(waiting)[0];
        Option.iter(
          channel =>
            Hashtbl.replace(refusals, channel, (refusalsOf(channel) + 1, Js.Date.now())),
          first.subscription,
        );
      };
    };

    /* Reconnect, not the old socket's timers, resumes what was sent over it. */
    let endConnection = () => {
      ownAnswered := false;
      Hashtbl.clear(awaited);
      Controller.leaveAll();
      Hashtbl.iter((id, _) => Controller.clearAckTimeout(id), pendingActions);
    };

    /* Joins the channel of an action from another scope until that is settled,
       and says whether it could. The page goes on with the scope that is open,
       and hears only of what fails. */
    let joinFor = ({subscription, _}: StoreCache.action_record('a)) => {
      let own =
        Option.map(Schema.encodeSubscription, Schema.subscriptionOfState(confirmedStateRef^));
      switch (subscription, Controller.getConnectionHandle()) {
      | (Some(channel), _) when Option.is_some(Controller.joined(channel)) => true
      | (Some(channel), Some((mux, _)))
          when isOpen() && refusalsOf(channel) < StoreActionLedger.maxRetries =>
        /* If the open scope has this channel too, what the server has answered
           for that counts here as well. */
        if (subscription != own || !ownAnswered^) {
          Hashtbl.replace(awaited, channel, ());
        };
        let settle = (actionId, status, error) =>
          switch (Hashtbl.find_opt(pendingActions, actionId)) {
          | None => ()
          | Some(_) when status != "ok" && Hashtbl.mem(awaited, channel) =>
            /* The server has refused the channel without a look at the action. */
            leaveChannel(channel)
          | Some(record) =>
            let outcome =
              status == "ok" ? Ok(()) : Error(Option.value(error, ~default="Mutation failed"));
            settleAction(~shouldApplySideEffects=() => false, record, outcome)->ignore;
          };
        try {
          Mux.subscribeChecked(
            ~channel,
            ~onRegistered=Controller.join(channel),
            ~onPatch=(~payload as _, ~timestamp as _) => true,
            ~onSnapshot=_ => {
              Hashtbl.remove(awaited, channel);
              true;
            },
            ~onAck=settle,
            mux,
          )
          ->ignore;
          true;
        } {
        | _ =>
          leaveChannel(channel);
          false;
        };
      | _ => false
      };
    };

    /* One failed read says little about what is in the ledger. So this tries
       twice more, before the store goes on with what it has in memory. It does
       not wait longer for the browser than for an answer of the server. */
    let readLedger = (~isWanted, read) =>
      Js.Promise.make((~resolve, ~reject as _) => {
        let late = ref(false);
        let deadline =
          setTimeout(
            () => {
              late := true;
              resolve(. None);
            },
            StoreActionLedger.ackTimeoutMs,
          );
        let finish = found => {
          clearTimeout(deadline);
          resolve(. found);
        };
        let rec attempt = n =>
          if (late^ || !isWanted()) {
            finish(None);
          } else {
            read()
            |> Js.Promise.then_(rows => {
                 finish(Some(rows));
                 Js.Promise.resolve();
               })
            |> Js.Promise.catch(_ => {
                 if (n == 3) {
                   finish(None);
                 } else {
                   setTimeout(() => attempt(n + 1), n * 200)->ignore;
                 };
                 Js.Promise.resolve();
               })
            |> ignore;
          };
        attempt(1);
      });

    /* Sends what is unsent, also what the same person did in another scope. All
       of it goes out in the order in which it was done: one action may create
       what a later one deletes. */
    let resumePendingActions = scopeGeneration =>
      switch%platform () {
      | Melange =>
        let scopeKey = Schema.scopeKeyOfState(confirmedStateRef^);
        let identity = identityOf(confirmedStateRef^);
        /* Merge one durable scan with live dispatches. Storage can be
           disabled or unavailable; never depend on a second socket queue. */
        let durableAtStart = Hashtbl.copy(durableActions);
        incr(lastScan);
        let scan = lastScan^;
        let isWanted = () => scan == lastScan^;
        scanning := true;
        let _ =
          readLedger(~isWanted, () => cacheGetSendable(~scopeKey, ~identity, ()))
          |> Js.Promise.then_(found => {
               if (isWanted()) {
                 scanning := false;
                 let records =
                   switch (found) {
                   | Some(records) => records
                   | None =>
                     Hashtbl.clear(durableAtStart);
                     [||];
                   };
                 let missing = Hashtbl.copy(pendingActions);
                 let isOwn = (row: StoreCache.action_record(option(action))) =>
                   row.scopeKey == scopeKey;
                 let isMine = (row: StoreCache.action_record(option(action))) =>
                   Option.is_some(identity) && row.identity == identity;
                 let complete = (row: StoreCache.action_record(option(action)), outcome) => {
                   Controller.clearAckTimeout(row.id);
                   markActionSettledInMemory(row.id);
                   finishAction(
                     ~shouldApplySideEffects=() =>
                       isCurrentScopeGeneration(scopeGeneration)
                       && (isOwn(row) || outcome != Ok(())),
                     ~actionId=row.id, ~action=row.action, outcome,
                   );
                 };
                 records->Js.Array.forEach(~f=(row: StoreCache.action_record(option(action))) => {
                   switch (row.action) {
                   | Some(_) => Hashtbl.remove(missing, row.id)
                   /* It cannot be read, but nobody has settled it. If it is in
                      memory as well, it is sent from there. */
                   | None => Hashtbl.remove(durableAtStart, row.id)
                   };
                   let status = StoreActionLedger.statusOfString(row.status);
                   if (StoreActionLedger.isTerminalStatus(status) && Hashtbl.mem(pendingActions, row.id)) {
                     /* A different tab already settled this row while this
                        connection was offline. Do not reopen it. */
                     complete(row, status == Acked ? Ok(()) :
                       Error(Option.value(row.error, ~default="Mutation failed")));
                   };
                 });
                 /* Only covered acknowledgements are pruned. A failed scan
                    or a write racing this scan is not evidence of success. */
                 let all = Hashtbl.fold((id, known: StoreCache.action_record(action), acc) => {
                   let row = {...known, action: Some(known.action)};
                   let covered = isOwn(row) || isMine(row);
                   if (Hashtbl.mem(durableAtStart, id) && covered
                       && Hashtbl.mem(pendingActions, id) && isCurrentScopeGeneration(scopeGeneration)) {
                     complete(row, Ok(()));
                     acc;
                   } else {
                     acc->Js.Array.concat(~other=[|row|]);
                   };
                 }, missing, records);
                 StoreActionLedger.sortByEnqueuedAt(all)
                 ->Js.Array.forEach(~f=(row: StoreCache.action_record(option(action))) =>
                     switch (row.action) {
                     | Some(action)
                         when isCurrentScopeGeneration(scopeGeneration)
                         && StoreActionLedger.shouldSendOnOpen(StoreActionLedger.statusOfString(row.status))
                         && !hasSettledActionId(row.id)
                         && (isOwn(row) || isMine(row) && joinFor(row)) =>
                       sendQueuedRecord({...row, action})->ignore
                     | _ => ()
                     }
                   );
               };
               Js.Promise.resolve();
             });
        ();
      | Native => ()
      };

    let handleAck = (~shouldApplySideEffects, actionId, status, error) => {
      let outcome =
        switch (status) {
        | "ok" => Some(Ok(()))
        | "error" => Some(Error(Option.value(~default="Mutation failed", error)))
        | _ => None
        };
      switch (outcome) {
      | None => ()
      | Some(outcome) when privateOnline =>
        if (shouldApplySideEffects()) {
          switch (settleCommand(actionId, outcome)) {
          | Some(action) when shouldApplySideEffects() =>
            switch (outcome) {
            | Ok(()) =>
              emitEvent(StoreEvents.ActionAcked({actionId, action: Some(action)}));
              Option.iter(ack => ack(~dispatch, ~action, ~actionId), Schema.onActionAck);
            | Error(message) =>
              emitEvent(StoreEvents.ActionFailed({actionId, action: Some(action), message}));
              Schema.onActionError(message);
            };
          | _ => ()
          };
        }
      | Some(outcome) =>
        /* Replay registers a pending record just like an initial dispatch.
           An unsolicited ack must not read or settle a different ledger row. */
        switch (Hashtbl.find_opt(pendingActions, actionId)) {
        | Some(record) => settleAction(~shouldApplySideEffects, record, outcome)->ignore
        | None => ()
        }
      };
    };

    let applyConfirmed = state => {
      confirmedStateRef := state;
      switch (Schema.policy) {
      | OfflineFirst =>
        persistConfirmedState(~broadcast=true, state);
        refreshOptimisticState();
      | PrivateOnline(_) =>
        Option.iter((source: StoreSource.actions(state)) => source.set(state), sourceRef^);
      };
    };

    /* A snapshot observer may immediately send a command. Notify only
       after the router has committed the accepted recovery baseline. */
    let notifyConfirmed = () => {
      switch (Schema.policy) {
      | OfflineFirst => ()
      | PrivateOnline({onConfirmed, _}) => onConfirmed(confirmedStateRef^)
      };
    };

    let handleSnapshot = (snapshotJson: StoreJson.json) => {
      let snapshotState = Schema.state_of_json(snapshotJson);
      /* Drop snapshots for scopes the store has already moved off. A scope
         change disposes and recreates the connection; a replayed or in-flight
         snapshot from the previous channel must not clobber the state of the
         scope we navigated to (e.g. resurrecting a just-deleted selection). */
      let scopeMatches =
        switch (sourceRef.contents) {
        | Some(actions) =>
          Schema.scopeKeyOfState(actions.get())
          == Schema.scopeKeyOfState(snapshotState)
        | None => true
        };
      if (!scopeMatches) {
        false;
      } else {
        /* Ordering contract: snapshot application, persistence, and optimistic
           replay complete before any future snapshot-adjacent events fire. Raw
           snapshot transport frames are intentionally not part of the public
           event surface. */
        /* The selected handle, never a snapshot field, owns the target. */
        if (privateOnline) {clearAttachTimer(); commandReady := true};
        applyConfirmed(snapshotState);
        true;
      };
    };

    let handlePatch = (~payload: StoreJson.json, ~timestamp: float) => {
      switch (Schema.decodePatch(payload)) {
      | Some(patch) =>
        let nextConfirmedState =
          Schema.setTimestamp(
            ~state=Schema.updateOfPatch(patch, confirmedStateRef.contents),
            ~timestamp,
          );
        /* Ordering contract: patch application, persistence, and optimistic
           replay complete before any patch-adjacent events fire. Raw patch
           frames stay internal to the synced runtime. */
        applyConfirmed(nextConfirmedState);
        notifyConfirmed();
        /* Reconcile streaming state after confirmed patch */
        switch (Schema.streams) {
        | Some({reconcilePatch, _}) =>
          updateStreamingState(streaming => reconcilePatch(patch, streaming));
        | None => ()
        };
        true;
      | None => false
      };
    };

    let handleCustom = (payload: StoreJson.json) => {
      switch (Schema.streams) {
      | Some({decodeStreamEvent, reduceStream, _}) =>
        switch (decodeStreamEvent(payload)) {
        | Some(event) =>
          updateStreamingState(streaming => reduceStream(streaming, event))
        | None => ()
        }
      | None => ()
      };
      emitEvent(StoreEvents.CustomEvent(payload));
      switch (Schema.onCustom) {
      | Some(onCustom) => onCustom(payload)
      | None => ()
      };
    };

    let handleMedia = (payload: StoreJson.json) => {
      emitEvent(StoreEvents.MediaEvent(payload));
      switch (Schema.onMedia) {
      | Some(onMedia) => onMedia(payload)
      | None => ()
      };
    };

    let handleConnectionError = (message: string) => {
      emitEvent(StoreEvents.ConnectionError(message));
      switch (Schema.onError) {
      | Some(onError) => onError(~dispatch)(message)
      | None => ()
      };
    };

    let startSubscription = (~scopeGeneration, state): Js.Promise.t(unit) =>
      switch (Schema.subscriptionOfState(state)) {
      | Some(subscription) =>
        StoreRuntimeLifecycle.markConnectionWaiting(lifecycle);
        Controller.disposeConnectionHandle();
        Js.Promise.make((~resolve, ~reject as _) => {
          let resolveUnit = v => resolve(. v);
          let resolveScopeReady = () => {
            clearPendingScopeReady(scopeGeneration);
            resolveUnit(());
          };
          /* Only session bindings survive a throwing hot-open callback.
             Otherwise registration fails and must reject boot. */
          let completeOpen = notify =>
            if (hasSession) {
              Fun.protect(~finally=resolveScopeReady, notify);
            } else {
              notify();
              resolveScopeReady();
            };
          pendingScopeReadyRef := Some((scopeGeneration, resolveScopeReady));
          let multiplexed = switch (Schema.owner) {
          | Some(owner) => Owner.borrow(owner)
          | None =>
            let mux = Mux.make(~eventUrl=Schema.eventUrl, ~baseUrl=Schema.baseUrl);
            if (privateOnline) {Mux.setManual(mux)};
            mux;
          };
          let _ =
            Mux.subscribeChecked(
              ~session=?binding,
              ~recovery=privateOnline ? RealtimeClient.Manual : RealtimeClient.Automatic,
              ~onRegistered=origin =>
                switch (Schema.owner) {
                | Some(_) => Controller.setBorrowedConnection((multiplexed, origin))
                | None => Controller.setConnectionHandle(Some((multiplexed, origin)))
                },
              ~channel=Schema.encodeSubscription(subscription),
              ~updatedAt=hasSession ? 0. : Schema.timestampOfState(state),
              ~onOpen=() => completeOpen(() => {
                if (isCurrentScopeGeneration(scopeGeneration)) {
                  StoreRuntimeLifecycle.markConnectionOpen(lifecycle);
                  let lifecycleEvent =
                    if (Controller.getHasOpened()) {
                      StoreEvents.Reconnect;
                    } else {
                      Controller.setHasOpened(true);
                      StoreEvents.Open;
                    };
                  /* Lifecycle events originate from the store-owned sync runtime instead
                     of demo code so reconnect/open ordering stays centralized. */
                  emitEvent(lifecycleEvent);
                  switch (Schema.onOpen) {
                  | Some(onOpen) => onOpen(~dispatch)
                  | None => ()
                  };
                  /* A listener may have moved on to another scope. */
                  if (!privateOnline && isCurrentScopeGeneration(scopeGeneration)) {
                    resumePendingActions(scopeGeneration);
                  };
                };
              }),
              ~onCloseCode=code =>
                if (isCurrentScopeGeneration(scopeGeneration)) {
                  forgetStreams();
                  if (privateOnline) {
                    endCommands(endReason^);
                    resolveScopeReady();
                  } else {
                    countRefusal(code);
                    endConnection();
                  };
                  if (isCurrentScopeGeneration(scopeGeneration)) {
                    StoreRuntimeLifecycle.markConnectionWaiting(lifecycle);
                    emitEvent(StoreEvents.Close);
                    switch (Schema.policy) {
                    | OfflineFirst => ()
                    | PrivateOnline({onDisconnect, _}) => onDisconnect(code)
                    };
                  };
                },
              ~onPatch=(~payload, ~timestamp) =>
                isCurrentScopeGeneration(scopeGeneration) && !hasSession && (!privateOnline || commandReady^)
                && handlePatch(~payload, ~timestamp),
              ~onSnapshot=snapshotJson =>
                isCurrentScopeGeneration(scopeGeneration) && {
                  ownAnswered := true;
                  handleSnapshot(snapshotJson);
                },
              ~onSnapshotConfirmed=() =>
                if (isCurrentScopeGeneration(scopeGeneration)) {notifyConfirmed()},
              ~onAck=(actionId, status, error) =>
                handleAck(
                  ~shouldApplySideEffects=() =>
                    isCurrentScopeGeneration(scopeGeneration),
                  actionId,
                  status,
                  error,
                ),
              ~onCustom=payload =>
                if (isCurrentScopeGeneration(scopeGeneration)) {
                  handleCustom(payload);
                },
              ~onMedia=payload =>
                if (!hasSession && isCurrentScopeGeneration(scopeGeneration)) {
                  handleMedia(payload);
                },
              ~onError=message =>
                if (isCurrentScopeGeneration(scopeGeneration)) {
                  if (hasSession) {
                    terminate(message);
                  } else {
                    if (privateOnline && Option.is_some(Schema.owner)) {terminate(message)};
                    handleConnectionError(message);
                  };
                },
              multiplexed,
            );
          switch (Schema.onMultiplexedHandle) {
          | Some(callback) => callback(multiplexed)
          | None => ()
          };
        })
      | None =>
        StoreRuntimeLifecycle.markConnectionNotApplicable(lifecycle);
        Controller.disposeConnectionHandle();
        Js.Promise.resolve()
      };

    /* Stop waiting for the previous scope, but keep durable rows so the
       next mount can retry with the original ID. What the same person has left
       stays in memory too, in case the ledger fails. */
    let detachOtherScopes = scopeKey => {
      let identity = identityOf(confirmedStateRef^);
      Hashtbl.iter(
        (id, record: StoreCache.action_record(action)) =>
          if (record.scopeKey != scopeKey) {
            Controller.clearAckTimeout(id);
            if (identity == None || record.identity != identity) {
              Hashtbl.remove(pendingActions, id);
              Hashtbl.remove(durableActions, id);
            };
            finishMutation(id, Error("Store scope changed; mutation outcome unknown"));
            StoreRuntimeLifecycle.markActionSettled(lifecycle, id);
          },
        Hashtbl.copy(pendingActions),
      );
    };

    let restoreScope = (~actions: StoreSource.actions(state), ~scopeGeneration, scopeKey) => {
      let _ =
        cacheGetState(~scopeKey, ())
        |> Js.Promise.catch(_error => {
             Js.log("StoreRuntime: cannot read cached state for " ++ Schema.storeName);
             Js.Promise.resolve(None);
           })
        |> Js.Promise.then_((cached: option(StoreCache.state_record(state))) => {
             if (isCurrentScopeGeneration(scopeGeneration)) {
               let baseState =
                 StoreRuntimeHelpers.selectHydrationBase(
                   ~initialState=confirmedStateRef.contents,
                   ~persistedState=Option.map((r: StoreCache.state_record(state)) => r.state, cached),
                   ~timestampOfState=Schema.timestampOfState,
                 );
               confirmedStateRef := baseState;
               persistConfirmedState(~broadcast=false, baseState);
               actions.set(baseState);
               refreshOptimisticState();
             };
             Js.Promise.resolve();
           });
      ();
    };

    let handleScopeChange = (~actions, nextState: state) => {
      let scopeKey = Schema.scopeKeyOfState(nextState);
      lastHandledScopeRef := Some(scopeKey);
      if (privateOnline) {stopCommands()};
      let scopeGeneration = nextScopeGeneration();
      Controller.disposeConnectionHandle();
      forgetStreams();
      confirmedStateRef := nextState;
      endConnection();
      detachOtherScopes(scopeKey);
      let boot = startSubscription(~scopeGeneration, nextState);
      if (!privateOnline) {restoreScope(~actions, ~scopeGeneration, scopeKey)};
      boot;
    };

    let dispose = () => if (!hasSession || !disposed^) {
      disposed := true;
      unwatch^();
      unwatch := () => ();
      nextScopeGeneration()->ignore;
      Controller.disposeConnectionHandle();
      endCommands("disposed");
      Hashtbl.iter((id, _) => {
        Controller.clearAckTimeout(id);
        finishMutation(id, Error("Store disposed; mutation outcome unknown"));
        StoreRuntimeLifecycle.markActionSettled(lifecycle, id);
      }, Hashtbl.copy(pendingActions));
      Hashtbl.clear(pendingActions);
      Hashtbl.clear(durableActions);
      Hashtbl.clear(refusals);
      Option.iter(BroadcastChannel.close, Controller.getBroadcastChannel());
      Controller.setBroadcastChannel(None);
      removeQueryListener();
      sourceRef := None;
      confirmedStateRef := Schema.emptyState;
      streamingRef := Schema.emptyStreamingState;
      StoreRuntimeLifecycle.markConnectionNotApplicable(lifecycle);
    };

    let hydrateStore = () => {
      switch%platform () {
      | Melange =>
        if (hasSession && (mounted^ || ended^)) {
          invalid_arg("A session store can only be mounted once");
        };
        mounted := true;
        if (!privateOnline && Option.is_some(Schema.queries)) {
          let cache = UseQuery.getQueryCache();
          QueryCache.checkOwner(~owner=Schema.owner, cache);
          removeQueryListener();
          listenerCache := Some(cache);
        };
        unwatch^();
        Option.iter(owner => unwatch := Owner.onRetire(owner, dispose), Schema.owner);
      | Native => ()
      };
      if (privateOnline) {stopCommands()};
      let initialState = if (privateOnline) {
        Schema.emptyState;
      } else {
        switch%platform () {
        | Melange =>
          switch (
            Hydration.parseState(
              ~stateElementId=Schema.stateElementId,
              ~decodeState=Schema.state_of_json,
            )
          ) {
          | Some(state) => state
          | None => Schema.emptyState
          }
        | Native => Schema.emptyState
        }
      };

      confirmedStateRef := initialState;
      let _ = nextScopeGeneration();
      Controller.setHasOpened(false);
      Controller.disposeConnectionHandle();

      switch%platform () {
      | Melange =>
        let source =
          StoreSource.make(
             ~afterSet=nextState => {
               let newScopeKey = Schema.scopeKeyOfState(nextState);
               let scopeChanged =
                 switch (lastHandledScopeRef.contents) {
                 | Some(lastScope) => newScopeKey != lastScope
                 | None => true
                 };
               if (scopeChanged) {
                 switch (sourceRef.contents) {
                 | Some(actions) =>
                   let _ = handleScopeChange(~actions, nextState);
                   ();
                 | None => ()
                 };
               };
             },
            ~mount=
              actions => {
                sourceRef := Some(actions);
                if (!privateOnline) {
                  Option.iter(queryCache =>
                    Local.replaceLoadedQueryResultListener(
                      ~listenerIdRef=queryResultListenerIdRef,
                      ~queryCache,
                      ~queriesConfig=Schema.queries,
                      ~confirmedStateRef,
                      ~refreshOptimisticState,
                      (),
                    ), listenerCache^
                  );
                  let channel =
                    StoreBroadcast.openChannel("resync.store." ++ Schema.storeName);
                  Controller.setBroadcastChannel(Some(channel));
                  StoreBroadcast.setHandler(channel, message => {
                    switch (StoreJson.tryParse(message)) {
                    | Some(json) =>
                      let messageType =
                        StoreJson.optionalField(
                          ~json,
                          ~fieldName="type",
                          ~decode=Melange_json.Primitives.string_of_json,
                        );
                      let scopeKey =
                        StoreJson.requiredField(
                          ~json,
                          ~fieldName="scopeKey",
                          ~decode=Melange_json.Primitives.string_of_json,
                        );
                      let currentConfirmedState = confirmedStateRef.contents;
                      if (scopeKey
                          == Schema.scopeKeyOfState(currentConfirmedState)) {
                        switch (messageType) {
                        | Some("optimistic_action") => refreshOptimisticState()
                        | _ =>
                          let timestamp =
                            StoreJson.requiredField(
                              ~json,
                              ~fieldName="timestamp",
                              ~decode=Melange_json.Primitives.float_of_json,
                            );
                          if (timestamp
                              > Schema.timestampOfState(currentConfirmedState)) {
                            let nextState =
                              StoreJson.requiredField(
                                ~json,
                                ~fieldName="state",
                                ~decode=Schema.state_of_json,
                              );
                            applyExternalConfirmedState(~actions, nextState);
                          };
                        };
                      };
                    | None => ()
                    }
                  });
                };
                let bootPromise = handleScopeChange(~actions, initialState);
                let _ =
                  StoreRuntimeLifecycle.trackBoot(lifecycle, bootPromise)
                  |> Js.Promise.catch(_ => Js.Promise.resolve());
                ();
              },
            initialState,
          );
        StoreComputed.make(
          ~client=
            derive => Schema.makeStore(~state=source.value, ~derive, ()),
          ~server=() => Schema.makeStore(~state=initialState, ()),
        );
      | Native => Schema.makeStore(~state=initialState, ())
      };
    };

    module Events = {
      let listen = (listener: listener) => Controller.subscribe(listener);

      let unlisten = (listenerId: listener_id) => Controller.unsubscribe(listenerId);
    };

    [@melange_only]
    let useStreaming = () => {
      Tilia.React.useTilia();
      let (signal, _setSignal) = streamingRevisionSignal;
      let _ = signal->Tilia.Core.lift;
      streamingRef.contents;
    };

    [@native_only]
    let useStreaming = () => streamingRef.contents;

    module Context = MakeStoreContext({
      type nonrec t = t;
      let empty = empty;
    });

    let runtimeDispatchForMutation = dispatchForMutation;
    module HookRuntime = {
      type store = t;
      type action = Schema.action;
      let useStore = Context.useStore;
      let dispatchForMutation = runtimeDispatchForMutation;
    };

    module RuntimeHooks = MakeStoreHooks(HookRuntime);

    include RuntimeHooks.Public;
    let useConnectionStatus = () => useLifecycleStatus(lifecycle);

    module Hooks = {
      include RuntimeHooks.Public;
      let useStore = Context.useStore;
      let useStreaming = useStreaming;
      let useConnectionStatus = useConnectionStatus;
    };

    let flushCache = () => StoreRuntimeLifecycle.whenIdle(lifecycle);
    let whenReady = () => StoreRuntimeLifecycle.whenReady(lifecycle);
    let whenIdle = () => StoreRuntimeLifecycle.whenIdle(lifecycle);
    let status = () => StoreRuntimeLifecycle.status(lifecycle);

    type connection_status = StoreRuntimeTypes.connection_status;
    type status = StoreRuntimeTypes.status;
    type status_listener_id = StoreEvents.listener_id;
    let subscribeStatus = callback =>
      StoreRuntimeLifecycle.subscribeStatus(lifecycle,
        hasSession ? (status => try {callback(status)} { | _ => () }) : callback,
      );
    let unsubscribeStatus = id =>
      StoreRuntimeLifecycle.unsubscribeStatus(lifecycle, id);
  };

  module MakeWithPolicy = (Input: PolicySchema) => {
    include MakeConfigured({
      include Input;
      let owner = None;
      let session = None;
      let identityOfState = None;
    });
  };

  /* Stores that say whose state they hold. */
  module type IdentitySchema = {
    include Schema;
    let identityOfState: option(state => option(string));
  };

  module MakeWithIdentity = (Input: IdentitySchema) => {
    include MakeConfigured({
      include Input;
      let policy = OfflineFirst;
      let owner = None;
      let session = None;
    });
  };

  /* Existing functor consumers keep offline-first behavior. */
  module Make = (Input: Schema) => {
    include MakeWithPolicy({
      include Input;
      let policy = OfflineFirst;
    });
  };
};
