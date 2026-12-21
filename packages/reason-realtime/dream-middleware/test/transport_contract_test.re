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
    Alcotest.test_case("legacy and JSON frames", `Quick, frames),
    Alcotest.test_case("both transports validate before execution", `Quick, validation),
    Alcotest.test_case("concurrent edge and socket rejection replay", `Quick, concurrent),
    Alcotest.test_case("NoAck, retry and one post-ack effect", `Quick, no_ack),
    Alcotest.test_case("first and last listener transitions", `Quick, membership),
  ],
);
