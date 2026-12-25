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

let make = (~name, ~policy=?, ~channel, ()) =>
  StoreBuilder.buildSynced(
    StoreBuilder.make()
    |> StoreBuilder.withSchema({
         emptyState: "empty",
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
         ~policy?,
         ~storeName=name,
         ~scopeKeyOfState=_ => scope,
         ~timestampOfState=_ => 0.,
         ~setTimestamp=(~state, ~timestamp as _) => state,
         ~transport={
           subscriptionOfState: _ => Some(channel),
           encodeSubscription: value => value,
           eventUrl: "/_events",
           baseUrl: "",
         },
         ~decodePatch=_ => None,
         ~updateOfPatch=(_, state) => state,
         ~streams=(None: option(StoreRuntimeTypes.streamsConfig(unit, unit, unit))),
         ~emptyStreamingState=(),
         (),
       )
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

switch (mode) {
| "#owner" =>
  StoreOwnerTest.transport()
  |> then_(() => {report(body, "Owner checks passed"); resolve()})
  |> catch(error => {
       report(body, "Owner failure: " ++ Js.String.make(error));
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
