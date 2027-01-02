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
            ~scopeOf=_ => scope, ~identityOfState=?, ~encode=string_to_json, ()) =>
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
         ~identityOfState?,
         ~timestampOfState=_ => 0.,
         ~setTimestamp=(~state, ~timestamp as _) => state,
         ~transport={
           subscriptionOfState: state =>
             switch (scopeOf(state)) {
             | "nowhere" => None
             | key => Some(key == scope ? channel : key)
             },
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
  /* This store does not say whose state it holds, and records nothing of it. */
  | Some(row: StoreActionLedger.t) => row.status == "acked" && count^ == 1 && !(sender && prune)
    && row.identity == None && row.subscription == None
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
    live(mux).lastPong = 0.;
    let* () = send(~frame={|{"type":"pong"}|}, id);
    let* _ = wait("decoded pong", _ => live(mux).lastPong > 0.);
    wake(event("pageshow"));
    check(closes^ == 0, "valid pong ignored");
    live(mux).lastPong = 0.;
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
    let phase = transport.owner.phase;
    let pending = Fun.protect(~finally=() => transport.owner.phase = phase, () => {
      transport.owner.phase = Closed;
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
    let ws = Option.get(Socket.websocket(Owner.borrow(session).owner));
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

/* One person has left unsent actions in several scopes. */
module Scopes = {
  open StoreOwnerTest;
  let name = "test.scopes";
  let me = "ada";
  /* An action is the state that follows it, and starts with its scope. */
  let scopeOf = state => List.hd(String.split_on_char(':', state));
  let create = (~owner=?, name) =>
    make(
      ~owner?, ~name, ~channel=name, ~scopeOf,
      ~identityOfState=state =>
        switch (scopeOf(state)) {
        | "bobs"
        | "bobs-other" => Some("bob")
        | "lobby" => None
        | _ => Some(state == "desk:his" ? "bob" : me)
        },
      (),
    );

  let seed = (~store=name, ~identity=?, ~channel=?, ~retryCount=0, ~json=?, action) => {
    let scopeKey = scopeOf(action);
    let row: StoreActionLedger.t = {
      ...
        StoreActionLedger.make(
          ~id=UUID.make(), ~scopeKey, ~identity?,
          ~subscription=Option.value(channel, ~default=scopeKey),
          ~action=Option.value(json, ~default=string_to_json(action)), (),
        ),
      retryCount,
    };
    let* () = StoreActionLedger.put(~storeName=store, row);
    resolve(row.id);
  };
  let statusOf = (~store, id) => {
    let* row = StoreActionLedger.get(~storeName=store, ~id, ());
    resolve(
      switch (row) {
      | Some(row: StoreActionLedger.t) => row.status
      | None => "missing"
      },
    );
  };
  let haveStatus = (~store=name, label, expected, ids) => {
    let* rows = all(ids->Js.Array.map(~f=statusOf(~store)));
    check(rows == ids->Js.Array.map(~f=_ => expected), label ++ ": " ++ String.concat(", ", Array.to_list(rows)));
    resolve();
  };

  /* What the page has sent over a connection, apart from pings. */
  let said = (stats, id) =>
    stats.frames
    ->Js.Array.filter(~f=f => f.id == id && field(f.frame, "type") != Some("ping"))
    ->Js.Array.map(~f=f => {
        let text = name => Option.value(field(f.frame, name), ~default="");
        switch (text("type")) {
        | "select" => "select " ++ text("subscription")
        | "mutation" => text("action") ++ " over " ++ text("channel")
        | kind => kind ++ " " ++ text("channel")
        };
      });
  let sorted = values => List.sort(compare, Array.to_list(values));
  /* Waits until the page has sent exactly this. After it, the scopes in [left]
     may be left in any order. */
  let expect = (~ms=?, ~left=[||], label, id, sent) => {
    let n = Array.length(sent);
    let left = sorted(left->Js.Array.map(~f=scope => "unsubscribe " ++ scope));
    wait(~ms?, label, s => {
      let all = said(s, id);
      Js.Array.slice(~start=0, ~end_=n, all) == sent
      && sorted(Js.Array.slice(~start=n, all)) == left;
    })
    |> catch(_ => {
         let* s = stats();
         reject(Failure(label ++ ": " ++ String.concat(", ", Array.to_list(said(s, id)))));
       });
  };
  let idOf = (stats, id, action) =>
    switch (frames(stats, id, "mutation")
            ->Js.Array.find(~f=f => field(f.frame, "action") == Some(action))) {
    | Some(f) => Option.get(field(f.frame, "actionId"))
    | None => failwith("not sent: " ++ action)
    };
  let saved = scope =>
    {|{"type":"snapshot","channel":"|} ++ scope ++ {|","payload":"|} ++ scope ++ {|:saved"}|};
  let and_ = (more, sent) => sent->Js.Array.concat(~other=more);

  /* What the page hears. An event too many shows up in the next step. The page
     can react once, when a connection opens or when the server says so. */
  let listener = (~reaction=ref(() => ()), told, event: StoreEvents.store_event(string)) =>
    switch (event) {
    | Open
    | Reconnect
    | CustomEvent(_) =>
      let react = reaction^;
      reaction := (() => ());
      react();
    | ActionAcked({action: Some(action), _}) => told := ["ok " ++ action, ...told^]
    | ActionFailed({action: Some(action), _}) => told := ["failed " ++ action, ...told^]
    | _ => ()
    };
  let wasTold = (label, told, expected) => {
    let* _ = wait(label, _ => List.length(told^) >= List.length(expected));
    check(List.sort(compare, told^) == expected, label ++ ": " ++ String.concat(", ", told^));
    told := [];
    resolve();
  };

  let inOrder = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let* bobs = seed(~identity="bob", "bobs:write");
    let* legacy = seed("legacy:write");
    let* unreadable = seed(~identity=me, ~json=int_to_json(1), "unreadable:write");
    let* early = seed("empty:early");
    let* created = seed(~identity=me, "draft:create");
    let* noted = seed(~identity=me, "empty:note");
    let* removed = seed(~identity=me, "draft:remove");
    let* settled = seed(~identity=me, "elsewhere:write");
    let* beside = seed(~identity="bob", "bobs-other:write");
    let* broken = seed(~identity=me, ~json=int_to_json(1), "empty:broken");
    module Store = (val create(name));
    let told = ref([]);
    let reaction = ref(() => ());
    let _ = Store.Events.listen(listener(~reaction, told));
    let view = Store.hydrateStore();

    let sent = [|
      "select empty", "empty:early over empty", "select draft", "draft:create over draft",
      "empty:note over empty", "draft:remove over draft",
      "select elsewhere", "elsewhere:write over elsewhere",
    |];
    let* _ = expect("other scopes, in the order of their actions", id, sent);
    let* _ = wait("the page shows what it can read", _ => view.value == "empty:note");
    let* () = send(~frame=Mixed.batch([
      saved("empty"), saved("draft"), saved("elsewhere"),
      Mixed.reply("empty", early, "ok"), Mixed.reply("draft", created, "ok"),
      Mixed.reply("empty", noted, "ok"), Mixed.reply("draft", removed, "error"),
    ]), id);
    let* _ = expect(~left=[|"draft"|], "a scope is left with its last action", id, sent);
    let* () = wasTold("the page hears of its own and of failures", told,
      ["failed draft:remove", "ok empty:early", "ok empty:note"]);
    let* () = haveStatus("what the server has done", "acked", [|early, created, noted|]);
    let* () = haveStatus("what it has rejected", "failed", [|removed|]);

    /* Another tab settles the one that is left, and its row goes. */
    let* () = StoreActionLedger.deleteByIds(~storeName=name, ~ids=[|settled|], ());
    let retryCount = StoreActionLedger.maxRetries;
    let* waiting = seed(~identity=me, ~retryCount, "away:before");
    let* slow = seed(~identity=me, ~retryCount, "slow:write");
    let* () = send(id);
    let id = id + 1;
    let* _ = expect("what another tab has settled is not sent again", id, [|
      "select empty", "select away", "away:before over away", "select slow", "slow:write over slow",
    |]);

    let late = expectRejection(Store.dispatchForMutation("empty:late"));
    let* _ = wait("a last action there", s =>
      said(s, id)->Js.Array.includes(~value="empty:late over empty"));
    /* Even what is dispatched as soon as the connection opens waits its turn. */
    reaction := (() => Store.dispatchForMutation("away:hello")->ignore);
    let opened = Store.dispatchForMutation("away:open");
    let* rejected = late;
    let id = id + 1;
    let sent = [|
      "select away", "away:before over away", "select slow", "slow:write over slow",
      "select empty", "empty:late over empty", "away:open over away", "away:hello over away",
    |];
    let* s = expect("what the last scope has left, and what had waited in this one", id, sent);
    let* () = send(~frame=Mixed.batch([
      saved("away"), saved("slow"), saved("empty"), Mixed.reply("away", waiting, "ok"),
      Mixed.reply("empty", idOf(s, id, "empty:late"), "ok"),
      Mixed.reply("away", idOf(s, id, "away:open"), "ok"),
      Mixed.reply("away", idOf(s, id, "away:hello"), "ok"),
    ]), id);
    let* () = opened;
    check(rejected, "the caller in the last scope still waits");
    let* _ = expect(~ms=8000., ~left=[|"empty", "slow"|], "one without an answer is left as well", id, sent);
    let* row = StoreActionLedger.get(~storeName=name, ~id=slow, ());
    check(
      switch (row) {
      | Some(row: StoreActionLedger.t) => row.status == "pending" && row.retryCount == 0
      | None => false
      },
      "an action without an answer does not wait for another connection",
    );
    let* () = wasTold("the page hears of the scope that is open", told,
      ["ok away:before", "ok away:hello", "ok away:open"]);

    /* A listener can move on as soon as the connection opens. */
    let* kept = seed(~identity=me, "home:kept");
    let* _ = seed(~identity=me, ~json=int_to_json(1), "home:unreadable");
    reaction := (() => Store.dispatchForMutation("home:enter")->ignore);
    let* () = send(id);
    let id = id + 2;
    let sent = [|
      "select home", "select slow", "slow:write over slow", "home:kept over home", "home:enter over home",
    |];
    let* _ = expect("an action that cannot be read holds up no other", id, sent);
    let next = Store.dispatchForMutation("home:next");
    let* s = expect("a new action goes out", id, sent |> and_([|"home:next over home"|]));
    let* () = send(~frame=Mixed.batch([
      saved("home"), saved("slow"), Mixed.reply("slow", slow, "ok"), Mixed.reply("home", kept, "ok"),
      Mixed.reply("home", idOf(s, id, "home:enter"), "ok"),
      Mixed.reply("home", idOf(s, id, "home:next"), "ok"),
    ]), id);
    let* () = next;
    let* () = wasTold("the scope that a listener has opened", told,
      ["ok home:enter", "ok home:kept", "ok home:next"]);

    /* What the page cannot read back from the ledger is not settled by that. */
    let odd = Store.dispatchForMutation("home:odd");
    let* s = wait("one more action", s =>
      said(s, id)->Js.Array.includes(~value="home:odd over home"));
    let* row = StoreActionLedger.get(~storeName=name, ~id=idOf(s, id, "home:odd"), ());
    let row: StoreActionLedger.t = {...Option.get(row), action: int_to_json(1)};
    let* () = StoreActionLedger.put(~storeName=name, row);
    let* () = send(id);
    let id = id + 1;
    let* s = expect("it is sent from memory", id, [|"select home", "home:odd over home"|]);
    let* () = send(~frame=Mixed.batch([
      saved("home"), Mixed.reply("home", idOf(s, id, "home:odd"), "ok"),
    ]), id);
    let* () = odd;
    let* () = wasTold("it is settled by the answer", told, ["ok home:odd"]);

    /* An action can end the last subscription. It goes over that one. */
    let closed = expectRejection(Store.dispatchForMutation("nowhere:close"));
    let* _ = wait("no connection", s => s.active == 0);
    let back = Store.dispatchForMutation("home:back");
    let* rejected = closed;
    let id = id + 1;
    let* s = expect("an action that ended the last subscription", id,
      [|"select home", "nowhere:close over home", "home:back over home"|]);
    let* () = send(~frame=Mixed.batch([
      saved("home"), Mixed.reply("home", idOf(s, id, "nowhere:close"), "error"),
      Mixed.reply("home", idOf(s, id, "home:back"), "ok"),
    ]), id);
    let* () = back;
    check(rejected, "the caller without a subscription still waits");
    let* () = wasTold("its failure is no refusal of the scope", told,
      ["failed nowhere:close", "ok home:back"]);

    /* Two that ended different ones go over these two. */
    Store.dispatch("nowhere:one");
    Store.dispatch("away:visit");
    let id = id + 1;
    let* _ = expect("one has ended the channel of its last scope", id,
      [|"select away", "select home", "nowhere:one over home", "away:visit over away"|]);
    Store.dispatch("nowhere:two");
    Store.dispatch("home:again");
    let id = id + 1;
    let sent = [|
      "select home", "nowhere:one over home", "select away", "away:visit over away",
      "nowhere:two over away", "home:again over home",
    |];
    let* s = expect("each of them goes over the one that it has ended", id, sent);
    let ok = (channel, action) => Mixed.reply(channel, idOf(s, id, action), "ok");
    let* () = send(~frame=Mixed.batch([
      saved("home"), saved("away"), ok("home", "nowhere:one"), ok("away", "away:visit"),
      ok("away", "nowhere:two"), ok("home", "home:again"),
    ]), id);
    let* _ = expect(~left=[|"away"|], "the other channel is left after its last action", id, sent);
    let* () = wasTold("the page hears of its own", told, ["ok home:again"]);

    /* Somebody else takes over just as the server rejects an action. */
    let* last = seed(~identity=me, "away:last");
    let* () = send(id);
    let id = id + 1;
    let* _ = expect("a last action of hers", id, [|"select home", "select away", "away:last over away"|]);
    reaction := (() => Store.dispatchForMutation("bobs:enter")->ignore);
    let* () = send(~frame=Mixed.batch([
      saved("home"), saved("away"), Mixed.reply("away", last, "error"),
      {|{"type":"custom","channel":"home","payload":"now"}|},
    ]), id);
    let id = id + 1;
    let sent = [|
      "select bobs", "bobs:write over bobs", "select bobs-other", "bobs-other:write over bobs-other",
      "bobs:enter over bobs",
    |];
    let* s = expect("he sends what he has left, and nothing of hers", id, sent);
    let* () = send(~frame=Mixed.batch([
      saved("bobs"), saved("bobs-other"),
      Mixed.reply("bobs", bobs, "ok"), Mixed.reply("bobs-other", beside, "ok"),
      Mixed.reply("bobs", idOf(s, id, "bobs:enter"), "ok"),
    ]), id);
    let* _ = expect(~left=[|"bobs-other"|], "his other scope is left", id, sent);
    let* () = wasTold("he hears nothing of hers", told, ["ok bobs:enter", "ok bobs:write"]);
    let* () = haveStatus("her action is settled all the same", "failed", [|last|]);

    /* After a sign-out nobody is known. */
    let* hers = seed(~identity=me, "away:hers");
    let* desk = seed(~identity=me, "desk:write");
    let entered = Store.dispatchForMutation("lobby:enter");
    let id = id + 1;
    let* s = expect("nobody sends what others have left", id,
      [|"select lobby", "lobby:enter over lobby"|]);
    let* () = send(~frame=Mixed.batch([
      saved("lobby"), Mixed.reply("lobby", idOf(s, id, "lobby:enter"), "ok"),
    ]), id);
    let* () = entered;
    let* () = wasTold("an action of nobody goes out", told, ["ok lobby:enter"]);

    /* The store goes just as the server answers for what she had left. */
    Store.dispatch("home:end");
    let id = id + 1;
    let* _ = expect("she is back", id, [|
      "select home", "select away", "away:hers over away", "select desk", "desk:write over desk",
      "home:end over home",
    |]);
    reaction := Store.dispose;
    let* () = send(~frame=Mixed.batch([
      saved("home"), saved("away"), saved("desk"),
      Mixed.reply("away", hers, "ok"), Mixed.reply("desk", desk, "error"),
      {|{"type":"custom","channel":"home","payload":"now"}|},
    ]), id);
    let* _ = wait("scopes released", s => s.active == 0);
    let* () = haveStatus("what the server has accepted last", "acked", [|hers|]);
    let* () = haveStatus("what it has rejected last", "failed", [|desk|]);
    let* () = haveStatus("what is too old or unreadable", "pending", [|legacy, unreadable, broken|]);
    check(told^ == [], "the page heard more: " ++ String.concat(", ", told^));
    resolve();
  };

  /* Two stores of a page share a connection and a ledger. */
  let together = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let store = "test.together";
    let* shared = seed(~store, ~identity=me, "shared:write");
    let session = owner();
    module A = (val create(~owner=session, store));
    module B = (val create(~owner=session, store));
    let _ = A.hydrateStore();
    let _ = B.hydrateStore();
    let* _ = wait("one of them sends it", s => Array.length(frames(s, id, "mutation")) == 1);
    let* () = send(~frame=Mixed.batch([
      saved("empty"), saved("shared"), Mixed.reply("shared", shared, "ok"),
    ]), id);
    let* s = wait("both leave its scope", s => Array.length(frames(s, id, "unsubscribe")) == 1);
    check(Array.length(frames(s, id, "mutation")) == 1, "both have sent it");
    A.dispose();
    B.dispose();
    Owner.retire(session);
    let* _ = wait("both released", s => s.active == 0);
    resolve();
  };

  /* Only the store that sends an action gets the answer. One that waits for it
     asks again, and the server answers every time. */
  let apart = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let store = "test.apart";
    let session = owner();
    module Other = (val create(~owner=session, store));
    module Store = (val create(~owner=session, store));
    let _ = Other.hydrateStore();
    let entered = Other.dispatchForMutation("away:enter");
    let sent = [|"select away", "away:enter over away"|];
    let* s = expect("the other store has another scope", id, sent);
    let* () = send(~frame=Mixed.batch([
      saved("away"), Mixed.reply("away", idOf(s, id, "away:enter"), "ok"),
    ]), id);
    let* () = entered;
    let mine = ref(None);
    let _ = Store.Events.listen((event: StoreEvents.store_event(string)) =>
      switch (event) {
      | Close when Option.is_none(mine^) =>
        mine := Some(Store.dispatchForMutation("empty:mine"))
      | _ => ()
      }
    );
    let _ = Store.hydrateStore();
    let* _ = expect("both are there", id, sent |> and_([|"select empty"|]));
    let* () = send(id);
    /* It has no retry left when the connection returns. */
    let* _ = wait("this one has an action", _ => Option.is_some(mine^));
    let* rows = StoreActionLedger.getByScope(~storeName=store, ~scopeKey="empty", ());
    let row: StoreActionLedger.t = {...rows[0], retryCount: StoreActionLedger.maxRetries};
    let* () = StoreActionLedger.put(~storeName=store, row);
    let id = id + 1;
    let sent = [|"select away", "select empty", "empty:mine over empty"|];
    let* s = expect("the other store sends it", id, sent);
    let answer = Mixed.reply("empty", idOf(s, id, "empty:mine"), "ok");
    let* () = send(~frame=Mixed.batch([saved("away"), saved("empty"), answer]), id);
    let* s = expect(~ms=8000., "this one asks again", id,
      sent |> and_([|"empty:mine over empty"|]));
    let ids = frames(s, id, "mutation")->Js.Array.map(~f=f => field(f.frame, "actionId"));
    check(ids[0] == ids[1], "it asks with another ID");
    let* () = send(~frame=answer, id);
    let* () = Option.get(mine^);
    Other.dispose();
    Store.dispose();
    Owner.retire(session);
    let* _ = wait("both scopes released", s => s.active == 0);
    resolve();
  };

  /* A scope can become somebody else's while its key stays the same. The guide
     advises against that, but even then nobody sends what others have left. */
  let sameKey = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    module Store = (val create("test.key"));
    let reaction = ref(() => ());
    let _ = Store.Events.listen(listener(~reaction, ref([])));
    let _ = Store.hydrateStore();
    Store.dispatch("home:left");
    Store.dispatch("desk:hers");
    let* s = expect("she has left something at home", id, [|
      "select desk", "select home", "home:left over home", "desk:hers over desk",
    |]);
    reaction := (() => Store.dispatch("desk:next"));
    let* () = send(~frame=Mixed.batch([
      {|{"type":"snapshot","channel":"desk","payload":"desk:his"}|},
      Mixed.reply("desk", idOf(s, id, "desk:hers"), "ok"),
    ]), id);
    let* () = send(id);
    let* _ = expect("he does not send that from the same scope", id + 1,
      [|"select desk", "desk:next over desk"|]);
    Store.dispose();
    let* _ = wait("the desk is released", s => s.active == 0);
    resolve();
  };

  /* On a shared connection the next scope is open at once, while the store still
     tells its listeners that the first one is. */
  let atOnce = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let session = owner();
    let mux = Owner.borrow(session);
    let kept = subscribe(~channel="kept", mux);
    let* _ = expect("something else keeps the connection open", id, [|"select kept"|]);
    module Store = (val create(~owner=session, "test.at-once"));
    let told = ref([]);
    let reaction = ref(() => Store.dispatch("away:enter"));
    let _ = Store.Events.listen(listener(~reaction, told));
    let _ = Store.hydrateStore();
    let sent = [|
      "select kept", "select empty", "unsubscribe empty", "select away", "away:enter over away",
    |];
    let* _ = expect("what a listener does in the next scope goes out", id, sent);
    Store.dispatch("away:next");
    let* s = expect("and so does a new action", id, sent |> and_([|"away:next over away"|]));
    let* () = send(~frame=Mixed.batch([
      saved("away"), Mixed.reply("away", idOf(s, id, "away:enter"), "ok"),
      Mixed.reply("away", idOf(s, id, "away:next"), "ok"),
    ]), id);
    let* () = wasTold("the page hears of both", told, ["ok away:enter", "ok away:next"]);
    Store.dispose();
    Mux.unsubscribe(mux, kept);
    Owner.retire(session);
    let* _ = wait("the shared connection is released", s => s.active == 0);
    resolve();
  };

  /* The server rejects an action just as its author opens another scope, so the
     ledger does not have that yet. */
  let movedOn = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    module Store = (val create("test.moved-on"));
    let told = ref([]);
    let reaction = ref(() => ());
    let _ = Store.Events.listen(listener(~reaction, told));
    let _ = Store.hydrateStore();
    Store.dispatch("empty:rejected");
    let* s = expect("an action goes out", id, [|"select empty", "empty:rejected over empty"|]);
    reaction := (() => Store.dispatch("away:enter"));
    let* () = send(~frame=Mixed.batch([
      Mixed.reply("empty", idOf(s, id, "empty:rejected"), "error"),
      {|{"type":"custom","channel":"empty","payload":"now"}|},
    ]), id);
    let id = id + 1;
    let* s = expect("another scope is open", id, [|"select away", "away:enter over away"|]);
    let* () = send(~frame=Mixed.batch([
      saved("away"), Mixed.reply("away", idOf(s, id, "away:enter"), "ok"),
    ]), id);
    let* () = wasTold("its author hears of the failure all the same", told,
      ["failed empty:rejected", "ok away:enter"]);
    Store.dispose();
    let* _ = wait("that scope is released", s => s.active == 0);
    resolve();
  };

  let run = () => {
    let* () = inOrder();
    let* () = together();
    let* () = apart();
    let* () = sameKey();
    let* () = atOnce();
    movedOn();
  };

  type storage;
  external storage: storage = "indexedDB";
  [@mel.set] external setOpen: (storage, (. string, int) => unit) => unit = "open";
  [@mel.scope "Reflect"] external restore: (storage, string) => bool = "deleteProperty";

  /* The browser saves nothing, so what is unsent is only in memory. */
  let unsaved = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    setOpen(storage, (. _, _) => failwith("no storage"));
    module Store = (val create("test.unsaved"));
    let told = ref([]);
    let _ = Store.Events.listen(listener(told));
    let _ = Store.hydrateStore();
    let first = expectRejection(Store.dispatchForMutation("empty:first"));
    let* _ = expect("an action that is not saved", id, [|"select empty", "empty:first over empty"|]);
    let burst = Array.init(8, n => "away:" ++ string_of_int(n));
    let pending = all(burst->Js.Array.map(~f=action => Store.dispatchForMutation(action)));
    let* rejected = first;
    let id = id + 1;
    let* s = expect("it goes out from the next scope, and a burst stays in order", id,
      [|"select away", "select empty", "empty:first over empty"|]
      |> and_(burst->Js.Array.map(~f=action => action ++ " over away")));
    let replies = burst->Js.Array.map(~f=action => Mixed.reply("away", idOf(s, id, action), "ok"));
    let* () = send(~frame=Mixed.batch([
      saved("away"), saved("empty"), Mixed.reply("empty", idOf(s, id, "empty:first"), "ok"),
      ...Array.to_list(replies),
    ]), id);
    let* _ = pending;
    check(rejected, "the caller of an action that is not saved still waits");
    let* () = wasTold("the page hears of the burst", told,
      Array.to_list(burst->Js.Array.map(~f=action => "ok " ++ action)));
    Store.dispose();
    restore(storage, "open")->ignore;
    let* _ = wait("the last scope released", s => s.active == 0);
    resolve();
  };

  module Reads = {
    type ledger;
    type read;
    [@mel.scope "IDBObjectStore"] external ledger: ledger = "prototype";
    [@mel.get] external read: ledger => read = "getAll";
    [@mel.set] external setRead: (ledger, read) => unit = "getAll";
    external failing: ((. unit) => unit) => read = "%identity";
    /* Reading a whole ledger fails this often. Returns how to end that. */
    let fail = times => {
      let works = read(ledger);
      let restore = () => setRead(ledger, works);
      let left = ref(times);
      setRead(ledger, failing((. ()) => {
        decr(left);
        if (left^ == 0) {restore()};
        failwith("The ledger cannot be read");
      }));
      restore;
    };

    type request = {mutable onerror: unit => unit};
    external hanging: ((. unit) => request) => read = "%identity";
    /* The next read of a whole ledger takes until this is called, and fails. */
    let hang = () => {
      let works = read(ledger);
      let request = {onerror: () => ()};
      setRead(ledger, hanging((. ()) => {
        setRead(ledger, works);
        request;
      }));
      () => request.onerror();
    };
  };

  let unreliable = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let store = "test.unreliable";
    let* older = seed(~store, ~identity=me, "older:write");
    /* It works again after that. */
    let _restore = Reads.fail(2);
    module Store = (val create(store));
    let _ = Store.hydrateStore();
    let newer = Store.dispatchForMutation("empty:newer");
    let* s = expect("a read that fails twice lets no newer action go first", id,
      [|"select empty", "select older", "older:write over older", "empty:newer over empty"|]);
    let* () = send(~frame=Mixed.batch([
      saved("empty"), saved("older"), Mixed.reply("older", older, "ok"),
      Mixed.reply("empty", idOf(s, id, "empty:newer"), "ok"),
    ]), id);
    let* () = newer;

    /* The page moves on while the ledger is still being read. */
    let* again = seed(~store, ~identity=me, "older:again");
    let restore = Reads.fail(1000);
    let* () = send(id);
    let id = id + 1;
    let* _ = expect("it cannot read the ledger", id, [|"select empty"|]);
    Store.dispatch("away:moved");
    restore();
    let id = id + 1;
    let sent = [|"select away", "select older", "older:again over older", "away:moved over away"|];
    let* _ = expect("the next scope reads it anew", id, sent);
    let after = Store.dispatchForMutation("away:after");
    let* s = expect("nothing holds up a new action there", id,
      sent |> and_([|"away:after over away"|]));
    let* () = send(~frame=Mixed.batch([
      saved("away"), saved("older"), Mixed.reply("older", again, "ok"),
      Mixed.reply("away", idOf(s, id, "away:moved"), "ok"),
      Mixed.reply("away", idOf(s, id, "away:after"), "ok"),
    ]), id);
    let* () = after;

    /* A read that does not end holds up a new action, but only for a while. */
    let fail = Reads.hang();
    let start = Js.Date.now();
    let* () = send(id);
    let id = id + 1;
    let* _ = expect("this read does not end", id, [|"select away"|]);
    let patient = Store.dispatchForMutation("away:patient");
    let* s = expect(~ms=8000., "a new action goes out all the same", id,
      [|"select away", "away:patient over away"|]);
    check(Js.Date.now() -. start >= 5000., "a new action does not wait for the read");
    fail();
    let* () = send(~frame=Mixed.batch([
      saved("away"), Mixed.reply("away", idOf(s, id, "away:patient"), "ok"),
    ]), id);
    let* () = patient;

    /* A read from before a reconnect ends after it, when another tab has settled
       an action that is on its way here. */
    let* slow = seed(~store, ~identity=me, "slow:write");
    let fail = Reads.hang();
    let* () = send(id);
    let id = id + 1;
    let* _ = expect("this read takes long", id, [|"select away"|]);
    let* () = send(id);
    let id = id + 1;
    let sent = [|"select away", "select slow", "slow:write over slow"|];
    let* _ = expect("the next connection reads again", id, sent);
    let* row = StoreActionLedger.get(~storeName=store, ~id=slow, ());
    let row: StoreActionLedger.t = {...Option.get(row), status: "acked"};
    let* () = StoreActionLedger.put(~storeName=store, row);
    fail();
    /* Long enough for another try. */
    let* () = sleep(400);
    let* () = send(~frame=Mixed.batch([
      saved("away"), saved("slow"), Mixed.reply("slow", slow, "ok"),
    ]), id);
    let* _ = expect(~left=[|"slow"|], "only the newer read counts", id, sent);

    let left = expectRejection(Store.dispatchForMutation("empty:left"));
    let id = id + 1;
    let* _ = expect("an action that is saved", id, [|"select empty", "empty:left over empty"|]);
    let restore = Reads.fail(1000);
    let next = Store.dispatchForMutation("away:next");
    let* rejected = left;
    let id = id + 1;
    let* s = expect("without the ledger, what the page remembers goes out in order", id,
      [|"select away", "select empty", "empty:left over empty", "away:next over away"|]);
    let* () = send(~frame=Mixed.batch([
      saved("away"), saved("empty"), Mixed.reply("empty", idOf(s, id, "empty:left"), "ok"),
      Mixed.reply("away", idOf(s, id, "away:next"), "ok"),
    ]), id);
    let* () = next;
    check(rejected, "the caller of an action that is left still waits");
    Store.dispose();
    restore();
    let* _ = wait("its scopes released", s => s.active == 0);
    resolve();
  };

  /* A listener fails as the next scope opens, so the store does not read the
     ledger there. A read that was cut off before holds up no new action. */
  let cutOff = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let fail = Reads.hang();
    module Store = (val create("test.cut-off"));
    let told = ref([]);
    let reaction = ref(() => ());
    let _ = Store.Events.listen(listener(~reaction, told));
    let _ = Store.hydrateStore();
    let* _ = expect("the first scope reads the ledger", id, [|"select empty"|]);
    reaction := (() => failwith("This listener fails"));
    Store.dispatch("away:moved");
    let id = id + 1;
    let* _ = wait("the next scope is open", s =>
      said(s, id)->Js.Array.includes(~value="select away"));
    Store.dispatch("away:next");
    let* s = wait("a new action goes out there", s =>
      said(s, id)->Js.Array.includes(~value="away:next over away"));
    fail();
    let* () = send(~frame=Mixed.batch([
      saved("away"), Mixed.reply("away", idOf(s, id, "away:next"), "ok"),
    ]), id);
    let* () = wasTold("the page hears of it", told, ["ok away:next"]);
    Store.dispose();
    let* _ = wait("the next scope is released", s => s.active == 0);
    resolve();
  };

  let storageFails = () => {
    let* () = unsaved();
    let* () = unreliable();
    cutOff();
  };

  module Clock = {
    type date;
    type now = (. unit) => float;
    external date: date = "Date";
    [@mel.get] external now: date => now = "now";
    [@mel.set] external setNow: (date, now) => unit = "now";
    /* Sets the clock forward. Returns how to set it back. */
    let skip = ms => {
      let real = now(date);
      setNow(date, (. ()) => real(. ()) +. ms);
      () => setNow(date, real);
    };
  };

  /* Another scope can have the channel of the open one. A shared connection asks
     for it once more if the answer is there already. */
  let sameChannel = (~owner=?, ()) => {
    let* before = stats();
    let id = before.upgrades + 1;
    let store = "test.channel";
    let* twin = seed(~store, ~identity=me, ~channel="empty", "twin:write");
    module Store = (val create(~owner?, store));
    let told = ref([]);
    let _ = Store.Events.listen(listener(told));
    let view = Store.hydrateStore();
    let sent = [|"select empty", "twin:write over empty"|];

    /* The server refuses it at first, and so it has not looked at the action. */
    let* _ = expect("it goes over the open channel", id, sent);
    let* () = send(~frame=Mixed.batch([Mixed.reply("empty", twin, "error"), saved("empty")]), id);
    let* _ = wait("the channel is open later", _ => view.value == "empty:saved");
    let* () = haveStatus(~store, "an action over a refused channel", "syncing", [|twin|]);

    /* This time it accepts the channel before the ledger has been read. */
    let _restore = Reads.fail(2);
    let* () = send(id);
    let id = id + 1;
    let* _ = expect("the channel is open first", id, [|"select empty"|]);
    let* () = send(~frame=saved("empty"), id);
    let more = Option.is_some(owner) ? [|"select empty"|] : [||];
    let* _ = expect("the action follows", id, more |> and_(sent));
    let* () = send(~frame=Mixed.reply("empty", twin, "error"), id);
    let* () = wasTold("then an error is about the action", told, ["failed twin:write"]);
    let* () = haveStatus(~store, "a rejected action", "failed", [|twin|]);
    Store.dispose();
    Option.iter(Owner.retire, owner);
    let* _ = wait("the channel is released", s => s.active == 0);
    resolve();
  };

  /* The server accepts only some of the other scopes. */
  let refused = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    let* locked = seed(~identity=me, "locked:write");
    let* later = seed(~identity=me, "later:write");
    module Store = (val create(name));
    let told = ref([]);
    let _ = Store.Events.listen(listener(told));
    let _ = Store.hydrateStore();
    let tried = [|
      "select empty", "select locked", "locked:write over locked", "select later", "later:write over later",
    |];

    /* Dream answers a write with an error if it has refused the scope. */
    let* _ = expect("two other scopes", id, tried);
    let* () = send(~frame=Mixed.batch([saved("empty"), Mixed.reply("locked", locked, "error")]), id);
    let* _ = expect(~left=[|"locked"|], "the refused one is left", id, tried);
    let* () = haveStatus("a refused scope keeps its action", "syncing", [|locked|]);

    /* The edge transport closes the connection instead, with 1008 or 1012. */
    let close = (~answers=[], code, id) => {
      let* () = answers == [] ? resolve() : send(~frame=Mixed.batch(List.map(saved, answers)), id);
      send(~code, id);
    };
    let rec again = (expected, id, closes) =>
      switch (closes) {
      | [] => resolve(id)
      | [close, ...rest] =>
        let* () = close(id);
        let* _ = expect("it is tried again", id + 1, expected);
        again(expected, id + 1, rest);
      };
    let answers = ["empty"];
    let* id = again(tried, id, [
      id => send(id),
      close(1012),            /* before it has answered even for the open scope */
      close(~answers, 1006),  /* the network has failed */
      close(~answers, 1013),  /* busy */
      close(~answers, 1008),
      close(~answers, 1012),
    ]);
    let* () = close(~answers, 1012, id);
    let id = id + 1;
    let tried = [|"select empty", "select later", "later:write over later"|];
    let* _ = expect("only the refused scope is left alone", id, tried);

    /* An action can be the reason as well, after an answer for its scope. */
    let spoil = close(~answers=["empty", "later"], 1012);
    let* id = again(tried, id, [spoil, spoil]);
    let* last = seed(~identity=me, "last:write");
    let* () = spoil(id);
    let id = id + 1;
    let sent = [|"select empty", "select last", "last:write over last"|];
    let* _ = expect("an action that ends every connection is left alone", id, sent);

    /* Only what happens in a row counts. */
    let spoil = close(~answers=["empty", "last"], 1012);
    let* id = again(sent, id, [spoil, spoil]);
    let* () = send(~frame=Mixed.batch([saved("empty"), saved("last"), Mixed.reply("last", last, "ok")]), id);
    let* _ = expect(~left=[|"last"|], "the rest goes on", id, sent);
    let* second = seed(~identity=me, "last:again");
    let* () = send(id);
    let id = id + 1;
    let sent = [|"select empty", "select last", "last:again over last"|];
    let* _ = expect("the scope has another action", id, sent);
    let* id = again(sent, id, [spoil]);

    /* A refusal ends with the store that has got it. */
    Store.dispose();
    let* _ = wait("the store is gone", s => s.active == 0);
    let _ = Store.hydrateStore();
    let id = id + 1;
    let others = [|"select later", "later:write over later", "select last", "last:again over last"|];
    let sent = [|"select empty", "select locked", "locked:write over locked"|] |> and_(others);
    let* _ = expect("a new mount tries all of them again", id, sent);
    let* id = again(sent, id, [close(~answers, 1012), close(~answers, 1012)]);
    let* () = close(~answers, 1012, id);
    let id = id + 1;
    let* _ = expect("the first one is left alone again", id, [|"select empty"|] |> and_(others));

    /* Nor does it last for ever: it can have had another reason. */
    let* () = send(id);
    let* _ = wait("the connection ends", s => s.active == 0);
    let restore = Clock.skip(300000.);
    let id = id + 1;
    let* _ = expect("it is tried again after five minutes", id, sent);
    /* What was before that no longer counts. */
    let* id = again(sent, id, [close(~answers, 1012)]);
    let* () = send(~frame=Mixed.batch([
      saved("empty"), saved("locked"), saved("later"), saved("last"),
      Mixed.reply("locked", locked, "ok"), Mixed.reply("later", later, "ok"), Mixed.reply("last", second, "ok"),
    ]), id);
    let* _ = expect(~left=[|"locked", "later", "last"|], "all of them are left", id, sent);
    Store.dispose();
    let* _ = wait("refused scopes released", s => s.active == 0);
    restore();
    check(told^ == [], "the page heard of other scopes: " ++ String.concat(", ", told^));
    haveStatus("what was refused is done now", "acked", [|locked, later, second|]);
  };

  let refusals = () => {
    let* () = sameChannel();
    let* () = sameChannel(~owner=owner(), ());
    refused();
  };
};

