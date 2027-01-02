# universal-reason-react/store

> ⚠️ **API Stability**: APIs are not stable and are subject to change.

Tilia-backed store tooling for universal Reason React applications with synchronous SSR hydration, IndexedDB persistence, and optional realtime sync.

## Overview

The current store model is runtime-first:

- `StoreBuilder.buildLocal` builds a local-only runtime store
- `StoreBuilder.buildSynced` builds a realtime runtime store
- `StoreBuilder.buildCrud` builds a realtime runtime store with CRUD patches
- hydration is synchronous; private sessions start empty rather than reading an SSR payload
- IndexedDB is the browser persistence layer
- local-only stores persist confirmed snapshots to IndexedDB and sync across tabs with `BroadcastChannel`
- synced stores are offline-first by default, with an opt-in `PrivateOnline` policy for server-authoritative sessions without persistence or replay

The `Store` namespace re-exports common helpers (`Store.Json`, `Store.Crud`, `Store.Patch`, `Store.Runtime`, `Store.Sync`, and `Store.Frp`) so components and store modules can import one top-level namespace when desired.

## End-to-End Authoring Example

The smallest complete store in the repo is the todo demo. It shows the full path from types to reducer to store shape to component dispatch.

### 1) Define the store

`demos/todo/ui/src/TodoStore.re` keeps the whole authoring story in one place:

```reason
[@deriving json]
type todo = {id: string, text: string, completed: bool};

[@deriving json]
type state = {todos: array(todo), updated_at: float};

type action =
  | AddTodo(todo)
  | SetTodoCompleted({id: string, completed: bool})
  | RemoveTodo(string);

type store = {state: state, completed_count: int, total_count: int};

let emptyState: state = {todos: [||], updated_at: 0.0};

let completedCount = todos => todos->Js.Array.filter(~f=(item: todo) => item.completed)->Array.length;

let actionJson = (~kind, ~fill) =>
  StoreJson.Object.make(dict => {
    StoreJson.Object.setString(dict, "kind", kind);
    fill(dict);
  });

let action_to_json = action => switch (action) {
| AddTodo(todo) =>
  actionJson(
    ~kind="add_todo",
    ~fill=dict => StoreJson.Object.setJson(dict, "todo", todo_to_json(todo)),
  )
| SetTodoCompleted(input) =>
  actionJson(
    ~kind="set_todo_completed",
    ~fill=dict => {
      StoreJson.Object.setString(dict, "id", input.id);
      StoreJson.Object.setBool(dict, "completed", input.completed);
    },
  )
| RemoveTodo(id) =>
  actionJson(
    ~kind="remove_todo",
    ~fill=dict => StoreJson.Object.setString(dict, "id", id),
  )
};

let action_of_json = json => {
  let kind = StoreJson.requiredField(~json, ~fieldName="kind", ~decode=string_of_json);
  switch (kind) {
  | "add_todo" => AddTodo(StoreJson.requiredField(~json, ~fieldName="todo", ~decode=todo_of_json))
  | "set_todo_completed" =>
    SetTodoCompleted({
      id: StoreJson.requiredField(~json, ~fieldName="id", ~decode=string_of_json),
      completed:
        StoreJson.requiredField(~json, ~fieldName="completed", ~decode=bool_of_json),
    })
  | _ => RemoveTodo(StoreJson.requiredField(~json, ~fieldName="id", ~decode=string_of_json))
  };
};

let reduce = (~state: state, ~action: action) => {
  let updated_at = Js.Date.now();
  switch (action) {
  | AddTodo(todo) => {
      todos: StoreCrud.upsert(~getId=(item: todo) => item.id, state.todos, todo),
      updated_at,
    }
  | SetTodoCompleted(input) => {
      todos:
        Js.Array.map(
          ~f=(item: todo) => item.id == input.id ? {...item, completed: input.completed} : item,
          state.todos,
        ),
      updated_at,
    }
  | RemoveTodo(id) => {
      todos: StoreCrud.remove(~getId=(item: todo) => item.id, state.todos, id),
      updated_at,
    }
  };
};

module StoreDef =
  (val StoreBuilder.buildLocal(
    StoreBuilder.make()
    |> StoreBuilder.withSchema({
         emptyState,
         reduce,
         makeStore: (~state: state, ~derive: option(Tilia.Core.deriver(store))=?, ()) => {
           state: StoreBuilder.current(~derive?, ~client=state, ~server=() => state, ()),
            completed_count:
             StoreBuilder.derived(
               ~derive?,
               ~client=store => completedCount(store.state.todos),
               ~server=() => completedCount(state.todos),
               (),
             ),
            total_count:
             StoreBuilder.derived(~derive?, ~client=store => Array.length(store.state.todos), ~server=() => Array.length(state.todos), ()),
         },
       })
    |> StoreBuilder.withJson(~state_of_json, ~state_to_json, ~action_of_json, ~action_to_json)
    |> StoreBuilder.withLocalPersistence(
         ~storeName="todo.simple",
         ~scopeKeyOfState=_state => "default",
         ~timestampOfState=state => state.updated_at,
         ~stateElementId=None,
         (),
       )
  ));

include (
  StoreDef:
    StoreBuilder.Runtime.Exports
      with type state := state
      and type action := action
      and type t := store
);

type t = store;
module Context = StoreDef.Context;
```

