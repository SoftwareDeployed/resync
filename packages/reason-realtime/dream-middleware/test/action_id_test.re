module Fixture = Middleware_behavior_test;
module J = Yojson.Basic;

let v7 = "019ebb8d-9185-74d6-a7b7-ed347907b650";
let v4 = "550e8400-e29b-41d4-a716-446655440000";

let frame = id =>
  J.to_string(`Assoc([
    ("type", `String("mutation")),
    ("subscription", `String("scope")),
    ("actionId", id),
    ("action", `Assoc([("kind", `String("save"))])),
  ]));

let receive = (runtime, id) => {
  let replies = ref([]);
  let closed = ref(false);
  Middleware.handle_message_with_io(
    runtime, Fixture.request, ["scope"], frame(id),
    ~send=message => {
      replies := [message, ...replies^];
      Lwt.return_unit;
    },
    ~close=() => {
      closed := true;
      Lwt.return_unit;
    },
    ~subscribe=_ => Alcotest.fail("Unexpected subscribe"),
    ~unsubscribe=_ => Alcotest.fail("Unexpected unsubscribe"),
  )
  |> Lwt_main.run
  |> ignore;
  (closed^, replies^);
};

let reject = () => {
  let dbCalls = ref(0);
  let app = Fixture.make_runtime(
    ~resolve_subscription=(_, _) => Alcotest.fail("Unexpected edge resolution"),
    ~use_db=(_, _) => {
      incr(dbCalls);
      Lwt.return(Mutation_result.Ack(Ok(())));
    },
    Fixture.Fake_adapter.create(()),
  );
  let runtime: Middleware.t = {
    ...app,
    validate_mutation: Some((_, _) => Alcotest.fail("Unexpected validation")),
  };
  let error = Middleware.ack_message(
    ~channel="scope", ~action_id="", ~status="error",
    ~error="Invalid mutation frame: actionId must be a valid UUID", (),
  );
  let invalid = [
    `Null, `Int(42), `String(""), `String("not-a-uuid"),
    `String(v7 ++ ":1"), `String(v7 ++ "\n"), `String(" " ++ v7),
    `String("019ebb8d918574d6a7b7ed347907b650"),
    `String("019ebb8d_9185-74d6-a7b7-ed347907b650"),
    `String("019ebb8d-9185-74d6-a7b7-ed347907b65g"),
    `String("019ebb8d-9185-94d6-a7b7-ed347907b650"),
    `String("019ebb8d-9185-74d6-77b7-ed347907b650"),
    `String("00000000-0000-0000-0000-000000000000"),
  ];
  List.iter(id => {
    let (closed, replies) = receive(runtime, id);
    Alcotest.check(Alcotest.bool, "invalid frame closes", true, closed);
    Alcotest.check(Alcotest.(list(string)), "no reflected key", [error], replies);
    let response = Fixture.edge_request(runtime, frame(id));
    Alcotest.check(Alcotest.bool, "invalid edge frame", true, Dream.status(response) == `Bad_Request);
  }, invalid);
  Alcotest.check(Alcotest.int, "no database access", 0, dbCalls^);
};

let accept = () => {
  let calls = ref([]);
  let runtime = Fixture.make_runtime(
    ~handle_mutation_without_db=(_, _, ~action_id, ~mutation_name as _, _) => {
      calls := [action_id, ...calls^];
      Lwt.return(Mutation_result.Ack(Ok(())));
    },
    Fixture.Fake_adapter.create(()),
  );
  List.iter(id => {
    let (closed, replies) = receive(runtime, `String(id));
    let ack = Middleware.ack_message(~channel="scope", ~action_id=id, ~status="ok", ());
    Alcotest.check(Alcotest.bool, "valid frame stays open", false, closed);
    Alcotest.check(Alcotest.(list(string)), "ack echoes spelling", [ack], replies);
  }, [String.uppercase_ascii(v7), v7, v4]);
  Alcotest.check(Alcotest.(list(string)), "one execution per UUID", [v4, v7], calls^);
};

let suite = (
  "actionId",
  [
    Alcotest.test_case("reject malformed keys before handlers and storage", `Quick, reject),
    Alcotest.test_case("accept v4 and v7, normalizing only for execution", `Quick, accept),
  ],
);