/* The server sends each part of a stream once. */
module Streams = {
  open StoreOwnerTest;

  /* What the store already had of a stream, for each part that came. */
  let had = ref([]);
  let create = () =>
    StoreBuilder.buildSynced(
      StoreBuilder.make()
      |> StoreBuilder.withSchema({
           emptyState: "home",
           reduce: (~state as _, ~action) => action,
           makeStore: (~state, ~derive as _=?, ()) => {value: state},
         })
      |> StoreBuilder.withJson(
           ~state_of_json=string_of_json,
           ~state_to_json=string_to_json,
           ~action_of_json=string_of_json,
           ~action_to_json=string_to_json,
         )
      |> StoreBuilder.withSync(
           ~storeName="test.streams",
           ~scopeKeyOfState=state => state,
           ~timestampOfState=_ => 0.,
           ~setTimestamp=(~state, ~timestamp as _) => state,
           ~transport={
             subscriptionOfState: state => Some(state),
             encodeSubscription: channel => channel,
             eventUrl: "/_events",
             baseUrl: "",
           },
           ~decodePatch=_ => None,
           ~updateOfPatch=((), state) => state,
           ~streams=
             Some({
               decodeStreamEvent: StoreJson.tryDecode(string_of_json),
               emptyStreamingState: "",
               reduceStream: (text, part) => {
                 had := had^ @ [text];
                 text ++ part;
               },
               reconcilePatch: (_, text) => text,
             }),
           (),
         )
    );

