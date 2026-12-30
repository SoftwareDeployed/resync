/* The same mutation must have the same business outcome on the edge and
   on a live socket. Keep these tests at the transport boundary. */
open Lwt.Syntax;
module F = Middleware_behavior_test;
module Json = Yojson.Basic;

let socket = (runtime, message, ~on_send=_ => (), ()) => {
  let replies = ref([]);
  let closed = ref(false);
  let* channels = Middleware.handle_message_with_io(
    runtime, F.request, ["scope", "other"], message,
    ~send=message => {
      on_send(message);
      replies := [message, ...replies^];
      Lwt.return_unit;
    },
    ~close=() => {closed := true; Lwt.return_unit;},
    ~subscribe=_ => Alcotest.fail("unexpected subscribe"),
    ~unsubscribe=_ => Alcotest.fail("unexpected unsubscribe"),
  );
  Alcotest.(check(list(string), "channels unchanged", ["scope", "other"], channels));
  Lwt.return((closed^, List.rev(replies^)));
};

let frame = n =>
  Printf.sprintf(
    {|{"type":"mutation","subscription":"scope","actionId":"%s","action":{"kind":"save"}}|},
    F.action_id(n),
  );

let edge = (runtime, body) => {
  let token = String.make(48, 'a');
  let request = Dream.request(~method_=`POST, ~headers=[("X-Resync-Edge-Token", token)], body);
  Edge_transport.handle(runtime, ~token, request);
};

let check_edge = (response, ack, ~snapshot) => {
  let* body = Dream.body(response);
  let data = Json.from_string(body);
  Alcotest.(check(string, "same ack", ack, Json.to_string(Json.Util.member("ack", data))));
  Alcotest.(check(bool, "snapshot only on success", snapshot, Json.Util.member("snapshot", data) != `Null));
  Lwt.return_unit;
};

let frames = () => {
  let runtime = F.make_runtime(F.Fake_adapter.create());
  let check = (message, expected) => {
    let (closed, replies) = Lwt_main.run(socket(runtime, message, ()));
    Alcotest.(check(bool, "keep socket open", false, closed));
    Alcotest.(check(list(string), message, expected, replies));
  };
  check("ping", [Middleware.pong_message]);
  check({|{ "extra":true, "type" : "ping" }|}, [Middleware.pong_message]);
  check({|{"type":"unknown"}|}, []);
  check({|{"type":"select","subscription":1}|}, []);
  check({|{"type":"media"}|}, []);
  check("{", [Middleware.ack_message(
    ~channel="scope", ~action_id="", ~status="error", ~error="Unknown message", (),
  )]);
};

let private_frame = () => {
  let runtime = F.make_runtime(F.Fake_adapter.create());
  let body = {|{"type":"attach","credential":"private-test-secret"}|};
  let (input, output) = Unix.pipe();
  flush(stderr);
  let saved = Unix.dup(Unix.stderr);
  Unix.dup2(output, Unix.stderr);
  Unix.close(output);
  let logs = Unix.in_channel_of_descr(input);
  let captured = Fun.protect(
    ~finally=() => close_in(logs),
    () => {
      Fun.protect(
        ~finally=() => {
          flush(stderr);
          Unix.dup2(saved, Unix.stderr);
          Unix.close(saved);
        },
        () => ignore(Lwt_main.run(socket(runtime, body, ()))),
      );
      In_channel.input_all(logs);
    },
  );
  Alcotest.(check(bool, "no attach credential in receive logs", false,
    String.includes(~affix="private-test-secret", captured)));
};

