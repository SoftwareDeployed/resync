/* This executable only targets the private socket created by postgres/run.sh.
   Run twice against the same database, with no shared process memory. */
open Lwt.Syntax;
open Mutation_result;
open Guard_contract;
module Q = Caqti_request.Infix;
module T = Caqti_type;
type connection = (module Caqti_lwt.CONNECTION);

let connect = callback => {
  let path = Sys.getenv("RESYNC_TEST_SOCKET");
  if (!String.starts_with(~prefix="/tmp/resync-pg.", path)
      || Filename.dirname(path) != "/tmp" || String.contains(path, ',')
      || Sys.getenv_opt("PGHOSTADDR") != None || Sys.getenv_opt("PGSERVICE") != None) {
    failwith("Use the disposable PostgreSQL runner");
  };
  let uri = Uri.make(~scheme="postgresql", ~query=[
    ("host", [path]), ("port", ["5432"]), ("dbname", ["postgres"]), ("user", ["resync_test"]),
  ], ());
  Lwt.bind(Caqti_lwt_unix.with_connection(uri, db => {
    let* result = callback(db);
    Lwt.return(Ok(result));
  }), Caqti_lwt.or_fail);
};

let increment = (module Db: Caqti_lwt.CONNECTION, n) =>
  Lwt.bind(Db.exec(Q.(T.int ->. T.unit)(
    {|INSERT INTO test_effects VALUES ($1, 1)
        ON CONFLICT (n) DO UPDATE SET total = test_effects.total + 1|}), n),
    Caqti_lwt.or_fail);

let total = (module Db: Caqti_lwt.CONNECTION, n, expected) => {
  let* actual = Lwt.bind(Db.find(Q.(T.int ->! T.int)(
    "SELECT coalesce((SELECT total FROM test_effects WHERE n = $1), 0)"), n), Caqti_lwt.or_fail);
  check(Printf.sprintf("effect %d: %d, expected %d", n, actual, expected), actual == expected);
  Lwt.return_unit;
};

/* Inject a dropped driver response after a real COMMIT. No caller may
   convert this to a definitive negative acknowledgement or a late failure. */
let lose_response = (module Db: Caqti_lwt.CONNECTION): connection => {
  module Lost = {
    include Db;
    let commit = () => {
      let* () = Lwt.bind(Db.commit(), Caqti_lwt.or_fail);
      Lwt.fail_with("lost commit response");
    };
  };
  (module Lost);
};

/* Model a connection lost before COMMIT reaches PostgreSQL. The driver
   retries COMMIT outside the lost transaction and gets command success. */
let empty_commit = (module Db: Caqti_lwt.CONNECTION): connection => {
  module Reconnected = {
    include Db;
    let commit = () => {
      let* () = Lwt.bind(Db.rollback(), Caqti_lwt.or_fail);
      Db.commit();
    };
  };
  (module Reconnected);
};

module Unused_adapter = {
  type t = unit;
  let start = () => Lwt.return_unit;
  let stop = start;
  let subscribe = ((), ~channel as _, ~handler as _) => forbidden();
  let unsubscribe = ((), ~channel as _) => forbidden();
};

let frame = Printf.sprintf(
  {|{"type":"mutation","subscription":"room","channel":"room","actionId":"%s","action":{"kind":"bet","chips":7}}|},
  id(11),
);
let runtime = (db, handle) => Middleware.create(
  ~adapter=Adapter.pack((module Unused_adapter), ()),
  ~resolve_subscription=(_, selection) => Lwt.return_some(selection),
  ~load_snapshot=(_, _) => Lwt.return("{}"),
  ~use_db=(_, run) => run(db),
  ~authorize_action=(_, ~channel, _) =>
    Lwt.return(channel == "room" ? Ok(alice) : Error("wrong room")),
  ~handle_mutation=(_, _, ~db, ~action_id as _, ~mutation_name as _, _) => handle(db),
  (),
);
let expected_ack = Middleware.ack_message(~channel="room", ~action_id=id(11), ~status="ok", ());

