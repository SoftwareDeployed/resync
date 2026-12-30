/* Deterministic queue checks: capture scheduled work, don't sleep or open a socket. */
open Lwt.Syntax;
module D = Realtime_delivery;
module M = Realtime_membership;
module F = Middleware_behavior_test;
module C = Realtime_connection;

let batch = () => {
  let tasks = Queue.create();
  let writes = ref([]);
  let (blocked, release) = Lwt.wait();
  let q = D.create(
    ~schedule=task => Queue.add(task, tasks),
    ~write=payload => {
      writes := [payload, ...writes^];
      List.length(writes^) == 1 ? blocked : Lwt.return(`Sent);
    },
    ~on_failure=() => Alcotest.fail("unexpected failure"),
    (),
  );
  for (i in 0 to 50) {
    Lwt_main.run(D.enqueue(q, string_of_int(i)));
  };
  Alcotest.(check(int, "one scheduled drain", 1, Queue.length(tasks)));
  Alcotest.(check(list(string), "asynchronous delivery", [], writes^));
  let drain = Queue.take(tasks)();
  Lwt_main.run(D.enqueue(q, "51"));
  Alcotest.(check(int, "no parallel drain", 0, Queue.length(tasks)));
  Lwt.wakeup_later(release, `Sent);
  Lwt_main.run(drain);
  let numbers = msg => {
    let json = Yojson.Basic.from_string(msg);
    open Yojson.Basic.Util;
    Alcotest.(check(string, "batch envelope", "batch", to_string(member("type", json))));
    List.map(to_int, to_list(member("messages", json)));
  };
  Alcotest.(check(list(list(int)), "drop oldest and deliver in FIFO batches of 32",
    [List.init(32, i => i + 1), List.init(19, i => i + 33)],
    List.map(numbers, List.rev(writes^))));
  Lwt_main.run(D.enqueue(q, "52"));
  Lwt_main.run(Queue.take(tasks)());
  Alcotest.(check(string, "single message unwrapped", "52", List.hd(writes^)));
};

let stop = () => {
  let tasks = Queue.create();
  let q = D.create(
    ~schedule=task => Queue.add(task, tasks),
    ~write=_ => Alcotest.fail("sent after close"),
    ~on_failure=() => Alcotest.fail("unexpected failure"),
    (),
  );
  Lwt_main.run(D.enqueue(q, "{}"));
  D.close(q);
  Lwt_main.run(Queue.take(tasks)());
  Lwt_main.run(D.enqueue(q, "{}"));
  Alcotest.(check(int, "no new drain", 0, Queue.length(tasks)));
};

let failed = () => {
  let expired = D.send(~sleep=_ => Lwt.return_unit, _ => fst(Lwt.wait()), "{}");
  let broken = D.send(_ => Lwt.fail_with("write failed"), "{}");
  Alcotest.(check(bool, "timeout", true, Lwt_main.run(expired) == `Timeout));
  Alcotest.(check(bool, "error", true, Lwt_main.run(broken) == `Error));
  List.iter(outcome => {
    let tasks = Queue.create();
    let failures = ref(0);
    let q = D.create(
      ~schedule=task => Queue.add(task, tasks),
      ~write=_ => Lwt.return(outcome),
      ~on_failure=() => {incr(failures); Lwt.return_unit;},
      (),
    );
    Lwt_main.run(D.enqueue(q, "{}"));
    Lwt_main.run(Queue.take(tasks)());
    Lwt_main.run(D.enqueue(q, "{}"));
    Alcotest.(check(bool, "closed on failure", true, D.is_closed(q)));
    Alcotest.(check(int, "failure reported once", 1, failures^));
    Alcotest.(check(int, "no retries", 0, Queue.length(tasks)));
  }, [`Error, `Timeout]);
};

let registry = (adapter, tasks, write, ~handle_disconnect=None, ()) =>
  M.create(
    ~adapter=Adapter.pack((module F.Fake_adapter), adapter),
    ~handle_disconnect,
    ~make_delivery=(_, _, on_failure) =>
      D.create(~schedule=task => Queue.add(task, tasks), ~write, ~on_failure, ()),
  );

let subscribe = (registry, ws, channel) =>
  Lwt_main.run(M.subscribe(registry, ~connection_id=1, ~load_snapshot=_ => Lwt.return("{}"), ws, channel))
  |> ignore;

let rejection = () => {
  let tasks = Queue.create();
  let (blocked, release) = Lwt.wait();
  let writes = ref([]);
  let adapter = F.Fake_adapter.create();
  let membership = registry(adapter, tasks, payload => {
    writes := [payload, ...writes^];
    blocked;
  }, ());
  let base = F.make_runtime(adapter);
  let runtime: Middleware.t = {...base, membership};
  let ws = F.make_test_websocket();
  subscribe(membership, ws, "room");
  let handling = Middleware.handle_message(runtime, F.request, ws, 1, ["room"],
    {|{"type":"mutation","actionId":"bad","action":{"kind":"save"}}|});
  Alcotest.(check(bool, "wait for scheduled drain", true, Lwt.is_sleeping(handling)));
  let drain = Queue.take(tasks)();
  Alcotest.(check(bool, "wait for blocked writer", true, Lwt.is_sleeping(handling)));
  Lwt.wakeup_later(release, `Sent);
  Lwt_main.run(drain);
  ignore(Lwt_main.run(handling));
  let ack = Middleware.ack_message(~channel="room", ~action_id="", ~status="error",
    ~error="Invalid mutation frame: actionId must be a valid UUID", ());
  Alcotest.(check(bool, "rejection delivered with snapshot", true,
    String.includes(~affix=ack, List.hd(writes^))));
};

let identity = () => {
  let open Yojson.Basic.Util;
  let tasks = Queue.create();
  let writes = ref([]);
  let adapter = F.Fake_adapter.create();
  let channels = registry(adapter, tasks, payload => {
    writes := [Yojson.Basic.from_string(payload), ...writes^];
    Lwt.return(`Sent);
  }, ());
  let a = F.make_test_websocket();
  let b = F.make_test_websocket();
  subscribe(channels, a, "room");
  subscribe(channels, b, "room");
  let notify = Hashtbl.find(adapter.subscriptions, "room");
  let id = String.uppercase_ascii(F.action_id(80));
  let patch = Printf.sprintf({|{"type":"patch","eventId":"%s","revision":8,"id":42}|}, id);
  Lwt_main.run(notify(patch));
  Lwt_main.run(notify(patch));
  let emit = wrap => Lwt_main.run(M.broadcast_fn(channels, "room", wrap));
  let custom = () => Middleware.custom_event(`String("chunk"));
  let first = custom();
  emit(first);
  emit(first);
  emit(custom());
  emit((~channel as _, _) => {|{"type":"custom","channel":"room","payload":"old producer"}|});
  Lwt_main.run(notify({|{"type":"patch","id":42}|}));
  while (!Queue.is_empty(tasks)) {
    Lwt_main.run(Queue.take(tasks)());
  };
  let get_id = message => to_string(member("eventId", message));
  let check = json => switch (to_list(member("messages", json))) {
  | [snapshot, patch, retry, chunk, repeat, other, handwritten, legacy] =>
    Alcotest.(check(bool, "unidentified snapshot", true, member("eventId", snapshot) == `Null));
    Alcotest.(check(string, "source ID", id, get_id(patch)));
    Alcotest.(check(string, "same notification redelivered", id, get_id(retry)));
    Alcotest.(check(int, "patch revision", 8, to_int(member("revision", patch))));
    Alcotest.(check(int, "unchanged row ID", 42, to_int(member("id", member("payload", patch)))));
    Alcotest.(check(bool, "legacy adapter stays unkeyed", true, member("eventId", legacy) == `Null));
    let key = get_id(chunk);
    Alcotest.(check(string, "stable on retransmission", key, get_id(repeat)));
    Alcotest.(check(string, "stable across channels", key, get_id(Yojson.Basic.from_string(first(~channel="other", "")))));
    Alcotest.(check(bool, "equal payloads are distinct events", true, key != get_id(other)));
    let keys = [key, get_id(other), get_id(handwritten)];
    Alcotest.(check(bool, "valid producer UUIDs", true, List.for_all(UUID.isValidKey, keys)));
    keys;
  | _ => Alcotest.fail("expected one complete batch per subscriber")
  };
  switch (List.map(check, writes^)) {
  | [a, b] => Alcotest.(check(list(string), "one ID before fan-out", a, b))
  | _ => Alcotest.fail("expected two subscribers")
  };
};

let revisions = () => {
  let open Yojson.Basic.Util;
  let id = F.action_id(81);
  let render = Middleware.patch_event(~event_id=id, ~revision=9, `Int(22));
  let patch = Yojson.Basic.from_string(render(~channel="room", ""));
  Alcotest.(check(string, "explicit event ID", id, to_string(member("eventId", patch))));
  Alcotest.(check(int, "revision", 9, to_int(member("revision", patch))));
  Alcotest.check_raises("invalid supplied ID", Invalid_argument("eventId must be a valid UUID"),
    () => ignore(Middleware.custom_event(~event_id="bad", `Null, ~channel="room", "")));
  let current = F.make_runtime(
    ~load_snapshot=(_, _) => Lwt.return({|{"cursor":9}|}),
    F.Fake_adapter.create(),
  );
  let runtime: Middleware.t = {
    ...current,
    snapshot_revision: Some((~channel, data) =>
      channel == "room" ? Some(to_int(member("cursor", data))) : None
    ),
  };
  let response = F.edge_request(runtime, {|{"type":"select","subscription":"room"}|});
  let snapshot = member("snapshot", Yojson.Basic.from_string(Lwt_main.run(Dream.body(response))));
  Alcotest.(check(int, "edge snapshot revision", 9, to_int(member("revision", snapshot))));
  Alcotest.(check(int, "snapshot data intact", 9, to_int(member("cursor", member("payload", snapshot)))));
};

let detach = () => {
  let tasks = Queue.create();
  let adapter = F.Fake_adapter.create(~block_unsubscribe=true, ());
  let channels = registry(adapter, tasks, _ => Alcotest.fail("write during detach"), ());
  let ws = F.make_test_websocket();
  subscribe(channels, ws, "a");
  subscribe(channels, ws, "b");
  Alcotest.(check(int, "one queue for two channels", 1, Queue.length(tasks)));
  Lwt_main.run({
    let cleanup = M.detach(channels, ws);
    let* () = F.wait_until(() => adapter.unsubscribe_started^);
    let* () = Queue.take(tasks)();
    adapter.block_unsubscribe := false;
    Lwt.wakeup_later(Option.get(adapter.release_unsubscribe^), ());
    cleanup;
  });
  Alcotest.(check(int, "all memberships removed", 0, M.count(channels)));
};

let failed_member = () => {
  let tasks = Queue.create();
  let adapter = F.Fake_adapter.create();
  let channels = registry(adapter, tasks, _ => Lwt.return(`Error),
    ~handle_disconnect=Some((_, _) => Alcotest.fail("unexpected disconnect callback")), ());
  let ws = F.make_test_websocket();
  subscribe(channels, ws, "a");
  subscribe(channels, ws, "b");
  Lwt_main.run(Queue.take(tasks)());
  Lwt_main.run(M.detach(channels, ws));
  Alcotest.(check(int, "failed writer evicted everywhere", 0, M.count(channels)));
  Alcotest.(check(list(string), "failure doesn't run normal detach", [], adapter.unsubscribed^));
};

let accounting = () => {
  let before = C.active();
  let id = C.opened();
  let other = C.opened();
  C.detached(id);
  C.detached(id);
  Alcotest.(check(int, "only count one detach per connection", before + 1, C.active()));
  C.detached(other);
  Alcotest.(check(int, "release disconnected IDs", before, C.active()));
};

let strict = () => {
  let failed = ref(0);
  let q = D.create(~strict=true, ~schedule=_ => (), ~write=_ => Lwt.return(`Sent),
    ~on_failure=() => {incr(failed); Lwt.return_unit}, ());
  Lwt_main.run(D.enqueue(q, "terminal"));
  D.set_strict(q, false);
  for (_i in 1 to 51) {Lwt_main.run(D.enqueue(q, "ordinary"))};
  Alcotest.(check(int, "undrained terminal protected", 1, failed^));
  Alcotest.(check(bool, "overflow closed", true, D.is_closed(q)));
};

let lease = () => {
  module L = C.Lease;
  let clock = ref(0.);
  let expired = ref(0);
  let timers = Queue.create();
  let l = L.create(~now=() => clock^, ~sleep=_ => {
    let (t, wake) = Lwt.task();
    Queue.add(wake, timers);
    t;
  }, () => incr(expired));
  L.arm(l);
  clock := 10.;
  ignore(L.ping(l));
  clock := 15.;
  Lwt.wakeup(Queue.take(timers), ());
  Alcotest.(check(bool, "renewed", true, L.live(l)));
  clock := 24.;
  L.arm(l);
  ignore(L.live(l));
  clock := 25.;
  Alcotest.(check(bool, "buffered ping too late", false, L.ping(l)));
  L.disarm(l);
  Alcotest.(check(int, "traffic did not renew", 1, expired^));
};

let suite = (
  "outbound delivery",
  [
    Alcotest.test_case("strict overflow", `Quick, strict),
    Alcotest.test_case("transport lease", `Quick, lease),
    Alcotest.test_case("drain a rejection before closing", `Quick, rejection),
    Alcotest.test_case("bounded FIFO with one drain", `Quick, batch),
    Alcotest.test_case("patch and custom identities survive batching and fan-out", `Quick, identity),
    Alcotest.test_case("versioned patches and snapshot-only edge recovery", `Quick, revisions),
    Alcotest.test_case("close cancels pending work", `Quick, stop),
    Alcotest.test_case("timeout and exception close the queue", `Quick, failed),
    Alcotest.test_case("multiplexed detach stops writes before cleanup", `Quick, detach),
    Alcotest.test_case("send failure and normal detach have distinct effects", `Quick, failed_member),
    Alcotest.test_case("duplicate detach accounting", `Quick, accounting),
  ],
);