### 2) Consume it from a component

`demos/todo/ui/src/HomePage.re` reads the store and dispatches actions directly:

```reason
let store = TodoStore.Context.useStore();

let handleSubmit = event => {
  preventDefault(event);
  let text = String.trim(newTodoText);
  if (text != "") {
    TodoStore.addTodo(store, text);
    setNewTodoText(_ => "");
  };
};
```

If you want to see how this store plugs into Dream SSR and hydration, jump to `docs/dream-router-store-setup.md`.

## Schema and Reducer Layer

Every store starts with `StoreBuilder.withSchema({emptyState, reduce, makeStore})`.

- `emptyState` is the SSR/server fallback and the initial client fallback.
- `reduce` is the pure state transition function. Keep it deterministic so retries and optimistic replay stay correct.
- `makeStore` defines the public store shape you expose to components.

`makeStore` is where you assemble the state surface using the projection helpers below:

- `StoreBuilder.current` for passthrough values
- `StoreBuilder.derived` for computed values
- `StoreBuilder.projected` when you need to project one shape into another before selecting from it

The `~derive` argument lets Tilia attach reactivity on the client; on the server the `~server` branch is used to keep SSR deterministic.

`StoreSignal.get()` reads the current value and records a Tilia dependency when
called during a reactive render or computation. Its `.value` field is a lifted
binding for insertion into a store, not an imperative snapshot. Independent UI
state, such as ecommerce's reservation unit, is read directly with
`PeriodList.Unit.get()` in reactive consumers rather than forwarded through the
inventory store.

## Projection Primitives

These are the building blocks used inside `makeStore`.

- `current(~client, ~server)` for raw values that should pass through unchanged.
- `derived(~client, ~server)` for computed values.
- `projected(~project, ~serverSource, ~fromStore, ~select)` for nested projections.

Use `current` for plain state fields, `derived` for counters and flags, and `projected` when the store shape is layered.

## Selector Helpers

`StoreBuilder.Selectors` and `StoreBuilder.Crud` are boilerplate reducers, not separate query engines. They just wrap the primitives above for common cases.

- `Selectors.passthrough` → plain field passthrough
- `Selectors.clientOnly` → client state with a server fallback
- `Selectors.arrayLength` / `Selectors.filteredCount` → counts from arrays
- `Selectors.field` / `Selectors.computed` → nested projection helpers
- `Crud.totalCount` / `Crud.filteredCount` → common CRUD-store counters

See `docs/API_REFERENCE.md` for the complete signatures.

## Bootstrap Helpers

`StoreBuilder.Bootstrap` removes repeated provider/hydration ceremony from app entrypoints. Hydrated-provider helpers also hydrate the default SSR query cache script (`id="query-cache"`) before rendering.

- `withHydratedProvider` for one store
- `withHydratedProviders` for nested stores
- `withCreatedProvider` for server-side store creation

If you need the raw context provider, you can still use it directly, but `Bootstrap` is the default ergonomic path.

## Builder Choice

### `StoreBuilder.buildLocal`

