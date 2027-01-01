/* Executed in Chromium. Inspect frames at the other end of real upgrades. */
open Js.Promise;
open Melange_json.Primitives;
module Owner = RealtimeClientMultiplexed.Owner;
module Mux = RealtimeClientMultiplexed.Multiplexed;
module Socket = RealtimeClient.Socket;
let (let*) = (promise, f) => then_(f, promise);

type frame = {id: int, frame: StoreJson.json};
type stats = {commits: int, upgrades: int, active: int, probes: int, openings: int, frames: array(frame)};
type response;
external fetch: string => Js.Promise.t(response) = "fetch";
external post: (string, {. "method": string, "body": string}) => Js.Promise.t(response) = "fetch";
[@mel.send] external json: response => Js.Promise.t(stats) = "json";
type event;
[@mel.new] external event: string => event = "Event";
[@mel.new] external message: (string, {. "data": string}) => event = "MessageEvent";
[@mel.scope "window"] external wake: event => unit = "dispatchEvent";
[@mel.send] external emit: (WebSocket.t, event) => unit = "dispatchEvent";

let stats = () => fetch("/stats") |> then_(json);
let sleep = ms => Js.Promise.make((~resolve, ~reject as _) =>
  Socket.setTimeout(() => {let value = (); resolve(. value)}, ms)->ignore
);
let wait = (~ms=4000., label, predicate) => {
  let deadline = Js.Date.now() +. ms;
  let rec poll = () => {
    let* snapshot = stats();
    if (predicate(snapshot)) {resolve(snapshot)}
    else if (Js.Date.now() > deadline) {
      let recent = snapshot.frames->Js.Array.filter(~f=f => f.id == snapshot.upgrades)
        ->Js.Array.map(~f=f => StoreJson.requiredField(~json=f.frame, ~fieldName="type", ~decode=string_of_json));
      reject(Failure(label ++ ": upgrades=" ++ string_of_int(snapshot.upgrades)
        ++ " active=" ++ string_of_int(snapshot.active) ++ " frames=" ++ String.concat(",", Array.to_list(recent))));
    }
    else {let* () = sleep(25); poll()};
  };
  poll();
};
let field = (json, name) => Option.bind(StoreJson.field(json, name), StoreJson.tryDecode(string_of_json));
let frames = (stats, id, kind) => stats.frames->Js.Array.filter(~f=f =>
  f.id == id && field(f.frame, "type") == Some(kind)
);
let selects = (stats, id) => frames(stats, id, "select")->Js.Array.map(~f=f =>
  Option.get(field(f.frame, "subscription"))
);
let send = (~frame=?, ~code=?, id) => {
  let body = StoreJson.stringify(x => x, StoreJson.Object.make(dict => {
    StoreJson.Object.setInt(dict, "id", id);
    Option.iter(StoreJson.Object.setString(dict, "frame"), frame);
    Option.iter(StoreJson.Object.setInt(dict, "code"), code);
  }));
  post("/send", {"method": "POST", "body": body}) |> then_(_ => resolve());
};
let check = (ok, reason) => if (!ok) {failwith(reason)};
let owner = (~eventUrl="/_events", ()) => Owner.make(~eventUrl, ~baseUrl="", ());
let idle = (mux: Mux.t) =>
  switch (mux.owner.phase) {
  | Idle
  | Closed => Hashtbl.length(mux.owner.pendingAcks) == 0
  | _ => false
  };
let live = (mux: Mux.t) =>
  switch (mux.owner.phase) {
  | Open(live) => live
  | _ => failwith("the connection is not open")
  };
let waiting = (mux: Mux.t) =>
  switch (mux.owner.phase) {
  | Waiting(_) => true
  | _ => false
  };
/* The server was not ready and is asked again in a moment. */
let probing = (mux: Mux.t) =>
  switch (mux.owner.phase) {
  | Connecting({nextProbe: Some(_), _}) => true
  | _ => false
  };

/* The request that asks whether the server is ready. */
[@mel.get] external aborted: Socket.signal => bool = "aborted";
let readiness = (mux: Mux.t) =>
  switch (mux.owner.phase) {
  | Connecting({controller, _}) => Socket.signal(controller)
  | _ => failwith("the connection is not opening")
  };

/* The timers of this page that still run. A phase gives up its timers when it
   ends, so none is left once every connection has been released. */
module Timers = {
  type window;
  type start = (. (unit => unit), int) => int;
  type stop = (. int) => unit;
  external window: window = "window";
  [@mel.get] external timeout: window => start = "setTimeout";
  [@mel.get] external interval: window => start = "setInterval";
  [@mel.get] external clear: window => stop = "clearTimeout";
  [@mel.set] external onTimeout: (window, start) => unit = "setTimeout";
  [@mel.set] external onInterval: (window, start) => unit = "setInterval";
  [@mel.set] external onClearTimeout: (window, stop) => unit = "clearTimeout";
  [@mel.set] external onClearInterval: (window, stop) => unit = "clearInterval";

