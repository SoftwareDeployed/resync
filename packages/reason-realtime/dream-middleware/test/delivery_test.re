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

let suite = (
  "outbound delivery",
  [
    Alcotest.test_case("bounded FIFO with one drain", `Quick, batch),
    Alcotest.test_case("close cancels pending work", `Quick, stop),
    Alcotest.test_case("timeout and exception close the queue", `Quick, failed),
    Alcotest.test_case("multiplexed detach stops writes before cleanup", `Quick, detach),
    Alcotest.test_case("send failure and normal detach have distinct effects", `Quick, failed_member),
    Alcotest.test_case("duplicate detach accounting", `Quick, accounting),
  ],
);
