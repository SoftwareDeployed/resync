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
let send = (~frame=?, id) => {
  let body = StoreJson.stringify(x => x, StoreJson.Object.make(dict => {
    StoreJson.Object.setInt(dict, "id", id);
    Option.iter(StoreJson.Object.setString(dict, "frame"), frame);
  }));
  post("/send", {"method": "POST", "body": body}) |> then_(_ => resolve());
};
let check = (ok, reason) => if (!ok) {failwith(reason)};
let owner = (~eventUrl="/_events", ()) => Owner.make(~eventUrl, ~baseUrl="", ());
let idle = (mux: Mux.t) => {
  let s = mux.owner;
  s.websocket == None && s.probe.canceled && s.probe.timer == None && s.openingTimeoutId == None
  && s.pingIntervalId == None && s.reconnectTimeoutId == None && Hashtbl.length(s.pendingAcks) == 0;
};
let subscribe = (~channel, ~recovery=RealtimeClient.Automatic, ~onOpen=?, ~onClose=?,
  ~onRegistered=?, ~patch=_ => (), ~ack=(_, _, _) => (), mux) =>
  Mux.subscribeChecked(~channel, ~recovery, ~onOpen?, ~onClose?, ~onRegistered?,
    ~onPatch=(~payload, ~timestamp as _) => {patch(payload); true;},
    ~onSnapshot=_ => true, ~onAck=ack, mux);

let rejected = f =>
  try {f()->ignore; false} { | Invalid_argument(_) => true };

let transport = () => {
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
  let ack = (id, status, _) => acks := (acks^)->Js.Array.concat(~other=[|(id, status)|]);
  let a = subscribe(~channel="one", ~ack, ~onOpen=() => incr(opens), ~onClose=() => incr(closes),
    ~patch=_ => incr(patches), mux);
  let* _ = wait("first select", s => selects(s, 1) == [|"one"|]);
  let installed = ref(false);
  let hot = ref(false);
  let b = subscribe(~channel="two", ~recovery=Manual, ~ack,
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
  let previous = Option.get(mux.owner.websocket);
  mux.owner.connectionState.last_pong = Js.Date.now() -. 16000.;
  let* () = send(~frame="broken", 1);
  let* () = send(~frame={|{"type":"batch","messages":[null,|} ++ reply("other", "error")
    ++ "," ++ reply("two", "error") ++ "," ++ reply("two", "ok") ++ "," ++ reply("one", "ok")
    ++ "," ++ patch ++ "]}", 1);
  let* _ = wait("batch", _ => patches^ == 1);
  check(acks^ == [|(actionId, "error"), (actionId, "ok")|], "ack routing");
  wake(event("pageshow"));
  check(manual^ == 1 && closes^ == 1 && mux.owner.websocket == None, "timeout before close");
  let* next = wait("automatic reconnect", s => selects(s, 2) == [|"one"|]);
  emit(previous, message("message", {"data": patch}));
  emit(previous, event("error"));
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
  let* _ = wait("backoff", _ => peer.owner.reconnectTimeoutId != None);
  Mux.unsubscribe(peer, c);
  check(idle(peer), "backoff leaked");
  let d = subscribe(~channel="fresh", mux);
  let* _ = wait("later borrow", s => selects(s, 4) == [|"fresh"|]);
  Mux.unsubscribe(mux, d);
  Owner.retire(first);
  Owner.retire(second);
  let retry = Owner.borrow(owner(~eventUrl="/retry/_events", ()));
  let e = subscribe(~channel="retry", retry);
  let* before = wait("readiness", s => s.probes > 0 && retry.owner.probe.timer != None);
  Mux.unsubscribe(retry, e);
  let stalled = Owner.borrow(owner(~eventUrl="/stall/_events", ()));
  let f = subscribe(~channel="opening", stalled);
  let* _ = wait("opening", s => s.openings == 1);
  Mux.unsubscribe(stalled, f);
  check(idle(retry) && idle(stalled), "readiness/opening cleanup");
  let expired = ref(0);
  let _ = subscribe(~channel="manual", ~recovery=Manual, ~onClose=() => incr(expired), stalled);
  let* final = wait(~ms=18000., "stalled handshake", _ => expired^ == 1);
  check(final.probes == before.probes && final.openings == 2 && final.upgrades == 4
    && final.active == 0 && idle(stalled), "late retry or manual reopening: probes "
    ++ string_of_int(before.probes) ++ "/" ++ string_of_int(final.probes)
    ++ ", openings " ++ string_of_int(final.openings) ++ ", upgrades " ++ string_of_int(final.upgrades)
    ++ ", active " ++ string_of_int(final.active) ++ ", idle " ++ string_of_bool(idle(stalled)));
  resolve();
};