  let running: Js.Set.t(int) = Js.Set.make();
  let ended = id => running->Js.Set.delete(~value=id)->ignore;
  let watch = () => {
    let timeout = timeout(window);
    let interval = interval(window);
    let clear = clear(window);
    onTimeout(window, (. callback, ms) => {
      let id = ref(0);
      id := timeout(. () => {
        ended(id^);
        callback();
      }, ms);
      running->Js.Set.add(~value=id^)->ignore;
      id^;
    });
    onInterval(window, (. callback, ms) => {
      let id = interval(. callback, ms);
      running->Js.Set.add(~value=id)->ignore;
      id;
    });
    let stop = (. id) => {
      ended(id);
      clear(. id);
    };
    onClearTimeout(window, stop);
    onClearInterval(window, stop);
  };
  let none = () => Array.length(Js.Set.toArray(running)) == 0;
};

let subscribe = (~channel, ~recovery=RealtimeClient.Automatic, ~onOpen=?, ~onClose=?,
  ~onRegistered=?, ~patch=_ => (), ~ack=(_, _, _) => (), mux) =>
  Mux.subscribeChecked(~channel, ~recovery, ~onOpen?, ~onClose?, ~onRegistered?,
    ~onPatch=(~payload, ~timestamp as _) => {patch(payload); true;},
    ~onSnapshot=_ => true, ~onAck=ack, mux);

let rejected = f =>
  try {f()->ignore; false} { | Invalid_argument(_) => true };

/* The answer to a question that the page has only just asked. */
let sessionChecked = (~changed) =>
  Socket.sessionChecked(~changed, ~losses=Socket.losses());