Use this for local-only state such as the simple todo demo or the ecommerce cart.

Pipeline steps:

1. `StoreBuilder.make()` — start the pipeline
2. `StoreBuilder.withSchema({emptyState, reduce, makeStore})` — define the core schema
3. `StoreBuilder.withGuardTree(~guardTree)` — optional declarative validation
4. `StoreBuilder.withJson(~state_of_json, ~state_to_json, ~action_of_json, ~action_to_json)` — wire codecs
5. `StoreBuilder.withLocalPersistence(...)` — finalize with persistence config

Behavior:

- hydrates synchronously from SSR
- loads `confirmed_state` from IndexedDB after mount
- persists confirmed state back to IndexedDB when SSR wins or state changes
- broadcasts local edits to tabs sharing the store name and scope, without waiting for disk
- persists newer peer updates without broadcasting them again
- applies newer cached state without rewriting it, and ignores reads for a different scope
- does not create an action ledger

The local runtime is the right choice when reducer output is the source of truth and no websocket reconciliation is needed.

Example:

```reason
module StoreDef =
  (val StoreBuilder.buildLocal(
    StoreBuilder.make()
    |> StoreBuilder.withSchema({
         emptyState: {todos: [||], updated_at: 0.0},
         reduce: (~state, ~action) => state,
         makeStore: (~state: state, ~derive: option(Tilia.Core.deriver(store))=?, ()) => {
           state:
             StoreBuilder.current(
               ~derive?,
               ~client=state,
               ~server=() => state,
               (),
             ),
           total_count:
             StoreBuilder.derived(
               ~derive?,
               ~client=store => Array.length(store.state.todos),
               ~server=() => Array.length(state.todos),
               (),
             ),
         },
       })
    |> StoreBuilder.withJson(~state_of_json, ~state_to_json, ~action_of_json, ~action_to_json)
    |> StoreBuilder.withLocalPersistence(
         ~storeName="todo.simple",
         ~scopeKeyOfState=_state => "default",
         ~timestampOfState=state => state.updated_at,
         ~stateElementId=None,
         (),
       )
  ));

include (
  StoreDef:
    StoreBuilder.Runtime.Exports
      with type state := state
      and type action := action
      and type t := store
);

type t = store;
module Context = StoreDef.Context;
```

#### Store-scoped hooks

- `useStreaming()` returns reactive streaming state. This is `unit` for local stores.
  It is empty again once the connection is lost or the scope changes, because the
  server does not repeat stream events.
- `useConnectionStatus()` returns `{ready, idle, connection, pendingPersistence, pendingActions}`.
  The connection is `NotApplicable`, `WaitingForOpen`, or `Open`.
- `whenReady()` and `whenIdle()` reject on boot failure, including when called before boot starts.

**Queries.** `useQuery((module Query), params, ~skip=false, ())` returns
`{data, loading, error}` through the shared query cache. `useQueryResult` is an alias.
`useQueryStore` applies loaded rows to the store; `useIsQueryLoading` returns just the loading flag.

For conditional queries, use `~skip=true` or pass `None` to `useQueryOption`,
`useQueryResultOption`, `useQueryStoreOption`, or `useIsQueryLoadingOption`.
Skipping preserves hook order without deriving keys, registering SSR queries, or
subscribing. A skipped result is `{data: Loading, loading: false, error: None}`.

Standalone `UseQuery` and `Hooks.useQuery` calls need `UseQuery.initCache(~eventUrl, ~baseUrl)`
at client startup. Same-origin paths such as `eventUrl="/_events"` and `baseUrl=""` work.
Without transport, hydrated rows remain available but uncached queries return an error.

**Mutations.** `useMutation((module Mutation), ())` returns an async function;
`useMutationFn` is its compatibility alias. `useMutationResult` adds `loading` and
`error` to the handle. Both `dispatch(params)` and `mutate(params)` return
`Js.Promise.t(unit)`. Local mutations resolve after local dispatch; synced mutations
resolve after server acknowledgment. Both reject on validation failure or if the
store is unavailable. Custom mutation modules need only `type params`, `type action`,
and `let toAction: params => action`.

### `StoreBuilder.buildSynced`