let drop_socket_ack = db => {
  let server = runtime(db, db => {
    let* () = increment(db, 11);
    Lwt.return(ok);
  });
  Lwt.catch(
    () => {
      let* _ = Middleware.handle_message_with_io(
        server, Dream.request(""), ["room"], frame,
        ~send=message => {
          check("original ack after commit", message == expected_ack);
          Lwt.fail(End_of_file);
        },
        ~close=forbidden, ~subscribe=_ => forbidden(), ~unsubscribe=_ => forbidden(),
      );
      Lwt.fail_with("expected a dropped reply");
    },
    fun
    | End_of_file => Lwt.return_unit
    | exn => Lwt.fail(exn),
  );
};

let retry_on_edge = db => {
  let token = String.make(48, 'a');
  let request = Dream.request(~method_=`POST, ~headers=[("X-Resync-Edge-Token", token)], frame);
  let* response = Edge_transport.handle(runtime(db, _ => forbidden()), ~token, request);
  let* body = Dream.body(response);
  let ack = Yojson.Basic.Util.member("ack", Yojson.Basic.from_string(body));
  check("edge replay after lost socket ack", Yojson.Basic.to_string(ack) == expected_ack);
  total(db, 11, 1);
};

let command = (db, cursor, n, sequence, handle) =>
  G.command(cursor, ~authorize=() => Lwt.return(Ok(alice)), ~action_id=id(n),
    ~action=payload, ~sequence, Sql_action_store.with_claim(db), handle);

let exercise_sql = (a: connection, b: connection) => {
  module A = (val a: Caqti_lwt.CONNECTION);
  module B = (val b: Caqti_lwt.CONNECTION);
  let* pid = Lwt.bind(B.find(Q.(T.unit ->! T.int)("SELECT pg_backend_pid()"), ()), Caqti_lwt.or_fail);
  let blocked = () => {
    /* Prove a real lock wait, not just two pending client promises. */
    let rec waiting = remaining => {
      let* locked = Lwt.bind(A.find(Q.(T.int ->! T.bool)(
        "SELECT pg_backend_pid() = ANY(pg_blocking_pids($1::integer))"), pid), Caqti_lwt.or_fail);
      if (locked) {
        Lwt.return_unit;
      } else if (remaining == 0) {
        Lwt.fail_with("concurrent insert never blocked");
      } else {
        let* () = Lwt_unix.sleep(0.01);
        waiting(remaining - 1);
      };
    };
    waiting(200);
  };
  let active = Lwt.new_key();
  let run = (db, claim, handle) => Sql_action_store.with_claim(db, claim, () =>
    Lwt.with_value(active, Some(db), handle));
  let effect = n => increment(Option.get(Lwt.get(active)), n);
  let expire = () => {
    let* count = Lwt.bind(A.find(Q.(T.unit ->! T.int)("SELECT expire_test_receipt()"), ()),
                          Caqti_lwt.or_fail);
    check("operator expired one receipt", count == 1);
    Lwt.return_unit;
  };
  let* legacy = write(run(a), 1, forbidden);
  expect("no replay of unowned legacy rows", Action_claim.unavailable, legacy);
  let* () = exercise(~first=run(a), ~second=run(b), ~effect, ~blocked, ~expire);
  let* () = Lwt_list.iter_s(((n, count)) => total(a, n, count),
    [(2, 1), (3, 0), (4, 2), (5, 0), (7, 2), (8, 0)]);
  let* retry = write(run(b), 5, () => {
    let* () = effect(5);
    Lwt.return(ok);
  });
  expect("NoAck rolled back both effect and claim", ok, retry);
  let* () = total(a, 5, 1);
  let* stale = command(a, G.cursor(~scope=alice, ~last_processed=1), 15, 2, forbidden);
  expect("a stale process cannot replace the rejection", Action_claim.unavailable, stale);
  let* failed = write(run(a), 9, () => {
    let* () = effect(9);
    Lwt.fail_with("rollback");
  });
  expect("exception", NoAck, failed);
  let* () = total(a, 9, 0);
  let* success = write(run(b), 9, () => {
    let* () = effect(9);
    Lwt.return(ok);
  });
  expect("retry after exception", ok, success);
  let* ambiguous = write(run(lose_response(a)), 10, () => {
    let* () = effect(10);
    Lwt.return(Ack_after_commit(forbidden));
  });
  expect("no definitive acknowledgement after lost commit", NoAck, ambiguous);
  let* () = total(b, 10, 1);
  let* lost = write(run(empty_commit(a)), 14, () => {
    let* () = effect(14);
    Lwt.return(Ack_after_commit(forbidden));
  });
  expect("an empty COMMIT does not confirm this transaction", NoAck, lost);
  let* () = total(b, 14, 0);
  let* retried = write(run(b), 14, () => {
    let* () = effect(14);
    Lwt.return(ok);
  });
  expect("fresh claim after rollback", ok, retried);
  let* () = total(a, 14, 1);
  let* () = drop_socket_ack(a);
  total(b, 11, 1);
};

/* Neither a rejected command's handler writes nor its expired receipt
   can serve as the authority for restoring the sequence. */
let resume_commands = db => {
  let load = () => Sql_action_store.load_cursor(db, ~scope=alice);
  let* cursor = load();
  check("rejected position survived restart and expiry", G.last_processed(cursor) == 2);
  let* expired = command(db, cursor, 8, 2, forbidden);
  expect("no reply for expired rejection", Action_claim.unavailable, expired);
  let* lost = command(db, cursor, 15, 3, () => {
    let* () = increment(db, 15);
    Lwt.return(NoAck);
  });
  expect("aborted command", NoAck, lost);
  let* overlapping = load();
  let* recovered = load();
  check("rollback did not advance position", G.last_processed(recovered) == 2);
  let* accepted = command(db, recovered, 15, 3, () => {
    let* () = increment(db, 15);
    Lwt.return(ok);
  });
  expect("next command after recovery", ok, accepted);
  let* final_cursor = load();
  check("success advanced position", G.last_processed(final_cursor) == 3);
  let* rejected = command(db, final_cursor, 16, 4, () => Lwt.return(Action_claim.conflict));
  expect("business error can match conflict text", Action_claim.conflict, rejected);
  let* replay = command(db, overlapping, 15, 3, forbidden);
  expect("matching earlier success", ok, replay);
  check("catch up to durable position beyond replay", G.last_processed(overlapping) == 4);
  let* continued = command(db, overlapping, 17, 5, () => Lwt.return(ok));
  expect("continue after overlapping restore", ok, continued);
  total(db, 15, 1);
};

let restart = db => {
  let* () = resume_commands(db);
  let* () = Lwt_list.iter_s(n => {
    let* replay = write(Sql_action_store.with_claim(db), n, forbidden);
    expect("durable success", ok, replay);
    total(db, n, 1);
  }, [2, 9, 10, 14]);
  let* () = retry_on_edge(db);
  let* rejection = write(Sql_action_store.with_claim(db), 3, forbidden);
  expect("durable business failure", Ack(Error("business rejection: " ++ String.make(4500, 'x'))),
         rejection);
  total(db, 3, 0);
};

/* Rollback must restore compatibility with custom stores using Action_store.S.
   Failure reports from an earlier attempt cannot change either terminal state. */
let spellings = db => {
  let test = (n, outcome) => {
    let action_id = id(n);
    let mutation_name = "save";
    let* replay = Sql_action_store.with_guard(db, ~mutation_name, ~action_id, forbidden);
    expect("replay pre-upgrade UUID", outcome, replay);
    Lwt.bind(Sql_action_store.record_failed(db, ~mutation_name, ~action_id, ~msg="late"),
             Caqti_lwt.or_fail);
  };
  let* () = test(1, ok);
  test(2, Ack(Error("prior rejection")));
};

let legacy = db => {
  let test = (n, outcome) => {
    let action_id = id(n);
    let mutation_name = "save";
    let run = Sql_action_store.with_guard(db, ~mutation_name, ~action_id);
    let* first = run(() => Lwt.return(outcome));
    expect("legacy write", outcome, first);
    let* () = Lwt.bind(Sql_action_store.record_failed(db, ~mutation_name, ~action_id, ~msg="late"),
                       Caqti_lwt.or_fail);
    let* replay = run(forbidden);
    expect("late report cannot replace a receipt", outcome, replay);
    Lwt.return_unit;
  };
  let* () = test(12, ok);
  test(13, Ack(Error("original")));
};

let () = {
  let phase = Sys.argv[1];
  Lwt_main.run(Lwt_unix.with_timeout(15., () =>
    switch (phase) {
    | "exercise" => connect(a => connect(b => exercise_sql(a, b)))
    | "restart" => connect(restart)
    | "spellings" => connect(spellings)
    | "legacy" => connect(legacy)
    | _ => failwith("expected exercise, restart or legacy")
    }
  ));
  Printf.printf("Scoped PostgreSQL %s passed\n%!", phase);
};
