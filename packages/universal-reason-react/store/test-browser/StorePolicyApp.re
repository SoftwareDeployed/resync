/* Mounted in Chromium on the test server's origin. Playwright handles the
   other end of /_events; storage, timers and the real client run here. */
open Js.Promise;
open Melange_json.Primitives;

let (let*) = (promise, f) => then_(f, promise);
[@mel.scope "indexedDB"] external databases: unit => Js.Promise.t(array(Js.t({. name: string}))) = "databases";
type element;
[@mel.scope "document"] external body: element = "body";
[@mel.set] external setText: (element, string) => unit = "textContent";
[@mel.send] external setAttribute: (element, string, string) => unit = "setAttribute";
let report = (element, outcome) => {
  setText(element, outcome);
  setAttribute(element, "data-policy-result", "done");
};

type view = {value: string};
[@mel.scope "location"] external mode: string = "hash";
let privateName = "test.private";
let offlineName = "test.offline";
let scope = "seat";
let closes = ref(0);

let make = (~name, ~policy=?, ~owner=?, ~session=?, ~decode=string_of_json, ~hooks=?, ~channel, ~applyQueryResult=?,
            ~scopeOf=_ => scope, ~encode=string_to_json, ()) =>
  StoreBuilder.buildSynced(
    ~owner?, ~session?,
    StoreBuilder.make()
    |> StoreBuilder.withSchema({
         emptyState: "empty",
         reduce: (~state as _, ~action) => action,
         makeStore: (~state, ~derive as _=?, ()) => {value: state},
       })
    |> StoreBuilder.withJson(
         ~state_of_json=decode,
         ~state_to_json=string_to_json,
         ~action_of_json=string_of_json,
         ~action_to_json=encode,
       )
    |> (builder => switch (applyQueryResult) {
        | None => builder
        | Some(applyQueryResult) => StoreBuilder.withQueries(~applyQueryResult, builder)
        })
    |> StoreBuilder.withSync(
         ~policy?, ~hooks?,
         ~storeName=name,
         ~scopeKeyOfState=scopeOf,
         ~timestampOfState=_ => 0.,
         ~setTimestamp=(~state, ~timestamp as _) => state,
         ~transport={
           subscriptionOfState: state => Some(scopeOf(state) == scope ? channel : scopeOf(state)),
           encodeSubscription: value => value,
           eventUrl: "/_events",
           baseUrl: "",
         },
         ~decodePatch=_ => Option.map(_ => (), owner),
         ~updateOfPatch=(_, state) => state ++ ":patched",
         ~streams=(None: option(StoreRuntimeTypes.streamsConfig(unit, unit, unit))),
         ~emptyStreamingState=(),
         (),
       )
  );

[@mel.scope "JSON"] external eventJson: StoreEvents.store_event(string) => string = "stringify";
[@mel.send] external contains: (string, string) => bool = "includes";

let expectUnknown = promise =>
  promise |> then_(_ => resolve(false)) |> catch(error =>
    resolve(switch (Js.Exn.anyToExnInternal(error)) {
    | Failure(reason) => reason == "Session ended; command outcome unknown"
    | _ => false
    })
  );

let expectRejection = promise =>
  promise |> then_(_ => resolve(false)) |> catch(_ => resolve(true));

let privateMount = (~dispose) => {
  let (snapshot, confirm) = {
    let callback = ref(_ => ());
    let promise = Js.Promise.make((~resolve, ~reject as _) =>
      callback := value => resolve(. value)
    );
    (promise, value => (callback^)(value));
  };
  module Session = (val make(
    ~name=privateName, ~channel="private",
    ~policy=StoreOffline.Synced.PrivateOnline({onConfirmed: confirm, onDisconnect: _ => incr(closes)}), (),
  ));
  let view = Session.hydrateStore();
  let* premature = expectRejection(Session.dispatchForMutation("premature"));
  let* initial = snapshot;
  let pending = expectRejection(Session.dispatchForMutation(dispose ? "dispose" : "timeout"));
  /* Intentionally delay the first read until after the response. Tilia
     binds a source lazily; a fast snapshot must not be lost. */
  let unchanged = view.value == initial && initial == "confirmed";
  if (dispose) {Session.dispose()};
  let* rejected = pending;
  let settled = Session.status().pendingActions == 0 && Session.status().pendingPersistence == 0;
  let* closed = expectRejection(Session.dispatchForMutation("closed"));
  Session.dispose();
  resolve(
    if (!premature) {Some("Command accepted before snapshot")}
    else if (!unchanged) {Some("Expected confirmed state on first read")}
    else if (!rejected || !settled) {Some("Pending command did not settle as unknown")}
    else if (!closed) {Some("Command accepted after close")}
    else if (Session.serializeSnapshot(initial) != "null") {Some("Snapshot serialized")}
    else {None}
  );
};

/* A pending action from a previous page load still replays under the
   default policy. This is a positive control for both the wire and IDB. */
let replay = () => {
  let record = StoreActionLedger.make(
    ~scopeKey=scope, ~id="550E8400-E29B-41D4-A716-446655440000",
    ~action=string_to_json("add todo"), (),
  );
  let* () = StoreActionLedger.put(~storeName=offlineName, record);
  module Todos = (val make(~name=offlineName, ~channel="todos", ()));
  let chunks = ref(0);
  let acked = Js.Promise.make((~resolve, ~reject as _) => {
    let _ = Todos.Events.listen(event => switch (event) {
    | CustomEvent(data) when string_of_json(data) == "chunk" => incr(chunks)
    | ActionAcked({actionId, _}) when actionId == record.id => resolve(. actionId)
    | _ => ()
    });
    ();
  });
  let _ = Todos.hydrateStore();
  let* id = acked;
  /* A late write of a stale pending copy must not reopen a completed row. */
  let* () = StoreActionLedger.put(~storeName=offlineName, record);
  let* persisted = StoreActionLedger.get(~storeName=offlineName, ~id, ());
  let* () = Todos.dispatchForMutation("repeat");
  let* () = Todos.dispatchForMutation("repeat");
  Todos.dispose();
  resolve(chunks^ == 2 && switch (persisted) {
  | Some(row: StoreActionLedger.t) => row.status == StoreActionLedger.statusToString(Acked)
  | None => false
  });
};