Use this for realtime state such as `todo-multiplayer`, ecommerce inventory, or the LLM chat demo.

Additional pipeline steps (after `withJson`):

1. `StoreBuilder.withGuardTree(~guardTree)` — optional validation before sync wiring
2. `StoreBuilder.withSync(...)` — wire transport, patches, hooks, and optional streams. If the store has no streams, pass `~emptyStreamingState=()`.

Default behavior (`OfflineFirst`):

- hydrates synchronously from SSR
- reconciles the newer confirmed snapshot from IndexedDB after mount
- persists the confirmed snapshot into IndexedDB even when SSR wins
- queues optimistic actions in IndexedDB
- sends JSON mutation envelopes over the websocket
- retries with the same `actionId` until ack or retry exhaustion
- records server acknowledgments in the action ledger; snapshots and patches advance confirmed state
- rebuilds optimistic state from confirmed state plus remaining pending actions

The synced runtime is the right choice when actions are optimistic and the server can later confirm or patch them.

Example:

```reason
module StoreDef =
  (val StoreBuilder.buildSynced(
    StoreBuilder.make()
    |> StoreBuilder.withSchema({
         emptyState: {todos: [||], updated_at: 0.0},
         reduce,
         makeStore: (~state: state, ~derive: option(Tilia.Core.deriver(store))=?, ()) => {
           state,
           total_count:
             StoreBuilder.derived(
               ~derive?,
               ~client=store => Array.length(store.state.todos),
               ~server=() => Array.length(state.todos),
               (),
             ),
         },
       })
    |> StoreBuilder.withJson(~state_of_json, ~state_to_json, ~action_of_json, ~action_to_json)
    |> StoreBuilder.withSync(
         ~storeName="todo-multiplayer",
         ~scopeKeyOfState,
         ~timestampOfState,
         ~setTimestamp,
         ~decodePatch,
         ~updateOfPatch,
         ~transport={
           subscriptionOfState,
           encodeSubscription: RealtimeSubscription.encode,
           eventUrl: Constants.event_url,
           baseUrl: Constants.base_url,
         },
         ~emptyStreamingState=(),
         ~stateElementId=None,
         (),
       )
  ));

include (
  StoreDef:
    StoreBuilder.Runtime.Exports
      with type state := state
      and type action := action
      and type t := store
);

type t = store;
module Context = StoreDef.Context;
```

#### Share one connection within a session

Without an owner, each synced store still opens its own connection. To share
one WebSocket across stores and queries, create an owner **after** resolving
the signed-in identity and before mounting the providers:

```reason
module Owner = RealtimeClientMultiplexed.Owner;
let owner = Owner.make(~eventUrl="/_events", ~baseUrl="", ());
UseQuery.initCacheWithOwner(owner);
module Chat = (val StoreBuilder.buildSynced(~owner, chatInput));
module Items = (val StoreBuilder.buildCrud(~owner, itemsInput));
```

- Use the same `eventUrl` and `baseUrl` strings in the store transport and
  owner. The owner is identified by the object, not by those URLs. Do not
  combine it with `onMultiplexedHandle` or `UseQuery.setConnectionHandle`;
  those are adapters for isolated connections.
- Construction does no network I/O. Each mounted subscription borrows one
  lease. A query entry borrows on its first observer and releases on its
  last. For a separate cache use `QueryCache.initWithOwner(~owner, cache)`
  before subscribing, and `QueryCache.dispose(cache)` when finished. A synced
  store using `withQueries` must mount against a `UseQuery` cache with the
  same owner. Initialize that cache first. A late independent cache requests
  its own baseline; another observer of an existing entry shares that entry.
- Dispose each store on unmount. Changing resource scope or disposing one
  consumer does not close its peers. The last active release cancels probes,
  heartbeats and retries and closes the socket. A later mount can reuse the
  owner. On loss, automatic subscriptions reconnect together; private ones
  end and cannot be restarted by a sibling's reconnect.
- On logout or identity change, call `Owner.retire(owner)` **before**
  switching credentials. This is terminal: subscriptions end, pending calls
  settle and the old owner cannot reopen. Unmount the old providers, call
  `UseQuery.disposeCache()` and create fresh stores, cache and owner for the
  next login. An owner isolates transport, not browser storage. Offline-first
  stores must still use appropriate store names and scope keys for their
  IndexedDB ledgers and cross-tab broadcasts. Never reuse another user's
  ledger for a new identity.