let mutation_routing = () => {
  let calls = ref(0);
  let runtime = F.make_runtime(
    ~handle_mutation_without_db=(_, _, ~action_id as _, ~mutation_name as _, _) => {
      incr(calls);
      Lwt.return(Mutation_result.Ack(Ok(())));
    },
    F.Fake_adapter.create(),
  );
  let write = (n, target) => {
    let message = Printf.sprintf(
      {|{"type":"mutation","channel":%s,"actionId":"%s","action":{"kind":"save"}}|},
      target, F.action_id(n),
    );
    Lwt_main.run(socket(runtime, message, ()));
  };
  let ack = (n, channel) => Middleware.ack_message(
    ~channel, ~action_id=F.action_id(n), ~status="ok", (),
  );
  let check = Alcotest.(check(pair(bool, list(string))));
  check("origin, not the most recent select", (false, [ack(60, "other")]), write(60, {|"other"|}));
  check("same receipt, reply to retrying channel", (false, [ack(60, "scope")]), write(60, {|"scope"|}));
  check("legacy write", (false, [ack(61, "scope")]), Lwt_main.run(socket(runtime, frame(61), ())));
  let rejected = Middleware.ack_message(
    ~channel="absent", ~action_id=F.action_id(62), ~status="error", ~error="Not subscribed", (),
  );
  check("unknown channel never falls back", (false, [rejected]), write(62, {|"absent"|}));
  List.iter(target => {
    let (closed, _) = write(63, target);
    Alcotest.(check(bool, "invalid channel is not a legacy write", true, closed));
  }, ["null", "42", {|""|}]);
  let malformed = Printf.sprintf(
    {|{"type":"mutation","channel":"other","actionId":"%s","action":{}}|}, F.action_id(63),
  );
  let error = Middleware.ack_message(
    ~channel="other", ~action_id=F.action_id(63), ~status="error",
    ~error="Invalid mutation frame: missing kind", (),
  );
  check("missing kind rejects on origin", (true, [error]), Lwt_main.run(socket(runtime, malformed, ())));
  let forwarded = channel => F.edge_request(runtime, Printf.sprintf(
    {|{"type":"mutation","actionId":"%s","subscription":"other","channel":"%s","action":{"kind":"save"}}|},
    F.action_id(64), channel,
  ));
  Alcotest.(check(bool, "edge rejects mismatched channel", true, Dream.status(forwarded("scope")) == `Bad_Request));
  Lwt_main.run(check_edge(forwarded("other"), ack(64, "other"), ~snapshot=true));
  Alcotest.(check(int, "only selected writes reached the handler once", 3, calls^));
};

let validation = () => {
  let checks = ref(0);
  let runtime = F.make_runtime(
    ~validate_mutation=(_, _) => {incr(checks); Lwt.return(Error("denied"));},
    ~handle_mutation_without_db=(_, _, ~action_id as _, ~mutation_name as _, _) =>
      Alcotest.fail("denied action executed"),
    F.Fake_adapter.create(),
  );
  let ack = Middleware.ack_message(
    ~channel="scope", ~action_id=F.action_id(51), ~status="error", ~error="denied", (),
  );
  let (closed, replies) = Lwt_main.run(socket(runtime, frame(51), ()));
  Alcotest.(check(bool, "business rejection stays open", false, closed));
  Alcotest.(check(list(string), "first channel", [ack], replies));
  Lwt_main.run({
    let* response = edge(runtime, frame(51));
    check_edge(response, ack, ~snapshot=false);
  });
  Alcotest.(check(int, "validated per request", 2, checks^));
};

let concurrent = () => {
  let calls = ref(0);
  let (gate, release) = Lwt.wait();
  let runtime = F.make_runtime(
    ~handle_mutation_without_db=(_, _, ~action_id as _, ~mutation_name as _, _) => {
      incr(calls);
      gate;
    },
    F.Fake_adapter.create(),
  );
  let ack = Middleware.ack_message(
    ~channel="scope", ~action_id=F.action_id(52), ~status="error", ~error="conflict", (),
  );
  Lwt_main.run({
    let first = socket(runtime, frame(52), ());
    let duplicate = edge(runtime, frame(52));
    Alcotest.(check(bool, "edge awaits result", true, Lwt.is_sleeping(duplicate)));
    Lwt.wakeup_later(release, Mutation_result.Ack(Error("conflict")));
    let* (_, replies) = first;
    Alcotest.(check(list(string), "same rejection", [ack], replies));
    let* response = duplicate;
    let* () = check_edge(response, ack, ~snapshot=false);
    let* replay = edge(runtime, frame(52));
    check_edge(replay, ack, ~snapshot=false);
  });
  Alcotest.(check(int, "one execution", 1, calls^));
};

let concurrent_commit = cancel_original => {
  let calls = ref(0);
  let effects = ref(0);
  let order = ref([]);
  let (gate, release) = Lwt.task();
  let runtime = F.make_runtime(
    ~handle_mutation_without_db=(_, _, ~action_id as _, ~mutation_name as _, _) => {
      incr(calls);
      let* () = gate;
      Lwt.return(Mutation_result.Ack_after_commit(() => {
        incr(effects);
        order := ["effect", ...order^];
        Lwt.return_unit;
      }));
    },
    F.Fake_adapter.create(),
  );
  let request = frame(54);
  let ack = Middleware.ack_message(~channel="scope", ~action_id=F.action_id(54), ~status="ok", ());
  Lwt_main.run({
    let first = socket(runtime, request, ~on_send=_ => order := ["ack", ...order^], ());
    let retry = edge(runtime, request);
    let abandoned = socket(runtime, request, ());
    Lwt.cancel(abandoned);
    if (cancel_original) {Lwt.cancel(first)};
    Alcotest.(check(bool, "commit gate survives cancellation", true, Lwt.is_sleeping(gate)));
    Alcotest.(check(bool, "original is still running", true, Lwt.is_sleeping(first)));
    Alcotest.(check(bool, "edge awaits original", true, Lwt.is_sleeping(retry)));
    Lwt.wakeup_later(release, ());
    let* () = cancel_original ? Lwt.return_unit : {
      let* (_, replies) = first;
      Alcotest.(check(list(string), "original ack", [ack], replies));
      Lwt.return_unit;
    };
    let* response = retry;
    let* () = check_edge(response, ack, ~snapshot=true);
    let* (_, replay) = socket(runtime, request, ());
    Alcotest.(check(list(string), "later replay", [ack], replay));
    Lwt.return_unit;
  });
  Alcotest.(check(int, "one execution", 1, calls^));
  Alcotest.(check(int, "only the original gets the effect", 1, effects^));
  if (!cancel_original) {
    Alcotest.(check(list(string), "original acknowledgement before effect", ["ack", "effect"], List.rev(order^)));
  };
};

let bounded_replay = () => {
  let calls = ref(0);
  let runtime = Middleware.create(
    ~adapter=Adapter.pack((module F.Fake_adapter), F.Fake_adapter.create()),
    ~resolve_subscription=(_, selection) => Lwt.return_some(selection),
    ~load_snapshot=(_, _) => Lwt.return("{}"),
    ~memory_receipt_capacity=1,
    ~memory_receipt_ttl=3600.,
    ~handle_mutation_without_db=(_, _, ~action_id as _, ~mutation_name as _, _) => {
      incr(calls);
      Lwt.return(Mutation_result.Ack(Ok(())));
    },
    (),
  );
  let send = n => ignore(Lwt_main.run(socket(runtime, frame(n), ())));
  send(56);
  send(56);
  Alcotest.(check(int, "retained unscoped key replays", 1, calls^));
  send(57);
  send(56);
  Alcotest.(check(int, "evicted unscoped key executes again", 3, calls^));
};

let runtime_receipts = () => {
  let calls = ref(0);
  let make = () => F.make_runtime(
    ~handle_mutation_without_db=(_, _, ~action_id as _, ~mutation_name as _, _) => {
      incr(calls);
      if (calls^ == 1) {
        Lwt.return(Mutation_result.NoAck);
      } else if (calls^ == 2) {
        Lwt.fail_with("handler failed");
      } else {
        Lwt.return(Mutation_result.Ack(Ok(())));
      };
    },
    F.Fake_adapter.create(),
  );
  let first = make();
  let send = runtime => snd(Lwt_main.run(socket(runtime, frame(55), ())));
  Alcotest.(check(list(string), "NoAck releases claim", [], send(first)));
  let error = Middleware.ack_message(
    ~channel="scope", ~action_id=F.action_id(55), ~status="error",
    ~error=Printexc.to_string(Failure("handler failed")), (),
  );
  Alcotest.(check(list(string), "retry can fail", [error], send(first)));
  Alcotest.(check(list(string), "failure retained", [error], send(first)));
  let ok = Middleware.ack_message(~channel="scope", ~action_id=F.action_id(55), ~status="ok", ());
  Alcotest.(check(list(string), "other runtime is independent", [ok], send(make())));
  Alcotest.(check(int, "handler count", 3, calls^));
};

let no_ack = () => {
  let calls = ref(0);
  let order = ref([]);
  let record = value => order := [value, ...order^];
  let runtime = F.make_runtime(
    ~use_db=Test_db.use_unused,
    ~handle_mutation=(_, _, ~db as _, ~action_id as _, ~mutation_name as _, _) => {
      incr(calls);
      Lwt.return(calls^ == 1 ? Mutation_result.NoAck :
        Mutation_result.Ack_after_commit(() => {record("effect"); Lwt.return_unit;}));
    },
    F.Fake_adapter.create(),
  );
  let ack = Middleware.ack_message(~channel="scope", ~action_id=F.action_id(53), ~status="ok", ());
  Lwt_main.run({
    let* response = edge(runtime, frame(53));
    Alcotest.(check(bool, "no invented success", true, Dream.status(response) == `Internal_Server_Error));
    let* (_, replies) = socket(runtime, frame(53), ~on_send=_ => record("ack"), ());
    Alcotest.(check(list(string), "retry permitted", [ack], replies));
    let* duplicate = edge(runtime, frame(53));
    check_edge(duplicate, ack, ~snapshot=true);
  });
  Alcotest.(check(int, "one retry", 2, calls^));
  Alcotest.(check(list(string), "ack before one effect", ["ack", "effect"], List.rev(order^)));
};

