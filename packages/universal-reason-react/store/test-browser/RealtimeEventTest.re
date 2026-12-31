/* Exercise the actual channel router with a held handshake. Only outbound
   text writes are mocked; the mounted fixture also reconnects in Chromium. */
module Mux = RealtimeClientMultiplexed.Multiplexed;
module Socket = RealtimeClient.Socket;

/* Opens a connection without any network. It takes frames if there is a
   [send]. */
[@mel.obj]
external fakeSocket:
  (~readyState: int, ~send: string => unit, ~close: unit => unit, unit) => WebSocket.t = "";
let openOn = (~send=?, state: Socket.multiplexed_state) => {
  Socket.disposeState(state);
  let now = Js.Date.now();
  let live: Socket.live = {
    wire: {
      socket: fakeSocket(
        ~readyState=Option.is_some(send) ? 1 : 0,
        ~send=Option.value(send, ~default=_ => ()),
        ~close=() => (), (),
      ),
      unlisten: () => (),
    },
    ping: Socket.setInterval(() => (), 60000),
    lastPing: now,
    lastPong: now,
  };
  state.phase = Open(live);
  live;
};

let make = () => {
  let mux = Mux.make(~eventUrl="/_events", ~baseUrl="https://test.invalid");
  openOn(mux.owner)->ignore;
  mux;
};

let id = "019ebb8d-9185-74d6-a7b7-ed347907b650";
let other = "550e8400-e29b-41d4-a716-446655440000";
let frame = (~channel="room", ~revision=?, ~timestamp=1., kind, eventId) =>
  StoreJson.Object.make(dict => {
    open StoreJson.Object;
    setString(dict, "type", kind);
    setString(dict, "channel", channel);
    setString(dict, "actionId", "019ebb8d-9185-74d6-a7b7-ed347907b651");
    Option.iter(setString(dict, "eventId"), eventId);
    Option.iter(setFloat(dict, "revision"), revision);
    setFloat(dict, "timestamp", timestamp);
    setString(dict, "payload", "same");
  }) |> StoreJson.stringify(v => v);

let batch = messages => {|{"type":"batch","messages":[|} ++ String.concat(",", messages) ++ "]}";

let subscribe = (~channel="table:room", ~patch, ~custom=_ => (), ~snapshot=_ => (), mux) =>
  Mux.subscribe(
    ~channel, ~updatedAt=12., ~onPatch=(~payload, ~timestamp as _) => patch(payload),
    ~onCustom=custom, ~onMedia=custom, ~onSnapshot=snapshot, ~onAck=(_, _, _) => (),
    mux,
  );

let delivery = () => {
  let mux = make();
  let peer = make();
  let count = (mux, channel) => {
    let log = ref("");
    let note = (kind, _) => log := log^ ++ kind;
    let handle = subscribe(
      ~channel, ~patch=note("p"), ~custom=note("c"), ~snapshot=note("s"), mux,
    );
    (handle, log);
  };
  let (first, a) = count(mux, "table:room");
  let (_, b) = count(mux, "query:room");
  let (_, c) = count(mux, "table:elsewhere");
  let (_, d) = count(peer, "table:room");
  let cache = QueryCache.make();
  QueryCache.setConnectionHandle(~t=cache, Some(mux));
  let (_, release) = QueryCache.subscribe(~t=cache, ~key="items", ~channel="query:room", ());
  let entry = QueryCache.getOrCreateEntry(~t=cache, ~key="items", ());
  let receive = Socket.receiveFrame(mux.owner);
  let patch = frame("patch", Some(id));
  let duplicate = frame(~timestamp=99., "patch", Some(String.uppercase_ascii(id)));
  let next = frame("patch", Some(other));
  let chunk = frame("custom", Some(UUID.make()));
  let legacy = frame("custom", None);
  let media = frame("media", Some(id));
  let snapshot = frame("snapshot", Some(id));
  receive(batch([patch, duplicate, chunk, chunk]));
  let queryOnce = entry.lastUpdated == 1. && Option.is_some(entry.resyncTimeoutId);
  receive(batch([duplicate, chunk, next, batch([next, patch])]));
  release();
  receive(batch([legacy, legacy, media, media, snapshot, snapshot, patch]));
  receive(frame(~channel="elsewhere", "patch", Some(id)));
  Socket.receiveFrame(peer.owner, patch);
  Mux.unsubscribe(mux, first);
  let (_, fresh) = count(mux, "table:room");
  /* A bad entry cannot poison the UUID or suppress the rest of a batch. */
  receive(batch([frame("patch", Some("malformed")), patch, duplicate]));
  let nested = {|{"type":"patch","channel":"room","payload":{"type":"patch","eventId":"|}
    ++ other ++ {|","id":1}}|};
  receive(batch([nested, nested]));
  Mux.dispose(mux);
  Mux.dispose(peer);
  BrowserTestUtils.assertTrue(
    ~label="One event per listener, independent queries, channels, scopes and lifetimes",
    queryOnce && a^ == "pcpccccss" && b^ == a^ && c^ == "p" && d^ == "p" && fresh^ == "pp",
    ~details=String.concat(" / ", [a^, b^, c^, d^, fresh^]),
  );
};

let revisions = () => {
  let mux = make();
  let receive = Socket.receiveFrame(mux.owner);
  let writes = ref([||]);
  let send = frame => writes := (writes^)->Js.Array.concat(~other=[|frame|]);
  let log = ref("");
  let note = (kind, _) => log := log^ ++ kind;
  let _ = subscribe(~patch=note("p"), ~custom=note("c"), ~snapshot=note("s"), mux);
  let _ = subscribe(~patch=_ => (), mux);
  openOn(~send, mux.owner)->ignore;
  let snapshot = n => frame(~revision=n, "snapshot", None);
  let patch = n => frame(~revision=n, "patch", Some(UUID.make()));
  let base = 2147483647.;
  receive(snapshot(base));
  let first = patch(base +. 1.);
  receive(batch([first, first, patch(base), snapshot(base)]));
  let gap = patch(base +. 3.);
  receive(batch([gap, gap, patch(base +. 4.), patch(base +. 2.)]));
  let requested = writes^ == [|RealtimeClient.selectFrameString("table:room", 0.)|];
  receive(snapshot(base +. 3.));
  receive(frame(~revision=base +. 4., "custom", Some(id)));
  receive(snapshot(base +. 4.));
  receive(batch([gap, patch(base +. 5.)]));
  Mux.dispose(mux);
  BrowserTestUtils.assertTrue(
    ~label="Gaps request a fresh snapshot; stale reads and skipped patches cannot regress state",
    requested && log^ == "spcsp",
    ~details=log^,
  );
};

let eviction = () => {
  let mux = make();
  let count = ref(0);
  let handle = subscribe(~patch=_ => incr(count), mux);
  let receive = Socket.receiveFrame(mux.owner);
  let first = frame("patch", Some(id));
  receive(first);
  for (_ in 1 to RealtimeEventWindow.capacity - 1) {
    receive(frame("patch", Some(UUID.make())));
  };
  receive(first);
  let full = count^ == RealtimeEventWindow.capacity;
  receive(frame("patch", Some(other)));
  receive(first);
  receive(first);
  Mux.unsubscribe(mux, handle);
  Mux.dispose(mux);
  BrowserTestUtils.assertTrue(
    ~label="A full window evicts oldest first; duplicate deliveries do not displace entries",
    full && count^ == RealtimeEventWindow.capacity + 2,
    ~details=string_of_int(count^),
  );
};