#### API history: session streams

**Breaking change:** the public `RealtimeClient.Socket.openStream` API was
removed. For server-authoritative sessions use a private store binding on
`/_events` with a Dream participant. This is not a raw frame transport:
the server must support select, attach, snapshots and ordered commands.
See [River Room](../demos/poker/README.md#realtime-poker) for an example.

#### Private, online-only sessions

Use `buildSynced` with this optional argument to **`withSync`** when the server
alone can confirm a command and repeating it would be unsafe:

```reason
~policy=StoreOffline.Synced.PrivateOnline({
  onConfirmed: state => renderProjection(state),
  onDisconnect: code => offerReconnect(code),
}),
```

| Policy | Authority | Local storage and other tabs | On disconnect |
| --- | --- | --- | --- |
| `OfflineFirst` (default) | Confirmed base plus optimistic reducer | SSR, IndexedDB and BroadcastChannel | Resume subscriptions and retry pending actions with their original IDs |
| `PrivateOnline` | Only server snapshots and patches | Empty initial state, memory only, no cross-tab updates; serialization returns `"null"` | Reject pending commands; no automatic reconnect or replay |

The private policy is a single choice, not a cache toggle. It does not change
`buildLocal` or `buildCrud`. Give each private session its own store instance.
Keep the scope and subscription stable and non-secret. Never put credentials
in a channel, query key, URL or SSR payload. Use an explicit owner to share
with automatic subscriptions on different channels. A private ack deadline
ends only that subscription; it does not interrupt the other stores.
`onDisconnect` receives `1006` for local send failures and deadlines, not
an earlier socket's close code. The low-level `Multiplexed.subscribeChecked`
accepts `~recovery=Manual` or `Automatic`, `~onRegistered` (before `onOpen`)
and `~onCloseCode` for the subscription's own reason. Use
`Multiplexed.endSubscription(~code=1006, mux, handle)` for a logical end;
`unsubscribe` releases silently.

- Mount with `StoreDef.hydrateStore()`. A socket opening is not proof of
  authorization. Wait for `onConfirmed` before enabling commands. The server
  must return a viewer-specific snapshot on the selected channel.
- Use `StoreDef.dispatchForMutation(action)` to observe the outcome. Before
  the first matching snapshot or after disconnect this rejects without a
  send. Otherwise the client sends one `command` frame with `channel`,
  `sequence`, `actionId` and `action`. The server must understand this
  protocol; an ordinary mutation endpoint is not sufficient.
- Only a matching `ack` settles a command as accepted or rejected. A missing
  ack closes the session after the deadline; the effect may already have
  committed. Keep the last projection read-only, then dispose and start a
  new session to fetch current state. Never resend to find out.
- Call `StoreDef.dispose()` on unmount. It releases the subscription and
  rejects outstanding callers without invoking the recovery UI. These two
  methods are available on the returned synced module, not the narrower
  `Runtime.Exports` interface.

#### Attaching a private binding

If the server requires admission, pass `~session` to **buildSynced**, not
`withSync`. It requires the `PrivateOnline` policy above. Omitting it keeps
the original select-only protocol.

```reason
/* StoreBuilder.session = StoreOffline.Synced.session */
type session = {
  attach: unit => StoreJson.json,
  onCredential: option(StoreJson.json) => unit,
  onEnded: string => unit,
};

let session: StoreBuilder.session = {
  attach: () => makeAdmissionPayload(),
  onCredential: updateTabCredential,
  onEnded: showEndReason,
};
/* privateInput is the withSync pipeline with ~policy=PrivateOnline(...).
   Its transport selects a fresh channel for this attempt. */
module Seat = (val StoreBuilder.buildSynced(~owner, ~session, privateInput));
let view = Seat.hydrateStore();
```

- Generate a new channel (`namespace.` plus a lowercase UUID without hyphens)
  and build a **new module** for every attempt. Mount once; call
  `Seat.dispose()` on teardown. The owner is optional and can outlive the binding.
- The client sends `select` then one `attach` with the opaque payload. No
  queue, retry or automatic reattachment. The first accepted full snapshot
  enables commands and custom events. A gap requests another select only.
- Every snapshot needs a nonnegative safe integer `lastProcessed` on its
  envelope. The next command uses one more than the highest sent or reported
  position, including business rejections. A missing or invalid position
  terminates the binding as a transport failure.
- Only `payload` is decoded into state. If present, `payload.revision` must
  not go backwards; equal revisions can update the view. Before testing the
  view, the client calls `onCredential` for an envelope credential: `Some(json)`
  replaces, `None` (JSON null) clears, absence does nothing. This also applies
  to a stale snapshot immediately before `replaced`. Keep credentials local
  to the tab and out of store actions, state, URLs and logs.
- `onEnded` runs once with the scoped server error, `"transport"` on loss,
  `"timeout"` for a missing ack or no accepted view within 15 seconds of
  attach (even with pongs), or `"disposed"` on explicit disposal. `revoked`
  and `left` clear the credential before notification. Outstanding commands
  reject as unknown. Disposing during settlement cannot replace the original
  reason. A server terminal releases the binding locally without a reply;
  local disposal and deadlines send an unsubscribe. Sibling subscriptions
  are unaffected by a logical end.

### `StoreBuilder.buildCrud`

For stores using standard CRUD patches, use `buildCrud` which pre-wires the patch decoding:

```reason
module StoreDef =
  (val StoreBuilder.buildCrud(
    StoreBuilder.make()
    |> StoreBuilder.withSchema({
         emptyState,
         reduce,
         makeStore,
       })
    |> StoreBuilder.withJson(~state_of_json, ~state_to_json, ~action_of_json, ~action_to_json)
    |> StoreBuilder.withSyncCrud(
         ~storeName="todo.crud",
         ~scopeKeyOfState,
         ~timestampOfState,
         ~setTimestamp,
         ~transport={
           subscriptionOfState,
           encodeSubscription: RealtimeSubscription.encode,
           eventUrl: Constants.event_url,
           baseUrl: Constants.base_url,
         },
         ~table=RealtimeSchema.table_name("todos"),
         ~decodeRow=TodoItem.of_json,
         ~getId=(item: TodoItem.t) => item.id,
         ~getItems=(state: state) => state.todos,
         ~setItems=(state: state, todos) => {...state, todos},
         ~stateElementId=None,
         (),
       )
  ));
```

Pipeline steps:

1. `StoreBuilder.make()`
2. `StoreBuilder.withSchema({emptyState, reduce, makeStore})`
3. `StoreBuilder.withGuardTree(~guardTree)` *(optional)*
4. `StoreBuilder.withJson(...)`
5. `StoreBuilder.withSyncCrud(...)`

Use this when patch payloads correspond to ordinary table row upserts/deletes and you want the package to derive the patch decoder for you.

### Unsent actions of other scopes

`scopeKeyOfState` says which part of the data a state holds, for example one list of many. An action belongs to the scope of the state that follows it, and it is sent when that scope has a connection. If the page moves to another scope before that, the action waits until the first one is opened again.

Pass `~identityOfState` to `withSync` or `withSyncCrud` to send it from whichever scope is open next:

```reason
~scopeKeyOfState=(state: state) => state.user_id ++ ":" ++ state.list_id,
~identityOfState=(state: state) => Some(state.user_id),
```

The store then also subscribes to the other scope, on the same connection, until its actions are settled. Actions are sent in the order in which they were dispatched, also across scopes. Newer ones go first only if the browser cannot read what it has saved within five seconds. A store with the `PrivateOnline` policy keeps no unsent actions, so `~identityOfState` changes nothing there.

- **Return the same identity only for the same person**, and `None` while nobody is known. The store asks for it whenever a connection opens, and never sends what another identity has left in another scope.
- **Keep the identity in the scope key as well**, as in the example. The open scope goes by its key alone: whoever opens it sees what is saved there, and sends what is unsent there.
- **Actions without an identity** go out when their scope is opened, as before. They were left while nobody was known, or before the store had `~identityOfState`.
- **The server still decides.** If it refuses the other scope, the action stays in the browser for a later connection. The edge transport refuses by closing the connection. If that happens three times in a row over the same subscription, the store leaves it out until a connection opens at least five minutes later.
- **The page shows their effect only once the server has applied them.** Until then it knows only the optimistic state of the open scope.
- **The page hears only of failures.** `ActionFailed` and `onActionError` report an action that the server rejects. The promise of the dispatch was already rejected when the scope changed.

## Guard Trees (Validation)

StoreBuilder supports declarative guard trees that can be shared between client and server. A guard tree branches on state predicates and decides whether an action is allowed or denied before `reduce` runs.

```reason
let guardTree =
  StoreBuilder.GuardTree.whenTrue(
    ~condition=(state: state) =>
      switch (state.current_thread_id) {
      | Some(_) => true
      | None => false
      },
    ~then_=StoreBuilder.GuardTree.acceptAll,
    ~else_=
      StoreBuilder.GuardTree.denyIf(
        ~predicate=(action: action) =>
          switch (action) {
          | SendPrompt(_) | DeleteThread(_) | SelectThread(_) => true
          | _ => false
          },
        ~reason="No active thread",
        (),
      ),
    (),
  );
```

Wire it into the pipeline with `withGuardTree`:

```reason
StoreBuilder.make()
|> StoreBuilder.withSchema({...})
|> StoreBuilder.withGuardTree(~guardTree)
|> StoreBuilder.withJson(...)
```

Guard trees are evaluated before `reduce` on the client, and can also be evaluated on the server inside `handle_mutation` (or via the realtime middleware `validate_mutation` hook) to reject invalid actions with an error ack.

## IndexedDB Layout

Each runtime store uses one IndexedDB database per `storeName`.

Object stores:

- `confirmed_state`
  - key: `scopeKey`
  - value: `{scopeKey, value, timestamp}`
- `actions`
  - synced runtimes only
  - key: `id`
  - value: `{id, scopeKey, action, status, enqueuedAt, retryCount, error}`

`scopeKey` should be:

- `"default"` for global stores
- a route or subscription identity for scoped stores, such as a todo list id or premise id

## Hydration and Reconcile

All runtimes follow the same startup model:

1. server renders the initial state into the document
2. client calls `hydrateStore()` synchronously
3. runtime mounts a captured `StoreSource`
4. runtime reads IndexedDB in the background
5. runtime chooses the newer confirmed state by `timestampOfState`
6. runtime applies any additional behavior:
   - local-only: publish newer confirmed state across tabs
   - synced: replay pending actions on top of confirmed state

This means SSR stays server-first and there is no promise-gated boot path.

## Dispatch Model

### Local-only runtime

- `dispatch(action)` reduces immediately
- the resulting state is the new confirmed state
- the confirmed state is written to IndexedDB
- a broadcast message is sent to sibling tabs for the same store

### Synced runtime (default offline-first policy)

- `dispatch(action)` reduces optimistically
- the typed action is serialized and stored in the IndexedDB action ledger
- the runtime sends `{type: "mutation", channel, actionId, action}` over the websocket
- server responds with `{type: "ack", channel, actionId, status, error?}`
- successful acks mark the action as acknowledged without applying the reducer a second time
- snapshots and patches advance confirmed state from server-delivered data
- optimistic state is rebuilt from confirmed state plus remaining pending actions

The store generates one UUIDv7 `actionId` per dispatch. Retries keep that
UUID, even for identical payloads sent after a reconnect. A new dispatch
gets a new ID. Low-level callers must supply a valid hyphenated UUID
(version 1–8, RFC 9562 variant). A malformed key fails locally instead of
being queued or replaced. Private commands send `sequence` separately.

The client matches the UUID case-insensitively and checks the channel.
Only the subscription that sent the write receives the first matching
`ok` or `error`, even when sibling listeners share its channel. Disposal
and disconnect release the pending route. Use `Multiplexed.sendMutation`
with the originating subscription for low-level writes on a shared handle;
the legacy `sendAction` cannot pick between multiple subscriptions.

The offline-first runtime owns retry scheduling; the socket does not queue
a second copy. On reconnect it reconciles pending writes with the scoped
IndexedDB ledger. If a peer tab already settled a row, the original caller
gets that result without reopening the row. If both tabs send concurrently,
the server still needs an execution guard. `PrivateOnline` never takes this
path: a lost reply leaves an unknown outcome and requires a fresh snapshot.

A server acknowledgment settles the mutation even if recording its status locally fails.
Storage is best effort: a failed write is logged and a queued action may not survive
reload. When switching scopes, pending callers from the previous scope reject with
`Store scope changed; mutation outcome unknown`. This does not cancel a server
operation. Durable rows remain available for reconciliation or retry with the same ID
when the scope is reopened.

## Inbound events

`RealtimeClient` filters `patch` and `custom` frames **before** notifying
store reducers, streaming handlers, event listeners or query invalidators.
Each live subscription remembers the last **1,024 distinct event UUIDs**
in insertion order, not the payloads. Comparison ignores UUID case.
Duplicates do not refresh an entry. Two listeners sharing a channel each
receive the event once. The window survives a transport reconnect, not
unsubscribe, scope replacement, disposal or page reload. Dispose old
handles when changing identities.

```json
{"type":"custom","channel":"room","eventId":"550e8400-e29b-41d4-a716-446655440000","payload":"chunk"}
```

An absent `eventId` preserves legacy delivery, including repeats. A
present but invalid ID is not a legacy event: the client skips that
frame, not the remainder of the batch. Acks keep their write routing.
Snapshots, heartbeats, media and errors never spend event IDs. IDs do
not guarantee delivery: unversioned changes can be lost, and a repeat
after eviction may be delivered again. Refresh from authoritative state
to recover; a snapshot cannot replay ephemeral custom events.

With [contiguous patch revisions](reason-realtime.dream-middleware.md#producing-patches-and-custom-events),
a snapshot provides the baseline. The client ignores stale revisions.
A gap or a patch before that baseline requests a full snapshot with
`select` and `updatedAt: 0` on the same connection. Until a snapshot
covers the highest skipped revision, it withholds versioned patches and
blocks private commands; the normal heartbeat retries the read. No
mutation is replayed to repair a gap.

## Realtime Patch Helpers

Use `StoreCrud` for standard table-backed patch handling.

```reason
type patch = StoreCrud.patch(MyRow.t);

let decodePatch =
  StorePatch.compose([|
    StoreCrud.decodePatch(
      ~table=RealtimeSchema.table_name("items"),
      ~decodeRow=MyRow.of_json,
      (),
    ),
  |]);

let updateOfPatch =
  StoreCrud.updateOfPatch(
    ~getId=(item: MyRow.t) => item.id,
    ~getItems=(state: state) => state.items,
    ~setItems=(state: state, items) => {...state, items},
  );
```

## React Usage

Prefer `StoreBuilder.Bootstrap` in entrypoints:

```reason
let {store, element} =
  StoreBuilder.Bootstrap.withHydratedProvider(
    ~hydrateStore=StoreDef.hydrateStore,
    ~provider=StoreDef.Context.Provider,
    ~children=<App />,
  );
```

Use `StoreDef.Context.useStore()` inside components.

## Troubleshooting

### Hydration mismatch

- keep `StoreBuilder.current` client and server branches compatible
- avoid non-deterministic values during SSR
- make sure `timestampOfState` comes from state, not a fresh `Date.now()` during render

### IndexedDB does not win when expected

- verify `timestampOfState` is monotonic for the store
- verify `scopeKeyOfState` matches the intended route or subscription identity
- check browser devtools for the `confirmed_state` record under the store’s database name

### Synced actions replay incorrectly

- ensure `action_of_json` and `action_to_json` are symmetric
- prefer explicit state-setting actions over toggles so retries stay idempotent
- confirm the server sends `ack`, `patch`, and `snapshot` JSON frames with the expected shape

## Demo References

- local-only runtime: `demos/todo/ui/src/TodoStore.re`
- local-only runtime with IndexedDB cart persistence: `demos/ecommerce/ui/src/CartStore.re`
- synced runtime with CRUD patches: `demos/todo-multiplayer/ui/src/TodoStore.re`
- synced runtime with projected values: `demos/ecommerce/ui/src/Store.re`