let membership = () => {
  let adapter = F.Fake_adapter.create();
  let departures = ref([]);
  let registered = ref(true);
  let runtime = F.make_runtime(
    ~load_snapshot=(_, channel) => {
      registered := registered^ && Hashtbl.mem(adapter.subscriptions, channel);
      Lwt.return("{}");
    },
    ~handle_disconnect=(_, channel) => {
      departures := [channel, ...departures^];
      Lwt.return_unit;
    },
    adapter,
  );
  let a = F.make_test_websocket();
  let b = F.make_test_websocket();
  let subscribe = ws =>
    Alcotest.(check(option(string), "subscribed", Some("room"),
      Lwt_main.run(Middleware.subscribe_websocket(runtime, F.request, ws, "room"))));
  let detach = ws => Lwt_main.run(Middleware.detach_websocket(runtime, ws));
  subscribe(a);
  let listener = Hashtbl.find(adapter.subscriptions, "room");
  subscribe(b);
  subscribe(a);
  Alcotest.(check(bool, "register before every snapshot", true, registered^));
  Alcotest.(check(bool, "single listener", true, listener === Hashtbl.find(adapter.subscriptions, "room")));
  detach(a);
  Alcotest.(check(list(string), "other subscriber remains", [], adapter.unsubscribed^));
  detach(b);
  detach(b);
  Alcotest.(check(list(string), "last listener once", ["room"], adapter.unsubscribed^));
  Alcotest.(check(list(string), "disconnect once", ["room"], departures^));
};

let suite = (
  "transport contracts",
  [
    Alcotest.test_case("private attach frames stay out of logs", `Quick, private_frame),
    Alcotest.test_case("legacy and JSON frames", `Quick, frames),
    Alcotest.test_case("route mutation replies to a selected channel", `Quick, mutation_routing),
    Alcotest.test_case("both transports validate before execution", `Quick, validation),
    Alcotest.test_case("concurrent edge and socket rejection replay", `Quick, concurrent),
    Alcotest.test_case("concurrent retries do not repeat commit effects", `Quick, () => concurrent_commit(false)),
    Alcotest.test_case("cancelling the original preserves commit", `Quick, () => concurrent_commit(true)),
    Alcotest.test_case("unscoped replay ends at configured capacity", `Quick, bounded_replay),
    Alcotest.test_case("runtime-local retries and exception replay", `Quick, runtime_receipts),
    Alcotest.test_case("NoAck, retry and one post-ack effect", `Quick, no_ack),
    Alcotest.test_case("first and last listener transitions", `Quick, membership),
  ],
);