  let tell = (id, channel, parts) => {
    let frame = (kind, payload) =>
      {|{"type":"|} ++ kind ++ {|","channel":"|} ++ channel ++ {|","payload":"|} ++ payload ++ {|"}|};
    send(
      ~frame=Mixed.batch([frame("snapshot", channel), ...List.map(frame("custom"), parts)]),
      id,
    );
  };
  let expect = (label, texts) => {
    let* _ = wait(label, _ => List.length(had^) >= List.length(texts));
    check(had^ == texts, label ++ ": " ++ String.concat(", ", had^));
    had := [];
    resolve();
  };

  let run = () => {
    let* before = stats();
    let id = before.upgrades + 1;
    module Store = (val create());
    let _ = Store.hydrateStore();
    let* _ = wait("the first connection", s => selects(s, id) == [|"home"|]);
    let* () = tell(id, "home", ["one ", "two "]);
    let* () = expect("the parts of a stream follow each other", ["", "one "]);

    let* () = send(id);
    let id = id + 1;
    let* _ = wait("the next connection", s => selects(s, id) == [|"home"|]);
    let* () = tell(id, "home", ["four "]);
    let* () = expect("a stream ends with its connection", [""]);

    Store.dispatch("away");
    let id = id + 1;
    let* s = wait("another scope", s =>
      selects(s, id) == [|"away"|] && Array.length(frames(s, id, "mutation")) == 1
    );
    let* () = send(~frame=Mixed.reply("away", Mixed.idOf(s, id, "mutation", 0), "ok"), id);
    let* () = tell(id, "away", ["five "]);
    let* () = expect("and with its scope", [""]);
    Store.dispose();
    let* _ = wait("the last connection is released", s => s.active == 0);
    resolve();
  };
};

switch (mode) {
| "#owner" | "#session-review" | "#sessions" | "#mixed" | "#review" | "#visibility"
| "#scopes" | "#storage" | "#refusals" | "#streams" =>
  (switch (mode) {
   | "#owner" => StoreOwnerTest.transport()
   | "#review" => Mixed.review()
   | "#sessions" => Mixed.sessions()
   | "#session-review" => Mixed.sessionReview()
   | "#visibility" => Mixed.visibility()
   | "#scopes" => Scopes.run()
   | "#storage" => Scopes.storageFails()
   | "#refusals" => Scopes.refusals()
   | "#streams" => Streams.run()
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