let transport = () => {
  Timers.watch();
  let first = owner();
  let mux = Owner.borrow(first);
  let action = string_to_json("write");
  let actionId = UUID.make();
  check(!Mux.sendAction(~actionId, ~action, mux) && Array.length(mux.pending) == 0, "legacy queue");
  let opens = ref(0);
  let closes = ref(0);
  let manual = ref(0);
  let patches = ref(0);
  let acks = ref([||]);
  let ack = (origin, id, status, _) =>
    acks := (acks^)->Js.Array.concat(~other=[|(origin, id, status)|]);
  let a = subscribe(~channel="one", ~ack=ack("one"), ~onOpen=() => incr(opens), ~onClose=() => incr(closes),
    ~patch=_ => incr(patches), mux);
  let* _ = wait("first select", s => selects(s, 1) == [|"one"|]);
  let installed = ref(false);
  let hot = ref(false);
  let b = subscribe(~channel="two", ~recovery=Manual, ~ack=ack("two"),
    ~onRegistered=_ => installed := true, ~onOpen=() => hot := installed^,
    ~onClose=() => incr(manual), mux);
  check(hot^ && Mux.sendMutation(~subscription=a, ~actionId, ~action, mux)
    && Mux.sendCommand(~subscription=b, ~actionId, ~sequence=1, ~action, mux), "hot subscribe or same UUID");
  let* sent = wait("command", s => Array.length(frames(s, 1, "command")) == 1);
  check(sent.upgrades == 1 && selects(sent, 1) == [|"one", "two"|]
    && field(sent.frames[0].frame, "type") == Some("ping")
    && Array.length(frames(sent, 1, "mutation")) == 1, "wire multiplexing");
  let reply = (channel, status) => {|{"type":"ack","channel":"|} ++ channel
    ++ {|","status":"|} ++ status ++ {|","actionId":"|} ++ String.uppercase_ascii(actionId) ++ {|"}|};
  let patch = {|{"type":"patch","channel":"one","payload":{}}|};
  let previous = Option.get(Socket.websocket(mux.owner));
  live(mux).lastPong = Js.Date.now() -. 16000.;
  let* () = send(~frame="broken", 1);
  let* () = send(~frame={|{"type":"ponG"}|}, 1);
  let* () = send(~frame={|{"type":"batch","messages":[null,|} ++ reply("other", "error")
    ++ "," ++ reply("two", "error") ++ "," ++ reply("two", "ok") ++ "," ++ reply("one", "ok")
    ++ "," ++ patch ++ "]}", 1);
  let* _ = wait("batch", _ => patches^ == 1);
  check(acks^ == [|("two", actionId, "error"), ("one", actionId, "ok")|], "ack routing");
  let released = subscribe(~channel="released", ~ack=ack("released"), mux);
  check(Mux.sendMutation(~subscription=released, ~actionId, ~action, mux), "disposed write");
  Mux.unsubscribe(mux, released);
  let uuidChannel = UUID.make();
  let uuid = subscribe(~channel=String.uppercase_ascii(uuidChannel), ~ack=ack("uuid"), mux);
  check(Mux.sendMutation(~subscription=uuid, ~actionId, ~action, mux), "uuid write");
  let* () = send(~frame=reply("released", "error"), 1);
  let* () = send(~frame=reply(uuidChannel, "ok"), 1);
  let* _ = wait("uuid channel", _ => Array.length(acks^) >= 3);
  check(Array.length(acks^) == 3 && (acks^)[2] == ("uuid", actionId, "ok"), "disposed ack");
  wake(event("pageshow"));
  check(manual^ == 1 && closes^ == 1 && Socket.websocket(mux.owner) == None, "timeout before close");
  Mux.unsubscribe(mux, uuid);
  let* next = wait("automatic reconnect", s => selects(s, 2) == [|"one"|]);
  emit(previous, message("message", {"data": patch}));
  emit(previous, event("error"));
  emit(previous, event("close"));
  let* () = send(~frame=patch, 2);
  let* _ = wait("peer still usable", _ => patches^ >= 2);
  check(next.upgrades == 2 && opens^ == 2 && patches^ == 2 && closes^ == 1 && manual^ == 1,
    "late callback or manual reconnect");
  let second = owner();
  let peer = Owner.borrow(second);
  let c = subscribe(~channel="one", peer);
  let* _ = wait("isolated scope", s => s.active == 2 && s.upgrades == 3);
  Mux.unsubscribe(mux, a);
  check(idle(mux) && !idle(peer), "last release");
  let* () = send(3);
  let* _ = wait("backoff", _ => waiting(peer));
  Mux.unsubscribe(peer, c);
  check(idle(peer) && Timers.none(), "backoff leaked");
  let d = subscribe(~channel="fresh", mux);
  let* _ = wait("later borrow", s => selects(s, 4) == [|"fresh"|]);
  Mux.unsubscribe(mux, d);
  Owner.retire(first);
  Owner.retire(second);
  let retryOwner = owner(~eventUrl="/retry/_events", ());
  let retry = Owner.borrow(retryOwner);
  let e = subscribe(~channel="retry", retry);
  let* before = wait("readiness", s => s.probes > 0 && probing(retry));
  Mux.unsubscribe(retry, e);
  let stalledOwner = owner(~eventUrl="/stall/_events", ());
  let stalled = Owner.borrow(stalledOwner);
  let f = subscribe(~channel="opening", stalled);
  let* _ = wait("opening", s => s.openings == 1);
  Mux.unsubscribe(stalled, f);
  check(idle(retry) && idle(stalled) && Timers.none(), "readiness/opening cleanup");
  let expired = ref(0);
  let _ = subscribe(~channel="manual", ~recovery=Manual, ~onClose=() => incr(expired), stalled);
  let* final = wait(~ms=18000., "stalled handshake", _ => expired^ == 1);
  check(final.probes == before.probes && final.openings == 2 && final.upgrades == 4
    && final.active == 0 && idle(stalled), "late retry or manual reopening: probes "
    ++ string_of_int(before.probes) ++ "/" ++ string_of_int(final.probes)
    ++ ", openings " ++ string_of_int(final.openings) ++ ", upgrades " ++ string_of_int(final.upgrades)
    ++ ", active " ++ string_of_int(final.active) ++ ", idle " ++ string_of_bool(idle(stalled)));
  let ended = ref(0);
  let _ = subscribe(~channel="again", ~onClose=() => incr(ended), retry);
  check(retry.owner.readyDelay == 250, "fresh owner readiness backoff");
  let _ = subscribe(~channel="again", ~onClose=() => incr(ended), stalled);
  let* _ = wait("retirement in progress", s => s.openings == 3 && probing(retry));
  Owner.retire(retryOwner);
  Owner.retire(stalledOwner);
  check(ended^ == 2 && idle(retry) && idle(stalled) && Timers.none(),
    "opening and readiness retirement");
  /* The browser has another session. What comes back by itself connects
     again; a private seat would not, so its connection stays as it is. */
  let listed = owner();
  let seated = owner();
  let list = Owner.borrow(listed);
  let seat = Owner.borrow(seated);
  let _ = subscribe(~channel="list", list);
  let _ = subscribe(~channel="seat", ~recovery=Manual, seat);
  let _ = subscribe(~channel="beside", seat);
  let* before = wait("two connections", s => s.active == 2);
  let kept = Socket.websocket(seat.owner);
  sessionChecked(~changed=true);
  let* again = wait("a new connection", s =>
    s.upgrades == before.upgrades + 1 && selects(s, before.upgrades + 1) == [|"list"|]
  );
  check(again.active == 2 && Socket.websocket(seat.owner) === kept, "the wrong connection opened again");
  let current = Socket.websocket(list.owner);
  sessionChecked(~changed=false);
  check(Socket.websocket(list.owner) === current, "connected again without a reason");
  /* An owner that nobody has used yet has nothing to lose. */
  Mux.disconnect(Mux.make(~eventUrl="/_events", ~baseUrl=""));
  sessionChecked(~changed=false);
  check(Socket.websocket(list.owner) === current, "an unused owner counts as a lost connection");
  /* Nor does one that opens for a store that comes later. */
  let added = owner();
  let later = Owner.borrow(added);
  let _ = subscribe(~channel="later", later);
  let* _ = wait("a later store", s => s.active == 3);
  let other = Socket.websocket(later.owner);
  sessionChecked(~changed=false);
  check(Socket.websocket(later.owner) === other, "closed one that opened as a known user");
  /* One is lost. The session may have ended, and nothing says which of the
     others opened after that. */
  let* () = send(before.upgrades + 1);
  let* _ = wait("a lost connection", s => s.upgrades == before.upgrades + 3 && s.active == 3);
  let current = Socket.websocket(list.owner);
  sessionChecked(~changed=false);
  check(Socket.websocket(list.owner) !== current, "kept a connection that had been lost");
  check(Socket.websocket(later.owner) !== other, "kept one beside the lost one");
  check(Socket.websocket(seat.owner) === kept, "closed a private seat");
  let* _ = wait("both again", s => s.upgrades == before.upgrades + 5 && s.active == 3);
  let current = Socket.websocket(list.owner);
  sessionChecked(~changed=false);
  check(Socket.websocket(list.owner) === current, "connected again twice for one loss");
  /* One is lost after the page has asked. The answer may be older than that. */
  let losses = Socket.losses();
  let* () = send(before.upgrades + 5);
  let* _ = wait("a loss meanwhile", s => s.upgrades == before.upgrades + 6 && s.active == 3);
  let current = Socket.websocket(list.owner);
  Socket.sessionChecked(~changed=false, ~losses);
  check(Socket.websocket(list.owner) === current, "connected again for an answer that may be older");
  sessionChecked(~changed=false);
  check(Socket.websocket(list.owner) !== current, "an answer that may be older settled the loss");
  let* _ = wait("both once more", s => s.upgrades == before.upgrades + 8 && s.active == 3);
  let current = Socket.websocket(list.owner);
  Socket.sessionChecked(~changed=false, ~losses);
  sessionChecked(~changed=false);
  check(Socket.websocket(list.owner) === current, "an older answer brought a settled loss back");
  Owner.retire(added);
  Owner.retire(listed);
  Owner.retire(seated);
  check(idle(list) && idle(seat) && Array.length(Js.Set.toArray(Socket.subscribed)) == 0,
    "a released connection is remembered");
  /* The end of one connection can change the next one. Here somebody takes a
     seat on it, which has to stay. */
  let* _ = wait("no connection", s => s.active == 0);
  let first = owner();
  let second = owner();
  let leaving = Owner.borrow(first);
  let staying = Owner.borrow(second);
  let closed = ref(0);
  let lost = ref(0);
  let _ = subscribe(~channel="first", ~onClose=() => {
    incr(closed);
    if (closed^ == 1) {
      let _ = subscribe(~channel="late seat", ~recovery=Manual, ~onClose=() => incr(lost), staying);
      ();
    };
  }, leaving);
  let _ = subscribe(~channel="second", staying);
  let* _ = wait("two connections again", s => s.active == 2);
  let kept = Socket.websocket(staying.owner);
  sessionChecked(~changed=true);
  check(closed^ == 1, "the first connection was not closed");
  check(Socket.websocket(staying.owner) === kept && lost^ == 0, "closed a seat that was taken meanwhile");
  Owner.retire(first);
  Owner.retire(second);
  /* A connection that becomes manual while it waits is not opened again. */
  let own = Mux.make(~eventUrl="/_events", ~baseUrl="");
  let _ = subscribe(~channel="own", own);
  let request = readiness(own);
  let* _ = wait("an owner of its own", s => selects(s, s.upgrades) == [|"own"|]);
  check(aborted(request), "the readiness request outlives the handshake");
  Mux.disconnect(own);
  check(waiting(own), "a lost connection is not tried again");
  Mux.setManual(own);
  check(idle(own), "a manual connection is tried again");
  check(rejected(() => subscribe(~channel="own", own)), "a closed manual owner is used again");
  Mux.dispose(own);
  check(Timers.none(), "a timer outlived its connection");
  resolve();
};
