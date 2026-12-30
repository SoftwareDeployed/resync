open Lwt.Syntax;
open Mutation_result;
open Guard_contract;
module Memory = In_memory_action_store;
module F = Middleware_behavior_test;
module Wire = Transport_contract_test;

let memory = () => {
  let now = ref(0.);
  let run = Memory.with_claim(Memory.create(~ttl=5., ~now=() => now^, ()));
  Lwt_main.run(exercise(
    ~first=run, ~second=run, ~blocked=() => Lwt.return_unit,
    ~effect=_ => Lwt.return_unit,
    ~expire=() => {now := 5.; Lwt.return_unit;},
  ));
  let effects = ref(0);
  let uncertain = () => {incr(effects); Lwt.return(NoAck);};
  let attempt = () => Lwt_main.run(write(run, 6, uncertain));
  expect("unknown memory outcome", NoAck, attempt());
  expect("unknown remains unknown", NoAck, attempt());
  check("do not repeat an uncertain effect", effects^ == 1);
};

let bounds = () => {
  let run = Memory.with_claim(Memory.create(~capacity=1, ()));
  let (pending, release) = Lwt.task();
  let first = write(run, 2, () => pending);
  let duplicate = write(run, 2, forbidden);
  Lwt.cancel(duplicate);
  expect("do not evict pending", NoAck, Lwt_main.run(write(run, 3, forbidden)));
  Lwt.wakeup(release, ok);
  expect("first completes", ok, Lwt_main.run(first));
  expect("pending protected", ok, Lwt_main.run(write(run, 2, forbidden)));
  let unknown = () => Lwt.fail_with("private data");
  expect("handler uncertainty", NoAck, Lwt_main.run(write(run, 3, unknown)));
  expect("no duplicate after exception", NoAck, Lwt_main.run(write(run, 3, forbidden)));
  expect("oldest evicted", ok, Lwt_main.run(write(run, 2, () => Lwt.return(ok))));
};

let cursor = () => {
  let run = Memory.with_claim(Memory.create(~capacity=4, ()));
  let session = G.cursor(~scope=alice, ~last_processed=0);
  let perform = (~scope=alice, n, action_id, handle) =>
    G.command(session, ~authorize=() => Lwt.return(Ok(scope)),
      ~action_id, ~sequence=n, ~action=payload, run, handle);
  for (n in 1 to 4100) {
    expect("advance", ok, Lwt_main.run(perform(n, id(n), () => Lwt.return(ok))));
  };
  expect("no rollover", Action_claim.unavailable, Lwt_main.run(perform(1, id(1), forbidden)));
  let bob = {...alice, principal: "bob"};
  expect("cannot inherit a cursor", Ack(Error("Not authorized for this session")),
         Lwt_main.run(perform(~scope=bob, 4100, id(4100), forbidden)));
  expect("unknown", NoAck, Lwt_main.run(perform(4101, id(4101), () => Lwt.return(NoAck))));
  expect("require authoritative recovery", Action_claim.unavailable,
         Lwt_main.run(perform(4101, id(4200), forbidden)));
};

let invalid = () => {
  let attempt = (action_id, action, authorize) =>
    Lwt_main.run(G.mutation(~authorize, ~action_id, ~mutation_name="save", ~action,
      (_, _) => failwith("unexpected lookup"), forbidden));
  expect("UUID before auth", Ack(Error("actionId must be a valid UUID")),
    attempt("not-a-key", payload, forbidden));
  let allow = () => Lwt.return(Ok(alice));
  expect("duplicate object member", Ack(Error("Invalid action")),
    attempt(id(2), Yojson.Basic.from_string({|{"x":{"a":1,"a":2}}|}), allow));
  expect("non-finite number", Ack(Error("Invalid action")), attempt(id(2), `Float(nan), allow));
};

let transport = () => {
  let access = ref(Ok(alice));
  let calls = ref(0);
  let validated = ref(0);
  let resolve = (_, ~channel, _) => {
    check("resolved subscription supplied to authorization", channel == "scope");
    Lwt.return(access^);
  };
  let runtime = Middleware.create(
    ~adapter=Adapter.pack((module F.Fake_adapter), F.Fake_adapter.create()),
    ~resolve_subscription=(_, selection) => Lwt.return_some(selection),
    ~load_snapshot=(_, _) => Lwt.return("{}"),
    ~authorize_action=resolve,
    ~validate_mutation=(_, _) => {incr(validated); Lwt.return(Ok(()));},
    ~handle_mutation_without_db=(_, _, ~action_id as _, ~mutation_name as _, _) => {
      incr(calls);
      Lwt.return(Ack(Error("original business result")));
    },
    (),
  );
  let frame = Wire.frame(92);
  let ack = error =>
    Middleware.ack_message(~channel="scope", ~action_id=id(92), ~status="error", ~error, ());
  let edge = error => {
    let* response = Wire.edge(runtime, frame);
    Wire.check_edge(response, ack(error), ~snapshot=false);
  };
  Lwt_main.run({
    let* (_, replies) = Wire.socket(runtime, frame, ());
    Alcotest.(check(list(string), "socket", [ack("original business result")], replies));
    let* () = edge("original business result");
    access := Error("denied");
    let* () = edge("denied");
    access := Ok({...alice, principal: "another"});
    edge("original business result");
  });
  check("authorize before validation and replay", validated^ == 3);
  check("one execution per principal", calls^ == 2);
};

let custom = () => {
  let access = ref(Error("denied"));
  let calls = ref(0);
  let leases = ref(0);
  let receipts = Memory.create();
  module Store = {
    let with_claim = (_, claim, callback) => Memory.with_claim(receipts, claim, callback);
  };
  let runtime = Middleware.create(
    ~adapter=Adapter.pack((module F.Fake_adapter), F.Fake_adapter.create()),
    ~resolve_subscription=(_, selection) => Lwt.return_some(selection),
    ~load_snapshot=(_, _) => Lwt.return("{}"),
    ~authorize_action=(_, ~channel as _, _) => Lwt.return(access^),
    ~scoped_action_store=(module Store),
    ~use_db=(_, run) => {
      incr(leases);
      let* result = run(Test_db.unused);
      /* The first pool lease lost its response after the write. Never
         acquire a second lease to record an invented failure. */
      leases^ == 1 ? Lwt.fail_with("pool disconnected") : Lwt.return(result);
    },
    ~dispatch_mutation=(_, ~mutation_name as _, _) => {
      incr(calls);
      Some(Lwt.return(Ok(())));
    },
    (),
  );
  let send = () => snd(Lwt_main.run(Wire.socket(runtime, Wire.frame(90), ())));
  ignore(send());
  check("denied before database access", leases^ == 0);
  access := Ok(alice);
  check("unknown, no failure recorder", send() == [] && leases^ == 1);
  let success = Middleware.ack_message(~channel="scope", ~action_id=id(90), ~status="ok", ());
  check("custom store retained success", send() == [success] && calls^ == 1 && leases^ == 2);
};

let suite = ("scoped actions", [
  Alcotest.test_case("shared backend contract", `Quick, memory),
  Alcotest.test_case("bounded memory and cancellation", `Quick, bounds),
  Alcotest.test_case("cursor survives reply eviction", `Quick, cursor),
  Alcotest.test_case("invalid claims never reach the ledger", `Quick, invalid),
  Alcotest.test_case("authorize every socket and edge attempt", `Quick, transport),
  Alcotest.test_case("custom guard never records an uncertain failure", `Quick, custom),
]);