/* One tab loses its reply. Its peer picks up the syncing row from the
   shared ledger; when the first tab reconnects it observes the result. */
let handoff = (~sender, ~prune=false, ()) => {
  module Store = (val make(~name="test.handoff", ~channel="list:todos", ()));
  let count = ref(0);
  let acked = Js.Promise.make((~resolve, ~reject as _) => {
    let _ = Store.Events.listen(event => switch (event) {
    | CustomEvent(_) => setAttribute(body, "data-write-sent", "yes")
    | ActionAcked({actionId, _}) =>
      incr(count);
      resolve(. actionId);
    | _ => ()
    });
    ();
  });
  let _ = Store.hydrateStore();
  let* () = Store.whenReady();
  let* () = sender ? Store.dispatchForMutation("handoff") : resolve();
  let* id = acked;
  let* row = StoreActionLedger.get(~storeName="test.handoff", ~id, ());
  let settled = switch (row) {
  | Some(row: StoreActionLedger.t) => row.status == "acked" && count^ == 1 && !(sender && prune)
  | None => sender && prune && count^ == 1
  };
  /* Simulate a covering confirmation pruning the peer's ack before reconnect. */
  let* () = if (!sender && prune && settled) {
    StoreActionLedger.deleteByIds(~storeName="test.handoff", ~ids=[|id|], ());
  } else {
    resolve();
  };
  Store.dispose();
  report(body, settled ? id : "Unsettled handoff");
  resolve();
};

let run = () => {
  let peer = BroadcastChannel.make("resync.store." ++ privateName);
  let leaked = ref(false);
  BroadcastChannel.setOnmessage(peer, _ => leaked := true);
  let* timedOut = privateMount(~dispose=false);
  let* disposed = privateMount(~dispose=true);
  let* replayed = replay();
  let* dbs = databases();
  let exists = name => dbs->Js.Array.some(~f=db => db##name == name);
  BroadcastChannel.close(peer);
  report(body,
    switch (timedOut, disposed) {
    | (Some(reason), _) => "Timeout: " ++ reason
    | (_, Some(reason)) => "Dispose: " ++ reason
    | _ when closes^ != 1 => "Unexpected disconnect count: " ++ string_of_int(closes^)
    | _ when leaked^ || exists(privateName) => "Private storage leaked"
    | _ when !replayed || !exists(offlineName) => "Offline replay failed"
    | _ => "Policy checks passed"
    }
  );
  resolve();
};

module Mixed = {
  open StoreOwnerTest;
  let query = cache => QueryCache.subscribe(~t=cache, ~key="history", ~channel="history", ());
  let policy = (confirmed, ended) => StoreOffline.Synced.PrivateOnline({
    onConfirmed: value => confirmed := value,
    onDisconnect: _ => incr(ended),
  });
  let snapshot = {|{"type":"snapshot","channel":"private","payload":"confirmed"}|};
  let history = {|{"type":"snapshot","channel":"history","payload":["row"]}|};
  let batch = messages => {|{"type":"batch","messages":[|} ++ String.concat(",", messages) ++ "]}";
  let reply = (channel, actionId, status) =>
    {|{"type":"ack","channel":"|} ++ channel ++ {|","actionId":"|}
    ++ String.uppercase_ascii(actionId) ++ {|","status":"|} ++ status ++ {|"}|};
  let idOf = (stats, id, kind, n) =>
    Option.get(field(frames(stats, id, kind)[n].frame, "actionId"));

  let visibility = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let session = owner();
    let mux = Owner.borrow(session);
    let closes = ref(0);
    let _ = subscribe(~channel="visibility", ~recovery=Manual, ~onClose=() => incr(closes), mux);
    let* _ = wait("visibility mount", s => selects(s, id) == [|"visibility"|]);
    mux.owner.connectionState.last_pong = 0.;
    let* () = send(~frame={|{"type":"pong"}|}, id);
    let* _ = wait("decoded pong", _ => mux.owner.connectionState.last_pong > 0.);
    wake(event("pageshow"));
    check(closes^ == 0, "valid pong ignored");
    mux.owner.connectionState.last_pong = 0.;
    /* waitForSelector waits for a visible box; an empty body is zero-height. */
    setText(body, "Ready for visibilitychange");
    setAttribute(body, "data-ready", "yes");
    let* _ = wait(~ms=3000., "visibility wake", _ => closes^ == 1);
    Owner.retire(session);
    let* _ = wait("visibility release", s => s.active == 0);
    resolve();
  };

  let review = () => {
    let failures = ref([]);
    let expect = (ok, label) => if (!ok) {failures := [label, ...failures^]};
    let* before = stats();
    let id = before.upgrades + 1;
    let session = owner();
    let mux = Owner.borrow(session);
    let first = ref(0);
    let _ = subscribe(~channel="first", ~onClose=() => incr(first), mux);
    let* _ = wait("review first", s => selects(s, id) == [|"first"|]);
    Socket.disconnected(mux.owner, 4000);
    let late = ref(0);
    module Late = (val make(~owner=session, ~channel="late", ~name="late",
      ~policy=policy(ref(""), late), ()));
    let _ = Late.hydrateStore();
    Owner.retire(session);
    expect(late^ == 1 && first^ == 1 && idle(mux), "backoff retirement");
    let nested = owner();
    let nestedMux = Owner.borrow(nested);
    let notification = ref(0);
    let _ = subscribe(~channel="early", ~onClose=() => {
      incr(notification);
      Owner.retire(nested);
    }, nestedMux);
    let _ = subscribe(~channel="later", ~onClose=() => incr(notification), nestedMux);
    Mux.disconnect(nestedMux);
    expect(notification^ == 2 && idle(nestedMux), "reentrant retirement");

    let isolated = Mux.make(~eventUrl="/_events", ~baseUrl="");
    let isolatedHandle = subscribe(~channel="isolated", isolated);
    let* _ = wait("isolated open", s => selects(s, id + 1) == [|"isolated"|]);
    Mux.setManual(isolated);
    let action = string_to_json("change");
    let mutation = Mux.sendMutation(~subscription=isolatedHandle, ~actionId=UUID.make(), ~action, isolated);
    let command = Mux.sendCommand(~subscription=isolatedHandle, ~actionId=UUID.make(), ~action,
      ~sequence=1, isolated);
    Mux.disconnect(isolated);
    expect(!mutation && command && idle(isolated), "late setManual");
    Mux.dispose(isolated);

    let shared = owner();
    let other = owner();
    UseQuery.initCacheWithOwner(shared);
    let a = UseQuery.getQueryCache();
    let merged = ref(0);
    let applyQueryResult = (~state, ~channel as _, ~rows as _) => {incr(merged); state};
    module Wrong = (val make(~name="wrong", ~owner=other, ~channel="wrong", ~applyQueryResult, ()));
    expect(rejected(Wrong.hydrateStore), "query owner mismatch");
    Wrong.dispose();
    Owner.retire(other);
    let* now = stats();
    let id = now.upgrades + 1;
    let rejectedView = ref(false);
    let mux = Owner.borrow(shared);
    let rejecting = Mux.subscribeChecked(~channel="history",
      ~onPatch=(~payload as _, ~timestamp as _) => false,
      ~onSnapshot=_ => {rejectedView := true; false;}, ~onAck=(_, _, _) => (), mux);
    let* _ = wait("baseline select", s => selects(s, id) == [|"history"|]);
    let* () = send(~frame=history, id);
    let* _ = wait("rejected baseline", _ => rejectedView^);
    let (_, release) = query(a);
    let* _ = wait("fresh select after rejection", s => selects(s, id) == [|"history", "history"|]);
    Mux.unsubscribe(mux, rejecting);
    let* () = send(~frame=history, id);
    let loaded = t => QueryCache.getResult(~t, ~key="history") == Some(Loaded([|string_to_json("row")|]));
    let* _ = wait("first baseline", _ => loaded(a));
    let b = QueryCache.make();
    QueryCache.initWithOwner(~owner=shared, b);
    let (_, releaseB) = query(b);
    let (_, releaseB2) = query(b);
    let* () = sleep(100);
    let* seen = stats();
    expect(selects(seen, id) == [|"history", "history", "history"|], "late independent baseline");
    let* () = send(~frame=history, id);
    let* _ = wait("second baseline", _ => loaded(b));
    releaseB();
    releaseB2();
    QueryCache.dispose(b);
    module Right = (val make(~name="right", ~owner=shared, ~channel="right", ~applyQueryResult, ()));
    let _ = Right.hydrateStore();
    let* () = send(~frame=history, id);
    let* _ = wait("same-owner listener", _ => merged^ == 1);
    Right.dispose();
    expect(QueryCache.InternalForTests.loadedResultListenerCount(~t=a) == 0, "query listener leaked");
    let transport = Owner.borrow(shared);
    let ended = ref(0);
    let manual = subscribe(~channel="logical", ~recovery=Manual, ~onClose=() => incr(ended), transport);
    Mux.endSubscription(transport, manual);
    Mux.endSubscription(transport, manual);
    expect(ended^ == 1 && !idle(transport), "logical end");
    expect(Js.Dict.keys(transport.owner.subscriptions) == [|"history"|], "released channel retained");
    Socket.disconnected(transport.owner, 4000);
    let* _ = wait("reopen after code 4000", s => selects(s, id + 1) == [|"history"|]);
    let confirmed = ref("");
    let code = ref(0);
    let privatePolicy = StoreOffline.Synced.PrivateOnline({
      onConfirmed: value => confirmed := value,
      onDisconnect: value => code := value,
    });
    module Broken = (val make(~name="broken", ~owner=shared, ~channel="private", ~policy=privatePolicy, ()));
    let _ = Broken.hydrateStore();
    let* () = send(~frame=snapshot, id + 1);
    let* _ = wait("send failure ready", _ => confirmed^ != "");
    /* Force a real send failure: encoder errors now reject without ending the binding. */
    let websocket = transport.owner.websocket;
    let pending = Fun.protect(~finally=() => transport.owner.websocket = websocket, () => {
      transport.owner.websocket = None;
      Broken.dispatchForMutation("fail");
    });
    let* failed = expectRejection(pending);
    expect(failed && code^ == 1006 && Mux.closeCode(transport) == 4000, "logical close reason");
    Broken.dispose();
    confirmed := "";
    code := 0;
    module Terminal = (val make(~name="terminal", ~owner=shared, ~channel="private", ~policy=privatePolicy, ()));
    let _ = Terminal.hydrateStore();
    let* () = send(~frame=snapshot, id + 1);
    let* _ = wait("terminal ready", _ => confirmed^ != "");
    let pending = expectRejection(Terminal.dispatchForMutation("unknown"));
    let* () = send(~frame={|{"type":"error","channel":"private","message":"idle"}|}, id + 1);
    let* unknown = pending;
    expect(unknown && code^ == 1006 && !idle(transport), "scoped error");
    Terminal.dispose();
    release();
    UseQuery.disposeCache();
    Owner.retire(shared);
    let* _ = wait("review cleanup", s => s.active == 0);
    check(failures^ == [], String.concat(", ", failures^));
    resolve();
  };

  let sessionReview = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let shared = owner();
    let ends = ref([||]);
    let cleared = ref(0);
    let credential = ref(None);
    let onEnd = ref(() => ());
    let session: StoreBuilder.session = {
      attach: () => string_to_json("admit"),
      onCredential: value => {
        credential := Option.map(string_of_json, value);
        if (value == None) {incr(cleared)};
      },
      onEnded: reason => {
        ends := (ends^)->Js.Array.concat(~other=[|reason|]);
        (onEnd^)();
      },
    };
    let binding = (~hooks=?, channel) => make(~owner=shared, ~channel, ~name=channel,
      ~scopeOf=value => value == "foreign" ? "other" : scope,
      ~hooks?, ~session, ~policy=policy(ref(""), ref(0)), ());
    let view = (channel, position) =>
      {|{"type":"snapshot","channel":"|} ++ channel ++ {|","payload":"ready"|} ++ position ++ "}";
    let ready = channel => view(channel, {|,"lastProcessed":0|});
    let terminal = (channel, reason) =>
      {|{"type":"error","channel":"|} ++ channel ++ {|","message":"|} ++ reason ++ {|"}|};
    module Cold = (val binding("cold"));
    let cold = Cold.hydrateStore();
    let* opened = wait("cold attach", s => Array.length(frames(s, id, "attach")) == 1);
    let writes = s => s.frames->Js.Array.filter(~f=f =>
      f.id == id && field(f.frame, "type") != Some("ping"));
    let first = writes(opened);
    check(Array.length(first) == 2 && field(first[0].frame, "subscription") == Some("cold")
      && field(first[1].frame, "channel") == Some("cold"), "cold select then attach");
    let* () = send(~frame=ready("cold"), id);
    let* _ = wait("cold view", _ => cold.value == "ready");
    let cache = QueryCache.make();
    QueryCache.initWithOwner(~owner=shared, cache);
    let (_, release) = query(cache);
    let pending = expectUnknown(Cold.dispatchForMutation("lost"));
    let* sent = wait("cold write", s => Array.length(frames(s, id, "command")) == 1);
    let _ = Cold.subscribeStatus(status =>
      if (status.pendingActions == 0) {Cold.dispose()}
    );
    let* () = send(~frame=batch([terminal("cold", "revoked"), history]), id);
    let* unknown = pending;
    let* _ = wait("terminal barrier", _ => QueryCache.getResult(~t=cache, ~key="history")
      == Some(Loaded([|string_to_json("row")|])));
    let* () = sleep(100);
    let* after = stats();
    check(unknown && ends^ == [|"revoked"|] && cleared^ == 1
      && Cold.status().connection == NotApplicable, "reentrant status disposal lost revocation");
    check(sent.frames == after.frames, "frame after server terminal");

    let hooks = StoreBuilder.Sync.hooks(~onOpen=(~dispatch as _) => failwith("open hook"), ());
    module Plain = (val make(~owner=shared, ~name="plain", ~channel="plain", ~hooks, ()));
    let _ = Plain.hydrateStore();
    let* failedBoot = expectRejection(Plain.whenReady());
    let* _ = wait("throwing non-session hot open released subscription", s =>
      frames(s, id, "unsubscribe")->Js.Array.some(~f=f => field(f.frame, "channel") == Some("plain")));
    check(failedBoot && !Plain.status().ready, "throwing non-session hot open reported ready");
    Plain.dispose();

    module Hot = (val binding(~hooks, "hot"));
    let hot = Hot.hydrateStore();
    let* () = Hot.whenReady();
    check(Hot.status().ready, "throwing hot open left boot pending");
    let* () = send(~frame={|{"type":"snapshot","channel":"hot","lastProcessed":0,"credential":"scope-secret","payload":"foreign"}|}, id);
    let* _ = wait("credential on store-rejected scope", _ => credential^ == Some("scope-secret"));
    check(hot.value == "empty", "foreign scope view accepted");
    let* () = send(~frame=ready("hot"), id);
    let* _ = wait("throwing hot open retained binding", _ => hot.value == "ready");
    let a = expectUnknown(Hot.dispatchForMutation("first"));
    let b = expectUnknown(Hot.dispatchForMutation("second"));
    let* _ = wait("multiple pending", s => Array.length(frames(s, id, "command")) == 3);
    let _ = Hot.subscribeStatus(_ => failwith("status listener"));
    onEnd := Hot.dispose;
    let* () = send(~frame=terminal("hot", "left"), id);
    let* _ = wait("throwing status could not interrupt ending", _ => Array.length(ends^) == 2);
    onEnd := () => ();
    let* a = a;
    let* b = b;
    check(a && b && Hot.status().pendingActions == 0 && ends^ == [|"revoked", "left"|]
      && cleared^ == 2, "incomplete terminal cleanup");

    let invalid = (channel, position) => {
      module Invalid = (val binding(channel));
      let state = Invalid.hydrateStore();
      let count = Array.length(ends^);
      let* () = send(~frame=ready(channel), id);
      let* _ = wait("valid initial position", _ => state.value == "ready");
      let* () = send(~frame=view(channel, position), id);
      let* _ = wait("invalid later position " ++ channel, _ => Array.length(ends^) > count);
      let* refused = expectRejection(Invalid.dispatchForMutation("late"));
      check(refused && (ends^)[count] == "transport", "invalid position accepted");
      Invalid.dispose();
      resolve();
    };
    let* () = invalid("missing", "");
    let* () = invalid("negative", {|,"lastProcessed":-1|});
    let* () = invalid("fraction", {|,"lastProcessed":0.5|});
    let* () = invalid("overflow", {|,"lastProcessed":9007199254740992|});

    module Local = (val binding("local"));
    let local = Local.hydrateStore();
    let* () = send(~frame=ready("local"), id);
    let* _ = wait("local ready", _ => local.value == "ready");
    let disposed = expectUnknown(Local.dispatchForMutation("pending"));
    let _ = Local.subscribeStatus(_ => failwith("disposal listener"));
    Local.dispose();
    let* disposed = disposed;
    let* _ = wait("local detach", s => frames(s, id, "unsubscribe")->Js.Array.some(~f=f =>
      field(f.frame, "channel") == Some("local")));
    check(disposed && Local.status().pendingActions == 0 && (ends^)[6] == "disposed",
      "local disposal outcome");

    module Loss = (val binding("loss"));
    let loss = Loss.hydrateStore();
    let* () = send(~frame=ready("loss"), id);
    let* _ = wait("loss ready", _ => loss.value == "ready");
    let dropped = expectUnknown(Loss.dispatchForMutation("pending"));
    module Last = (val binding("last"));
    let _ = Last.hydrateStore();
    let* _ = wait("last attached", s => Array.length(frames(s, id, "attach")) == 9);
    let* () = send(~frame=terminal("last", "idle"), id);
    let* () = send(id);
    let* dropped = dropped;
    let* resumed = wait("terminal then socket close", s => selects(s, id + 1) == [|"history"|]);
    check(Array.length(frames(resumed, id + 1, "command")) == 0, "lost command replayed");
    Last.dispose();
    Loss.dispose();
    check(dropped && Array.length(ends^) == 9 && (ends^)[7] == "idle" && (ends^)[8] == "transport",
      "duplicate terminal or loss outcome");
    release();
    QueryCache.dispose(cache);
    Owner.retire(shared);
    let* _ = wait("review released", s => s.active == 0);
    resolve();
  };

  let sessions = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let shared = owner();
    let cache = QueryCache.make();
    QueryCache.initWithOwner(~owner=shared, cache);
    let (_, release) = query(cache);
    module Peer = (val make(~name="session.peer", ~owner=shared, ~channel="peer", ()));
    let peer = Peer.hydrateStore();
    let* _ = wait("peers ready", s => Array.length(selects(s, id)) == 2);
    let reasons = ref([||]);
    let credentials = ref([||]);
    let trace = ref([||]);
    let calls = ref(0);
    let record = (values, value) => values := (values^)->Js.Array.concat(~other=[|value|]);
    let session: StoreBuilder.session = {
      attach: () => {incr(calls); string_to_json("admission")},
      onCredential: value => {
        record(credentials, Option.map(string_of_json, value));
        record(trace, "credential");
      },
      onEnded: reason => record(reasons, reason),
    };
    check(rejected(() => make(~name="invalid", ~channel="invalid", ~session, ())),
      "durable session accepted");
    let makeBinding = channel => make(~name=channel, ~channel, ~owner=shared, ~session,
      ~decode=json => StoreJson.requiredField(~json, ~fieldName="value", ~decode=string_of_json),
      ~policy=StoreOffline.Synced.PrivateOnline({
        onConfirmed: value => record(trace, value),
        onDisconnect: _ => (),
      }), ());
    module Seat = (val makeBinding("seat"));
    let custom = ref([||]);
    let observed = ref([||]);
    let _ = Seat.Events.listen(event => {
      record(observed, eventJson(event));
      switch (event) {
      | CustomEvent(data) => record(custom, string_of_json(data))
      | _ => ()
      };
    });
    let view = Seat.hydrateStore();
    let* opened = wait("attach", s => Array.length(frames(s, id, "attach")) == 1);
    let wire = opened.frames->Js.Array.filter(~f=f => f.id == id);
    let n = Array.length(wire);
    check(field(wire[n - 2].frame, "subscription") == Some("seat")
      && field(wire[n - 1].frame, "type") == Some("attach")
      && field(wire[n - 1].frame, "channel") == Some("seat")
      && field(wire[n - 1].frame, "payload") == Some("admission"), "attach order");
    let event = {|{"type":"custom","channel":"seat","eventId":"550e8400-e29b-41d4-a716-446655440000","payload":"notice"}|};
    let snapshot = (channel, position, credential, revision, value) =>
      {|{"type":"snapshot","channel":"|} ++ channel ++ {|","lastProcessed":|} ++ position
      ++ credential ++ {|,"payload":{"revision":|} ++ revision ++ {|,"value":"|} ++ value ++ {|"}}|};
    let terminal = (channel, reason) =>
      {|{"type":"error","channel":"|} ++ channel ++ {|","message":"|} ++ reason ++ {|"}|};
    let* () = send(~frame=batch([event, history]), id);
    let* _ = wait("early event barrier", _ => QueryCache.getResult(~t=cache, ~key="history")
      == Some(Loaded([|string_to_json("row")|])));
    let* early = expectRejection(Seat.dispatchForMutation("early"));
    check(early && custom^ == [||] && trace^ == [||] && view.value == "empty", "early delivery");
    let* () = send(~frame=batch([
      snapshot("seat", "41", {|,"credential":"secret"|}, "2", "first"), event,
    ]), id);
    let* _ = wait("first confirmation", _ => custom^ == [|"notice"|]);
    check(trace^ == [|"credential", "first"|] && view.value == "first"
      && Seat.serializeSnapshot(view.value) == "null", "credential order or leak");
    let command = (index, sequence) => wait("command position", s =>
      Array.length(frames(s, id, "command")) == index + 1 &&
      StoreJson.field(frames(s, id, "command")[index].frame, "sequence") == Some(float_to_json(sequence))
    );
    let rejectedCall = expectRejection(Seat.dispatchForMutation("reject"));
    let* sent = command(0, 42.);
    let* () = send(~frame=batch([
      reply("seat", idOf(sent, id, "command", 0), "error"),
      snapshot("seat", "3", {|,"credential":null|}, "2", "equal"),
      {|{"type":"patch","channel":"seat","revision":5,"eventId":"550e8400-e29b-41d4-a716-446655440001","payload":{}}|},
    ]), id);
    let* business = rejectedCall;
    let* resync = wait("gap select", s => Array.length(selects(s, id)) == 4);
    check(business && selects(resync, id)[3] == "seat" && view.value == "equal", "gap or rejection");
    let* () = send(~frame=snapshot("seat", "0", "", "5", "fresh"), id);
    let* _ = wait("resynced", _ => view.value == "fresh");
    let success = Seat.dispatchForMutation("advance");
    let* sent = command(1, 43.);
    let* () = send(~frame=batch([
      snapshot("seat", "9007199254740990", "", "6", "latest"),
      reply("seat", idOf(sent, id, "command", 1), "ok"),
    ]), id);
    let* () = success;
    let pending = expectUnknown(Seat.dispatchForMutation("unknown"));
    let* sent = command(2, 9007199254740991.);
    let* () = send(~frame=batch([
      snapshot("seat", "1", {|,"credential":"replacement"|}, "1", "stale"),
      terminal("seat", "replaced"), terminal("seat", "idle"),
      reply("seat", idOf(sent, id, "command", 2), "ok"), event,
      {|{"type":"snapshot","channel":"history","payload":["later"]}|},
      {|{"type":"patch","channel":"peer","payload":{}}|},
    ]), id);
    let* unknown = pending;
    let* after = wait("healthy siblings", _ => peer.value == "empty:patched"
      && QueryCache.getResult(~t=cache, ~key="history") == Some(Loaded([|string_to_json("later")|])));
    let* stopped = expectRejection(Seat.dispatchForMutation("stopped"));
    check(unknown && stopped && Seat.status().pendingActions == 0 && view.value == "latest"
      && custom^ == [|"notice"|] && after.upgrades == id && calls^ == 1
      && credentials^ == [|Some("secret"), None, Some("replacement")|]
      && trace^ == [|"credential", "first", "credential", "equal", "fresh", "latest", "credential"|],
      "terminal delivery or stale replacement");
    check(Array.length(observed^) >= 5 && !(observed^)->Js.Array.some(~f=json =>
      contains(json, "secret") || contains(json, "replacement") || contains(json, "credential")
    ), "credential leaked into store events");
    Seat.dispose();
    module Bad = (val makeBinding("bad"));
    let _ = Bad.hydrateStore();
    let* () = send(~frame={|{"type":"snapshot","channel":"bad","payload":{"value":"bad"}}|}, id);
    let* _ = wait("missing position", _ => Array.length(reasons^) == 2);
    Bad.dispose();
    module Disposed = (val makeBinding("disposed"));
    let _ = Disposed.hydrateStore();
    Disposed.dispose();
    module Revoked = (val makeBinding("revoked"));
    let _ = Revoked.hydrateStore();
    let* () = send(~frame=terminal("revoked", "revoked"), id);
    let* _ = wait("revocation", _ => Array.length(reasons^) == 4);
    Revoked.dispose();
    module Slow = (val makeBinding("slow"));
    let _ = Slow.hydrateStore();
    module Lost = (val makeBinding("lost"));
    let _ = Lost.hydrateStore();
    let* () = send(~frame=snapshot("lost", "0", "", "1", "ready"), id);
    let* _ = wait("ack deadline ready", _ => Array.length(trace^) == 9);
    let timeout = expectUnknown(Lost.dispatchForMutation("expire"));
    let* _ = command(3, 1.);
    let pong = () => send(~frame={|{"type":"pong"}|}, id);
    let* () = sleep(4000);
    let* () = pong();
    let* expired = timeout;
    let* () = sleep(4000);
    let* () = pong();
    let* () = sleep(4000);
    let* () = pong();
    check(expired && Array.length(reasons^) == 5, "premature attach timeout");
    let* alive = wait("attach deadline", _ => Array.length(reasons^) == 6);
    check(alive.active == 1 && alive.upgrades == id && Array.length(frames(alive, id, "command")) == 4,
      "deadline affected peer or replayed");
    let* () = send(~frame=batch([
      snapshot("slow", "1", {|,"credential":"late"|}, "1", "late"),
      snapshot("lost", "1", {|,"credential":"late"|}, "2", "late"),
      {|{"type":"patch","channel":"peer","payload":{}}|},
    ]), id);
    let* detached = wait("late snapshot barrier", _ => peer.value == "empty:patched:patched");
    let detachedChannel = channel => frames(detached, id, "unsubscribe")->Js.Array.some(~f=f =>
      field(f.frame, "channel") == Some(channel));
    check(Array.length(trace^) == 9 && detachedChannel("slow") && detachedChannel("lost"),
      "late snapshot delivered or missing deadline detach");
    Slow.dispose();
    Lost.dispose();
    module Drop = (val makeBinding("drop"));
    let _ = Drop.hydrateStore();
    let* _ = wait("final attach", s => Array.length(frames(s, id, "attach")) == 7);
    let* () = send(id);
    let* resumed = wait("automatic peers only", s => Array.length(selects(s, id + 1)) == 2);
    Drop.dispose();
    check(reasons^ == [|"replaced", "transport", "disposed", "revoked", "timeout", "timeout", "transport"|]
      && (credentials^)[3] == None && calls^ == 7
      && Array.length(frames(resumed, id + 1, "attach")) == 0
      && Array.length(frames(resumed, id + 1, "command")) == 0, "end reasons or reattach");
    Peer.dispose();
    release();
    QueryCache.dispose(cache);
    Owner.retire(shared);
    let* _ = wait("sessions released", s => s.active == 0);
    resolve();
  };

  let routing = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let session = owner();
    let confirmed = ref("");
    let ended = ref(0);
    let hooks = StoreBuilder.Sync.hooks(~onMultiplexedHandle=_ => (), ());
    check(rejected(() => make(~owner=session, ~hooks, ~name="invalid", ~channel="bad", ()))
      && rejected(() => make(~owner=owner(~eventUrl="/other", ()), ~name="invalid", ~channel="bad", ())),
      "incompatible owner accepted");
    UseQuery.initCacheWithOwner(session);
    let cache = UseQuery.getQueryCache();
    let (_, release) = query(cache);
    let (_, duplicate) = query(cache);
    duplicate();
    duplicate();
    let* _ = wait("query first", s => selects(s, id) == [|"history"|]);
    module A = (val make(~owner=session, ~name="shared.offline", ~channel="todos", ()));
    module P = (val make(~owner=session, ~name="shared.private", ~channel="private",
      ~policy=policy(confirmed, ended), ()));
    let view = A.hydrateStore();
    let _ = P.hydrateStore();
    let* initial = wait("hot stores", s => Array.length(selects(s, id)) == 3);
    check(initial.upgrades == id && initial.active == 1, "extra store upgrade");
    let* () = send(~frame=batch([snapshot, history,
      {|{"type":"patch","channel":"private","payload":{}}|},
      {|{"type":"patch","channel":"todos","payload":{}}|},
      {|{"type":"patch","channel":"history","payload":{}}|},
    ]), id);
    let* _ = wait("independent patches", s =>
      view.value == "empty:patched" && confirmed^ == "confirmed:patched"
      && QueryCache.getResult(~t=cache, ~key="history") == Some(Loaded([|string_to_json("row")|]))
      && Array.length(selects(s, id)) == 4 && selects(s, id)[3] == "history"
    );
    let offline = A.dispatchForMutation("first");
    let command = P.dispatchForMutation("first");
    let* sent = wait("both writes", s =>
      Array.length(frames(s, id, "mutation")) == 1 && Array.length(frames(s, id, "command")) == 1);
    let a = idOf(sent, id, "mutation", 0);
    let p = idOf(sent, id, "command", 0);
    let* () = send(~frame=batch([reply("private", a, "error"), reply("todos", p, "error"),
      reply("private", p, "ok"), reply("private", p, "error")]), id);
    let* () = command;
    check(A.status().pendingActions == 1, "crossed ack");
    let* () = send(~frame=batch([reply("todos", a, "ok"), reply("todos", a, "error")]), id);
    let* () = offline;
    let replay = A.dispatchForMutation("lost");
    let lost = expectRejection(P.dispatchForMutation("lost"));
    let* committed = wait("commit", s =>
      s.commits == sent.commits + 1 && Array.length(frames(s, id, "command")) == 2);
    let original = idOf(committed, id, "mutation", 1);
    let* () = send(id);
    let* unknown = lost;
    let next = id + 1;
    let* resumed = wait("replay", s => Array.length(frames(s, next, "mutation")) > 0);
    check(unknown && ended^ == 1 && resumed.upgrades == next && resumed.commits == committed.commits
      && idOf(resumed, next, "mutation", 0) == original && selects(resumed, next) == [|"history", "todos"|]
      && Array.length(frames(resumed, next, "command")) == 0, "mixed recovery");
    let* () = send(~frame=reply("todos", original, "ok"), next);
    let* () = replay;
    let* stopped = expectRejection(P.dispatchForMutation("suspended"));
    check(stopped && ended^ == 1, "manual origin woke");
    P.dispose();
    confirmed := "";
    module Fresh = (val make(~owner=session, ~name="fresh", ~channel="private",
      ~policy=policy(confirmed, ended), ()));
    let _ = Fresh.hydrateStore();
    let* _ = wait("manual rejoin", s => Array.length(selects(s, next)) == 3);
    let* () = send(~frame=snapshot, next);
    let* _ = wait("fresh confirmation", _ => confirmed^ == "confirmed");
    let timeout = expectRejection(Fresh.dispatchForMutation("expire"));
    let* () = send(~frame={|{"type":"pong"}|}, next);
    let* timedOut = timeout;
    let* after = wait("logical unsubscribe", s => Array.length(frames(s, next, "unsubscribe")) == 1);
    check(timedOut && ended^ == 2 && after.active == 1 && after.upgrades == next
      && Array.length(frames(after, next, "mutation")) == 1
      && Array.length(frames(after, next, "command")) == 1, "ack timeout harmed peer");
    let surviving = A.dispatchForMutation("alive");
    let* s = wait("peer write", s => Array.length(frames(s, next, "mutation")) == 2);
    let* () = send(~frame=reply("todos", idOf(s, next, "mutation", 1), "ok"), next);
    let* () = surviving;
    Fresh.dispose();
    A.dispose();
    release();
    UseQuery.disposeCache();
    Owner.retire(session);
    let* _ = wait("last observer", s => s.active == 0);
    resolve();
  };

  let releaseOrder = (i, j, k) => {
    let* before = stats();
    let id = before.upgrades + 1;
    let session = owner();
    module A = (val make(~owner=session, ~name="orders", ~channel="todos", ()));
    let privateView = ref("");
    module P = (val make(~owner=session, ~name="private", ~channel="private",
      ~policy=policy(privateView, ref(0)), ()));
    let offlineView = A.hydrateStore();
    let _ = P.hydrateStore();
    let cache = QueryCache.make();
    QueryCache.initWithOwner(~owner=session, cache);
    let (_, release) = query(cache);
    let close = [|A.dispose, P.dispose, release|];
    let verify = (remaining, value) => {
      let snapshot = (channel, payload) =>
        {|{"type":"snapshot","channel":"|} ++ channel ++ {|","payload":|} ++ payload ++ "}";
      let text = "\"" ++ value ++ "\"";
      let* () = send(~frame=batch([
        snapshot("todos", text), snapshot("private", text), snapshot("history", "[" ++ text ++ "]")
      ]), id);
      let* _ = wait("surviving channel delivery", _ =>
        remaining->Js.Array.every(~f=index => switch (index) {
        | 0 => offlineView.value == value
        | 1 => privateView^ == value
        | _ => QueryCache.getResult(~t=cache, ~key="history") == Some(Loaded([|string_to_json(value)|]))
        })
      );
      resolve();
    };
    let* _ = wait("order mount", s => Array.length(selects(s, id)) == 3);
    close[i]();
    close[i]();
    let* _ = wait("one released", s => Array.length(frames(s, id, "unsubscribe")) == 1);
    let* () = verify([|j, k|], "two remain");
    close[j]();
    let* last = wait("two released", s => Array.length(frames(s, id, "unsubscribe")) == 2);
    check(last.active == 1 && last.upgrades == id, "early socket close");
    let* () = verify([|k|], "last");
    close[k]();
    let order = string_of_int(i) ++ string_of_int(j) ++ string_of_int(k);
    check(idle(Owner.borrow(session)), "client lease retained " ++ order);
    let* _ = wait("server last release " ++ order, s => s.active == 0);
    QueryCache.dispose(cache);
    Owner.retire(session);
    resolve();
  };

  let retire = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let session = owner();
    let cache = QueryCache.make();
    QueryCache.initWithOwner(~owner=session, cache);
    let (_, release) = query(cache);
    let ended = ref(0);
    let confirmed = ref("");
    module Old = (val make(~owner=session, ~name="old", ~channel="private",
      ~policy=policy(confirmed, ended), ()));
    module Queued = (val make(~owner=session, ~name="old.offline", ~channel="todos", ()));
    let _ = Old.hydrateStore();
    let _ = Queued.hydrateStore();
    let* _ = wait("old mount", s => Array.length(selects(s, id)) == 3);
    let* () = send(~frame=batch([snapshot, history]), id);
    let* _ = wait("old confirmed", _ => confirmed^ != "");
    let pending = expectRejection(Old.dispatchForMutation("old"));
    let* sent = wait("old pending", s => Array.length(frames(s, id, "command")) == 1);
    let ws = Option.get(Owner.borrow(session).owner.websocket);
    let queued = expectRejection(Queued.dispatchForMutation("queued"));
    Owner.retire(session);
    Owner.retire(session);
    let* unknown = pending;
    let* canceled = queued;
    check(unknown && canceled && ended^ == 1 && rejected(() => Owner.borrow(session))
      && rejected(() => query(cache)) && rejected(Old.hydrateStore)
      && QueryCache.getResult(~t=cache, ~key="history") == None, "retire not terminal");
    release();
    let fresh = owner();
    let received = ref("");
    module New = (val make(~owner=fresh, ~name="new", ~channel="private",
      ~policy=policy(received, ref(0)), ()));
    let _ = New.hydrateStore();
    module Replacement = (val make(~owner=fresh, ~name="new.offline", ~channel="todos", ()));
    let _ = Replacement.hydrateStore();
    let* _ = wait("new owner", s => selects(s, id + 1) == [|"private", "todos"|]);
    let mux = Owner.borrow(fresh);
    let settled = ref(0);
    let origin = subscribe(~channel="private", ~recovery=Manual,
      ~ack=(_, _, _) => incr(settled), mux);
    let actionId = idOf(sent, id, "command", 0);
    check(Mux.sendCommand(~subscription=origin, ~actionId, ~sequence=1,
      ~action=string_to_json("replacement"), mux), "replacement send");
    emit(ws, message("message", {"data": batch([snapshot,
      reply("private", idOf(sent, id, "command", 0), "ok")])}));
    let* () = sleep(1100);
    let* final = stats();
    check(settled^ == 0 && received^ == "" && final.active == 1 && final.upgrades == id + 1
      && Array.length(frames(final, id + 1, "mutation")) == 0, "identity crossover");
    let* () = send(~frame=reply("private", actionId, "ok"), id + 1);
    let* _ = wait("new ack only", _ => settled^ == 1);
    Owner.retire(fresh);
    module One = (val make(~name="isolated.one", ~channel="one", ()));
    module Two = (val make(~name="isolated.two", ~channel="two", ()));
    let _ = One.hydrateStore();
    let _ = Two.hydrateStore();
    let* _ = wait("isolated stores", s => s.active == 2 && s.upgrades == id + 3);
    One.dispose();
    Two.dispose();
    let* _ = wait("isolated cleanup", s => s.active == 0);
    resolve();
  };

  let ledgers = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let session = owner();
    module A = (val make(~name="orders.a", ~owner=session, ~channel="a", ()));
    module B = (val make(~name="orders.b", ~owner=session, ~channel="b",
      ~scopeOf=value => value == "changed" ? "changed" : scope, ()));
    let _ = A.hydrateStore();
    let _ = B.hydrateStore();
    let* _ = wait("two ledgers", s => Array.length(selects(s, id)) == 2);
    let writeA = A.dispatchForMutation("left");
    let writeB = B.dispatchForMutation("right");
    let* original = wait("ledger writes", s => Array.length(frames(s, id, "mutation")) == 2);
    let* () = send(id);
    let* resumed = wait("ledger replay", s => Array.length(frames(s, id + 1, "mutation")) == 2);
    let key = (s, socket, channel) => frames(s, socket, "mutation")
      ->Js.Array.find(~f=f => field(f.frame, "channel") == Some(channel))
      |> Option.get |> (f => Option.get(field(f.frame, "actionId")));
    let ack = channel => {
      let actionId = key(original, id, channel);
      check(key(resumed, id + 1, channel) == actionId, "ledger UUID");
      reply(channel, actionId, "ok");
    };
    let* () = send(~frame=batch([ack("b"), ack("a")]), id + 1);
    let* () = writeA;
    let* () = writeB;
    let change = B.dispatchForMutation("changed");
    let* after = wait("scope release", s => Array.length(frames(s, id + 1, "mutation")) == 3);
    check(after.upgrades == id + 1 && selects(after, id + 1) == [|"a", "b", "changed"|]
      && field(frames(after, id + 1, "unsubscribe")[0].frame, "channel") == Some("b"), "scope replaced sibling");
    let* () = send(~frame=reply("changed", key(after, id + 1, "changed"), "ok"), id + 1);
    let* () = change;
    A.dispose();
    B.dispose();
    Owner.retire(session);
    let* _ = wait("ledgers closed", s => s.active == 0);
    resolve();
  };

  let run = () => {
    let* () = routing();
    let* () = ledgers();
    let* () = releaseOrder(0, 1, 2);
    let* () = releaseOrder(0, 2, 1);
    let* () = releaseOrder(1, 0, 2);
    let* () = releaseOrder(1, 2, 0);
    let* () = releaseOrder(2, 0, 1);
    let* () = releaseOrder(2, 1, 0);
    retire();
  };
};

switch (mode) {
| "#owner" | "#session-review" | "#sessions" | "#mixed" | "#review" | "#visibility" =>
  (switch (mode) {
   | "#owner" => StoreOwnerTest.transport()
   | "#review" => Mixed.review()
   | "#sessions" => Mixed.sessions()
   | "#session-review" => Mixed.sessionReview()
   | "#visibility" => Mixed.visibility()
   | _ => Mixed.run()
   })
  |> then_(() => {report(body, "Owner checks passed"); resolve()})
  |> catch(error => {
       report(body, "Owner failure: " ++ Printexc.to_string(Js.Exn.anyToExnInternal(error)));
       resolve();
     })
| "#sender" => handoff(~sender=true, ())
| "#peer" => handoff(~sender=false, ())
| "#sender-pruned" => handoff(~sender=true, ~prune=true, ())
| "#peer-pruned" => handoff(~sender=false, ~prune=true, ())
| _ => run()
}
|> catch(_ => {report(body, "Policy fixture failed"); resolve()})
|> ignore;
