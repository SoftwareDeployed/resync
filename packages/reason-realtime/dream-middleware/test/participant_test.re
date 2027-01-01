open Lwt.Syntax;
module M = Realtime_membership;
module P = M.Private;
module F = Middleware_behavior_test;
module W = Dream_pure.Message;
module J = Yojson.Basic;
module D = Realtime_delivery;
let check = (label, condition) => Alcotest.(check(bool, label, true, condition));
let secret = "private-test-secret";
let without_secrets = run => {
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
        run,
      );
      In_channel.input_all(logs);
    },
  );
  Alcotest.(check(bool, "no attach credential in receive logs", false,
    String.includes(~affix="private-test-secret", captured)));

};

let owner = (~lease_ms=15000, ~gate=Lwt.return_unit, ~effect=() => Lwt.return_unit,
             ~scope=Guard_contract.alice, ~credential=secret, ~view=channel => channel, ()) => {
  let targets = Hashtbl.create(8);
  let detached = ref(0);
  let calls = ref(0);
  let receipts = In_memory_action_store.create();
  let cursor = Action_guard.cursor(~scope, ~last_processed=0);
  let serial = Lwt_mutex.with_lock(Lwt_mutex.create());
  let participants = M.participants(~lease_ms,
    ~private_channel=String.starts_with(~prefix="p."),
    ~attach=(_, target, payload) => {
      if (payload != `String(secret)) {failwith(secret)};
      Hashtbl.replace(targets, target.channel, target);
      let* () = gate;
      Lwt.return(Ok({
        M.credential: Replace(`String(credential)),
        load_snapshot: () => Lwt.return(`String(view(target.channel))),
        serial,
        detach: () => {incr(detached); Lwt.return_unit},
        execution: {
          cursor,
          authorize: () => Lwt.return(Ok(scope)),
          with_claim: (claim, run) =>
            In_memory_action_store.with_claim(receipts, claim, () => run(None)),
          apply: (_, action) => {
            incr(calls);
            switch (action) {
            | `Null => Lwt.return(Mutation_result.Ack(Error("illegal")))
            | `Bool(false) => failwith(secret)
            | _ => Lwt.return(Mutation_result.Ack_after_commit(effect))
            };
          },
        },
      }));
    }, ());
  (participants, targets, detached, calls);
};

let select = channel => Printf.sprintf({|{"type":"select","subscription":"%s"}|}, channel);
let attach = channel =>
  Printf.sprintf({|{"type":"attach","channel":"%s","payload":"private-test-secret"}|}, channel);

let integration = () => without_secrets(() => {
  let (alice, targets, detached, calls) = owner(~lease_ms=750, ~view=_ => "alice-view", ());
  let (bob, other, bob_detached, bob_calls) = owner(~lease_ms=750,
    ~scope={...Guard_contract.alice, principal: "bob"}, ~credential="bob-token",
    ~view=_ => "bob-view", ());
  let participants = {...alice, M.attach: (request, target, payload) =>
    (target.channel == "p.b" ? bob : alice).attach(request, target, payload)};
  let bob_socket = ref(None);
  let adapter = F.Fake_adapter.create();
  let runtime = Middleware.create(
    ~participants, ~adapter=Adapter.pack((module F.Fake_adapter), adapter),
    ~resolve_subscription=(_, name) => Lwt.return_some(name),
    ~load_snapshot=(_, _) => Lwt.return("null"), ());
  let edge = F.edge_request(runtime, select("p.a"));
  check("edge forbidden", Dream.status(edge) == `Forbidden);
  let connect = () => {
    let* response = Middleware.websocket(runtime, F.request);
    Lwt.return(Option.get(W.get_websocket(response)));
  };
  let send = (ws, body) => W.send(fst(ws), body);
  let read = (ws, channel, kind) => {
    let* data = W.receive(fst(ws));
    let raw = Option.get(data);
    let is_bob = Option.fold(~none=false, ~some=b => b === ws, bob_socket^);
    let forbidden = is_bob ? ["alice-view", secret] : ["bob-view", "bob-token"];
    check("no cross-view disclosure", List.for_all(affix => !String.includes(~affix, raw), forbidden));
    let frame = J.from_string(raw);
    check("target", Realtime_frame.text("channel", frame) == Some(channel));
    check("frame kind", Realtime_frame.text("type", frame) == Some(kind));
    Lwt.return(frame);
  };
  let join = (ws, channel) => {
    let* () = send(ws, select(channel));
    let* () = send(ws, attach(channel));
    read(ws, channel, "snapshot");
  };
  Lwt_main.run(Lwt_unix.with_timeout(4., () => {
    let* a = connect();
    let* b = connect();
    bob_socket := Some(b);
    let* (first, second) = Lwt.both(join(a, "p.a"), join(b, "p.b"));
    let check_view = (frame, marker, credential, position) =>
      check("authorized baseline", Realtime_frame.text("credential", frame) == Some(credential)
        && Realtime_frame.text("payload", frame) == Some(marker)
        && Realtime_frame.field("lastProcessed", frame) == Some(`Int(position)));
    check_view(first, "alice-view", secret, 0);
    check_view(second, "bob-view", "bob-token", 0);
    let* () = send(a, select("query"));
    let* _ = read(a, "query", "snapshot");
    let* () = Middleware.broadcast(runtime, "p.a", "never");
    let* () = send(a, {|{"type":"media","channel":"p.a","payload":"private-test-secret"}|});
    let* () = send(a, select("p.a"));
    let* _ = read(a, "p.a", "snapshot");
    let old = Hashtbl.find(targets, "p.a");
    let event = () => {
      old.emit(`Null);
      let* msg = read(a, "p.a", "custom");
      Lwt.return(Realtime_frame.text("eventId", msg));
    };
    let* one = event();
    let* two = event();
    check("distinct IDs", one != two);
    let command = (ws, channel, n) => {
      let* () = send(ws, Printf.sprintf(
        {|{"type":"command","channel":"%s","actionId":"%s","sequence":%d,"action":"private-test-secret"}|},
        channel, F.action_id(n), n));
      let* result = read(ws, channel, "ack");
      check("accepted", Realtime_frame.text("status", result) == Some("ok"));
      Lwt.return_unit;
    };
    let* _ = Lwt.both(command(a, "p.a", 1), command(b, "p.b", 1));
    let* () = command(b, "p.b", 2);
    check("independent executions", calls^ == 1 && bob_calls^ == 2);
    let refresh = (ws, channel, marker, n) => {
      let* () = send(ws, select(channel));
      let* view = read(ws, channel, "snapshot");
      check("independent positions", Realtime_frame.text("payload", view) == Some(marker)
        && Realtime_frame.field("lastProcessed", view) == Some(`Int(n)));
      Lwt.return_unit;
    };
    let* _ = Lwt.both(refresh(a, "p.a", "alice-view", 1), refresh(b, "p.b", "bob-view", 2));
    old.finish(Left);
    let* _ = read(a, "p.a", "error");
    let* replacement = join(a, "p.new");
    check("position restored", Realtime_frame.field("lastProcessed", replacement) == Some(`Int(1)));
    old.emit(`Null);
    let* () = send(a, select("p.bad"));
    let* () = send(a, {|{"type":"attach","channel":"p.bad","payload":["private-test-secret"]}|});
    let* _ = read(a, "p.bad", "error");
    let* _ = join(a, "p.block");
    let* () = send(a, Printf.sprintf(
      {|{"type":"mutation","channel":"p.block","actionId":"%s","action":{"kind":"forbidden"}}|},
      F.action_id(5)));
    let* _ = read(a, "p.block", "error");
    let* () = send(a, select("query"));
    let* _ = read(a, "query", "snapshot");
    let* () = W.close_websocket(a);
    let* () = Lwt.pause();
    check("other viewer remains", Hashtbl.find(other, "p.b").current());
    let* eof = W.receive(fst(b));
    check("lease closes without input", eof == None);
    check("one detach per binding", detached^ == 3 && bob_detached^ == 1);
    Lwt.return_unit;
  }));
});

let fixture = (~write=_ => Lwt.return(`Sent), config) => {
  let tasks = Queue.create();
  let codes = ref([]);
  let cleanup = ref(() => ());
  let close = code => {codes := [code, ...codes^]; cleanup^()};
  let delivery = D.create(~schedule=f => Queue.add(f, tasks), ~write,
    ~on_failure=() => {close(1011); Lwt.return_unit}, ());
  let s = P.create(~config, ~delivery, ~close);
  cleanup := () => P.stop(s);
  let drain = () => while (!Queue.is_empty(tasks)) {Lwt_main.run(Queue.take(tasks)())};
  P.select(s, "p.a");
  P.attach(s, F.request, "p.a", `String(secret));
  (s, drain, codes);
};

let races = () => {
  let (gate, wake) = Lwt.wait();
  let (config, targets, count, _) = owner(~gate, ());
  let (s, _, _) = fixture(config);
  let old = Hashtbl.find(targets, "p.a");
  P.unsubscribe(s, "p.a");
  P.stop(s);
  Lwt.wakeup(wake, ());
  check("late completion", count^ == 1 && !old.current());
  List.iter(overflow => {
    let (config, targets, count, _) = owner();
    let (s, drain, codes) = fixture(~write=_ => Lwt.return(`Error), config);
    if (overflow) {
      for (_i in 1 to 51) {Hashtbl.find(targets, "p.a").emit(`Null)};
    };
    drain();
    P.stop(s);
    check("failed delivery closes and detaches once", codes^ == [1011] && count^ == 1);
  }, [false, true]);
};

let positions = () => {
  let (config, targets, count, calls) = owner();
  let (s, drain, _) = fixture(config);
  P.select(s, "p.b");
  P.attach(s, F.request, "p.b", `String(secret));
  let run = (sequence, action, action_id) => {
    Lwt_main.run(P.command(s, {channel: "p.a", action_id, action, sequence}));
    drain();
  };
  drain();
  for (n in 1 to 4097) {
    let action = n == 1 ? `Null : `String(secret);
    run(n, action, F.action_id(n));
    if (n <= 2) {run(n, action, String.uppercase_ascii(F.action_id(n)))};
  };
  check("one execution per position", calls^ == 4097 && count^ == 0);
  run(1, `Null, F.action_id(1));
  check("eviction only retires sender", calls^ == 4097 && count^ == 1
    && Hashtbl.find(targets, "p.b").current());
  P.stop(s);
};

let committed = () => {
  let published = ref(false);
  let (config, _, count, _) = owner(~effect=() => {published := true; Lwt.return_unit}, ());
  let (gate, release) = Lwt.wait();
  let config = {...config, M.attach: (request, target, payload) => {
    let* result = config.attach(request, target, payload);
    let binding = Result.get_ok(result);
    let execution = binding.execution;
    Lwt.return(Ok({...binding, execution: {...execution, apply: (db, action) => {
      let* () = gate;
      execution.apply(db, action);
    }}}));
  }};
  let (s, _, _) = fixture(config);
  let result = P.command(s, {
    channel: "p.a", action_id: F.action_id(1), sequence: 1, action: `String(secret),
  });
  P.stop(s);
  Lwt.wakeup(release, ());
  Lwt_main.run(result);
  check("commit published after detach", published^ && count^ == 1);
};

let failures = () => without_secrets(() => {
  List.iter(((sequence, action, expected)) => {
    let frames = ref([]);
    let write = data => {
      let frame = J.from_string(data);
      let messages = switch (Realtime_frame.field("messages", frame)) {
      | Some(`List(messages)) => messages
      | _ => [frame]
      };
      frames := List.map(Realtime_frame.text("type"), messages);
      Lwt.return(`Sent);
    };
    let (config, _, detached, _) = owner();
    let (s, drain, _) = fixture(~write, config);
    let command = (sequence, action) => {
      Lwt_main.run(P.command(s, {channel: "p.a", action_id: F.action_id(1), sequence, action}));
      drain();
    };
    drain();
    if (action == `Null) {command(1, `String(secret))};
    command(sequence, action);
    check("terminal reply order", frames^ == List.map(s => Some(s), expected));
    P.stop(s);
    check("one terminal detach", detached^ == 1);
  }, [(1, `Null, ["ack", "error"]), (2, `Null, ["ack", "error"]),
      (3, `String(secret), ["error"]), (1, `Bool(false), ["error"])]);
});

module Frame = Realtime_frame;
let record = frames => data => {
  let frame = J.from_string(data);
  let messages = switch (Frame.field("messages", frame)) {
  | Some(`List(messages)) => messages
  | _ => [frame]
  };
  frames := List.append(frames^, messages);
  Lwt.return(`Sent);
};

let capture = config => {
  let frames = ref([]);
  let (s, drain, codes) = fixture(~write=record(frames), config);
  let take = () => {
    drain();
    let result = frames^;
    frames := [];
    result;
  };
  (s, take, codes);
};
let terminal = reason => J.from_string(Frame.terminal(~channel="p.a", reason));
let cmd = (~channel="p.a", ~action=`String(secret), sequence): Frame.command =>
  {channel, action, sequence, action_id: F.action_id(sequence)};
let ack = (~channel="p.a", ~error=?, sequence) => J.from_string(Frame.ack(
  ~channel, ~action_id=F.action_id(sequence),
  ~status=Option.is_some(error) ? "error" : "ok", ~error?, ()));
let bind = (config: M.participants, update) =>
  {...config, attach: (request, target, payload) => {
    let* result = config.attach(request, target, payload);
    Lwt.return(Result.map((binding: M.binding) => update(binding), result));
  }};

let revoke_pending = () => {
  let (gate, wake) = Lwt.wait();
  let (config, targets, count, _) = owner(~gate, ());
  let loads = ref(0);
  let (s, take, _) = capture(bind(config, b => {...b, load_snapshot: () => {
    incr(loads); b.load_snapshot();
  }}));
  let t = Hashtbl.find(targets, "p.a");
  t.emit(`String(secret));
  t.finish(Revoked);
  let fenced = !t.current();
  Lwt.wakeup(wake, ());
  check("revoked before baseline", fenced && loads^ == 0 && count^ == 1
    && take() == [terminal("revoked")]);
  P.stop(s);
  let (s, take, _) = capture({...config, attach: (_, target, _) => {
    target.emit(`String(secret));
    Lwt.return(Error(M.Busy));
  }});
  check("explicit rejection drops staged output", !P.occupied(s) && take() == [terminal("busy")]);
  P.stop(s);
};

let changed_scope = () => {
  let (config, _, count, calls) = owner();
  let scope = ref(Guard_contract.alice);
  let claims = ref(0);
  let (s, take, _) = capture(bind(config, b => {...b, execution: {
    ...b.execution, authorize: () => Lwt.return(Ok(scope^)),
    with_claim: (claim, run) => {incr(claims); b.execution.with_claim(claim, run)},
  }}));
  ignore(take());
  Lwt_main.run(P.command(s, cmd(1)));
  check("settled", take() == [ack(1)]);
  scope := {...Guard_contract.alice, principal: "bob"};
  Lwt_main.run(P.command(s, cmd(1)));
  check("scope loss before replay", take() == [terminal("revoked")] && claims^ == 1
    && count^ == 1 && calls^ == 1);
  P.stop(s);
};

let initializing = () => {
  let (config, _, count, calls) = owner();
  let (view, wake) = Lwt.wait();
  let (s, take, _) = capture(bind(config, b => {...b, load_snapshot: () => view}));
  let pending = P.command(s, cmd(1));
  Lwt.wakeup(wake, `String(secret));
  Lwt_main.run(pending);
  check("no command before baseline", calls^ == 0 && count^ == 1
    && take() == [terminal("resync")]);
  P.stop(s);
  let (s, take, _) = capture(bind(config, b => {...b, load_snapshot: () => failwith(secret)}));
  check("initial snapshot failed", count^ == 2 && take() == [terminal("resync")]);
  P.stop(s);
};

let runtime = (~participants, ~resolve, ~load, ~disconnect, adapter) =>
  Middleware.create(~participants, ~adapter=Adapter.pack((module F.Fake_adapter), adapter),
    ~resolve_subscription=(_, channel) => resolve(channel),
    ~load_snapshot=(_, channel) => load(channel),
    ~handle_disconnect=(_, _) => {incr(disconnect); Lwt.return_unit}, ());
let socket = runtime => {
  let* response = Middleware.websocket(runtime, F.request);
  Lwt.return(Option.get(W.get_websocket(response)));
};
let late_resolve = () => {
  let (config, _, _, _) = owner(~lease_ms=40, ());
  let (resolved, wake) = Lwt.wait();
  let loads = ref(0);
  let adapter = F.Fake_adapter.create();
  let t = runtime(~participants=config, ~resolve=_ => resolved,
    ~load=_ => {incr(loads); Lwt.return("null")}, ~disconnect=ref(0), adapter);
  Lwt_main.run(Lwt_unix.with_timeout(2., () => {
    let* ws = socket(t);
    let* () = W.send(fst(ws), select("p.a"));
    let* () = W.send(fst(ws), select("ordinary"));
    let* eof = W.receive(fst(ws));
    Lwt.wakeup(wake, Some("ordinary"));
    let* () = Lwt.pause();
    check("no late subscription", eof == None && loads^ == 0
      && Hashtbl.length(adapter.subscriptions) == 0 && M.count(t.membership) == 0);
    Lwt.return_unit;
  }));
};

let ordinary_failure = () => {
  let (config, _, _, _) = owner();
  let disconnect = ref(0);
  let adapter = F.Fake_adapter.create();
  let t = runtime(~participants=config, ~resolve=Lwt.return_some,
    ~load=_ => Lwt.return("null"), ~disconnect, adapter);
  Lwt_main.run(Lwt_unix.with_timeout(4., () => {
    let* ws = socket(t);
    let* () = W.send(fst(ws), select("ordinary"));
    /* Leave the Dream reader blocked until the actual writer times out. */
    let* () = Lwt_unix.sleep(2.2);
    check("ordinary writer evicted silently", M.count(t.membership) == 0
      && disconnect^ == 0 && adapter.unsubscribed^ == []);
    /* The in-process pipe still owns the timed-out write. A physical close
       would discard it and make both reads return EOF. */
    let* delayed = W.receive(fst(ws));
    check("ordinary timeout did not close", Option.is_some(delayed));
    let* () = W.send(fst(ws), "ping");
    let* pong = W.receive(fst(ws));
    check("same physical socket remains usable", pong == Some(Frame.pong));
    W.close_websocket(ws);
  }));
};

let staged = () => {
  let (gate, wake) = Lwt.wait();
  let (config, targets, count, _) = owner(~gate, ());
  let (s, _, codes) = fixture(config);
  P.select(s, "p.b");
  P.attach(s, F.request, "p.b", `String(secret));
  let chunk = `String(String.make(1048576, 'x'));
  for (_i in 1 to 8) {
    Hashtbl.find(targets, "p.a").emit(chunk);
    Hashtbl.find(targets, "p.b").emit(chunk);
  };
  let closed_before_release = codes^ == [1011];
  Lwt.wakeup(wake, ());
  check("aggregate staging overflow", closed_before_release && count^ == 2);
  P.stop(s);
};

let admission_limit = () => {
  let (gate, wake) = Lwt.wait();
  let (config, targets, count, _) = owner(~gate, ());
  let (s, _, _) = fixture(config);
  P.unsubscribe(s, "p.a");
  for (n in 1 to 32) {
    let channel = "p." ++ string_of_int(n);
    P.select(s, channel);
    P.attach(s, F.request, channel, `String(secret));
    P.unsubscribe(s, channel);
  };
  Lwt.wakeup(wake, ());
  check("retired admissions count", Hashtbl.length(targets) == 32 && count^ == 32);
  P.select(s, "p.new");
  P.attach(s, F.request, "p.new", `String(secret));
  check("capacity released", Hashtbl.mem(targets, "p.new"));
  P.stop(s);
};

let send = (ws, body) => W.send(fst(ws), body);
let read = ws => {
  let* data = W.receive(fst(ws));
  Lwt.return(J.from_string(Option.get(data)));
};
let join = (ws, channel) => {
  let* () = send(ws, select(channel));
  let* () = send(ws, attach(channel));
  read(ws);
};
let wire = (channel, n) => Printf.sprintf(
  {|{"type":"command","channel":"%s","actionId":"%s","sequence":%d,"action":true}|},
  channel, F.action_id(n), n);
let dream = run => Lwt_main.run(Lwt_unix.with_timeout(3., run));

let replacement = () => {
  let (config, targets, count, _) = owner();
  let (gate, wake) = Lwt.wait();
  let generation = ref(None);
  let participants = {...config, M.attach: (request, target, payload) => {
    generation := Some(target.generation);
    let* result = config.attach(request, target, payload);
    let binding = Result.get_ok(result);
    let* () = target.channel == "p.old" ? gate : Lwt.return_unit;
    Lwt.return(Ok({...binding, detach: () => {
      if (generation^ == Some(target.generation)) {generation := None};
      binding.detach();
    }}));
  }};
  let t = runtime(~participants, ~resolve=Lwt.return_some, ~load=_ => Lwt.return("null"),
    ~disconnect=ref(0), F.Fake_adapter.create());
  dream(() => {
    let* a = socket(t);
    let* b = socket(t);
    let* () = send(a, select("p.old"));
    let* () = send(a, attach("p.old"));
    let* () = F.wait_until(() => Hashtbl.mem(targets, "p.old"));
    let old = Hashtbl.find(targets, "p.old");
    old.finish(Revoked);
    let* _ = join(b, "p.new");
    let next = Hashtbl.find(targets, "p.new");
    Lwt.wakeup(wake, ());
    let* rejection = read(a);
    check("late attach never published", Frame.text("message", rejection) == Some("revoked"));
    let* () = W.close_websocket(a);
    let* () = Lwt.pause();
    check("new owner survives late cleanup", generation^ == Some(next.generation)
      && next.current() && count^ == 1 && old.generation != next.generation);
    next.refresh(~credential=Replace(`String("rotated")), ());
    next.finish(Replaced);
    let* batch = read(b);
    check("replacement credential precedes terminal",
      switch (Frame.field("messages", batch)) {
      | Some(`List([view, ended])) =>
        Frame.text("credential", view) == Some("rotated")
        && Frame.text("message", ended) == Some("replaced")
      | _ => false
      });
    W.close_websocket(b);
  });
};

let routing = () => {
  let (a, _, detached_a, calls_a) = owner();
  let (b, _, detached_b, calls_b) = owner();
  let scope = {...Guard_contract.alice, principal: "bob"};
  let cursor = Action_guard.cursor(~scope, ~last_processed=0);
  let b = bind(b, binding => {...binding, execution: {
    ...binding.execution, cursor, authorize: () => Lwt.return(Ok(scope)),
  }});
  let participants = {...a, M.attach: (request, target, payload) =>
    (target.channel == "p.b" ? b : a).attach(request, target, payload)};
  let ordinary = ref(0);
  let disconnect = ref(0);
  let t = Middleware.create(~participants,
    ~adapter=Adapter.pack((module F.Fake_adapter), F.Fake_adapter.create()),
    ~resolve_subscription=(_, name) => Lwt.return_some(name == "alias" ? "p.a" : name),
    ~load_snapshot=(_, _) => Lwt.return("null"),
    ~handle_disconnect=(_, _) => {incr(disconnect); Lwt.return_unit},
    ~handle_media=(_, _, _, _) => {incr(ordinary); Lwt.return(Ok(()))},
    ~handle_mutation_without_db=(_, _, ~action_id as _, ~mutation_name as _, _) => {
      incr(ordinary); Lwt.return(Mutation_result.Ack(Ok(())));
    }, ());
  List.iter(body => check("private edge forbidden",
    Dream.status(F.edge_request(t, body)) == `Forbidden), [
    select("alias"),
    Printf.sprintf({|{"type":"mutation","subscription":"p.a","actionId":"%s","action":{"kind":"save"}}|}, F.action_id(2)),
  ]);
  dream(() => {
    let* ws = socket(t);
    let* _ = join(ws, "p.a");
    let* _ = join(ws, "p.b");
    let* () = send(ws, F.mutation(1));
    let* () = send(ws, {|{"type":"media","payload":true}|});
    let* () = send(ws, select("query"));
    let* _ = read(ws);
    let* () = send(ws, {|{"type":"media","channel":"p.a","payload":true}|});
    let* () = send(ws, wire("p.a", 1));
    let* result = read(ws);
    check("explicit first channel", result == ack(1) && calls_a^ == 1 && calls_b^ == 0);
    let* () = send(ws, wire("p.b", 1));
    let* result = read(ws);
    check("independent second channel", result == ack(~channel="p.b", 1) && calls_b^ == 1 && ordinary^ == 0);
    let* () = send(ws, {|{"type":"unsubscribe","channel":"p.a"}|});
    let* () = send(ws, {|{"type":"unsubscribe","channel":"query"}|});
    let* () = F.wait_until(() => disconnect^ == 1);
    check("mixed final callback", detached_a^ == 1 && detached_b^ == 0);
    let* () = W.close_websocket(ws);
    let* () = F.wait_until(() => detached_b^ == 1);
    check("EOF once", detached_a^ == 1 && disconnect^ == 1);
    Lwt.return_unit;
  });
};

let lost_ack = () => {
  let (config, _, count, calls) = owner();
  let (s, drain, _) = fixture(config);
  drain();
  Lwt_main.run(P.command(s, cmd(1)));
  P.stop(s);
  drain();
  let (s, take, _) = capture(config);
  check("lost ack position", List.map(Frame.field("lastProcessed"), take()) == [Some(`Int(1))]);
  Lwt_main.run(P.command(s, cmd(2)));
  check("next position", take() == [ack(2)] && calls^ == 2);
  Lwt_main.run(P.command(s, cmd(~action=`Null, 3)));
  check("business rejection", take() == [ack(~error="illegal", 3)]);
  Lwt_main.run(P.command(s, cmd(3)));
  check("conflict then resync", take() == [
    ack(~error="Action ID already used for another request", 3), terminal("resync"),
  ] && count^ == 2);
  P.stop(s);
};

let invalid = () => {
  let (config, _, _, calls) = owner();
  let hooks = ref(0);
  let claims = ref(0);
  let participants = bind(config, b => {...b, execution: {
    ...b.execution,
    authorize: () => {incr(hooks); b.execution.authorize()},
    with_claim: (claim, run) => {incr(claims); b.execution.with_claim(claim, run)},
  }});
  let t = runtime(~participants, ~resolve=Lwt.return_some, ~load=_ => Lwt.return("null"),
    ~disconnect=ref(0), F.Fake_adapter.create());
  dream(() => {
    let* ws = socket(t);
    let* _ = join(ws, "p.a");
    let* () = send(ws, {|{"type":"command","channel":"p.a","actionId":"bad","sequence":1,"action":true}|});
    let* result = read(ws);
    check("invalid ID before hooks", result == terminal("resync") && hooks^ == 0
      && claims^ == 0 && calls^ == 0);
    W.close_websocket(ws);
  });
};

let expiry = () => {
  let published = ref(0);
  let (config, _, count, calls) = owner(~lease_ms=200,
    ~effect=() => {incr(published); Lwt.return_unit}, ());
  let (gate, wake) = Lwt.task();
  let config = bind(config, b => {...b, execution: {...b.execution, apply: (db, action) => {
    let* () = calls^ == 0 ? Lwt.return_unit : gate;
    b.execution.apply(db, action);
  }}});
  let (s, drain, codes) = fixture(config);
  let execute = n => Realtime_dispatch.handle(~participant=s,
    ~resolve=(_, _) => Lwt.return_none, ~execute=(_, ~channel as _, _) => failwith("mutation"),
    ~media=None, ~send=_ => Lwt.return_unit, ~close=() => Lwt.return_unit,
    ~subscribe=_ => Lwt.return_none, ~unsubscribe=_ => Lwt.return_unit,
    F.request, [], Frame.parse(wire("p.a", n)));
  drain();
  Lwt_main.run(Lwt_unix.sleep(0.12));
  ignore(Lwt_main.run(execute(1)));
  drain();
  let pending = execute(2);
  Lwt.cancel(pending);
  Lwt_main.run(Lwt_unix.sleep(0.13));
  check("commands never renew", codes^ == [4000] && count^ == 1 && published^ == 1);
  Lwt.wakeup(wake, ());
  ignore(Lwt_main.run(pending));
  check("uncancelled commit publishes", published^ == 2 && count^ == 1);
  let (s, drain, codes) = fixture(~write=_ => Lwt.return(`Timeout), config);
  drain();
  P.stop(s);
  check("private timeout", codes^ == [1011] && count^ == 2);
};

let overlap = () => {
  List.iter(((name, first, second)) => {
    let (config, targets, count, _) = owner();
    let (s, take, _) = capture(config);
    ignore(take());
    let target = Hashtbl.find(targets, "p.a");
    let end_slot = fun
      | `Unsubscribe => P.unsubscribe(s, "p.a")
      | `Eof => P.stop(s)
      | `Finish => target.finish(Left);
    end_slot(first);
    end_slot(second);
    target.emit(`String("stale"));
    target.refresh();
    target.finish(Revoked);
    let expected = first == `Finish ? [terminal("left")] : [];
    check(name, count^ == 1 && !target.current() && take() == expected);
    P.stop(s);
  }, [
    ("unsubscribe then EOF", `Unsubscribe, `Eof),
    ("EOF then unsubscribe", `Eof, `Unsubscribe),
    ("finish then unsubscribe", `Finish, `Unsubscribe),
    ("unsubscribe then finish", `Unsubscribe, `Finish),
  ]);
  List.iter(expire_first => {
    let (config, targets, count, _) = owner(~lease_ms=40, ());
    let (blocked, wake) = Lwt.wait();
    let writes = ref(0);
    let (s, drain, codes) = fixture(~write=_ => {incr(writes); blocked}, config);
    let target = Hashtbl.find(targets, "p.a");
    Lwt.async(() => {
      let* () = Lwt_unix.sleep(expire_first ? 0.08 : 0.);
      Lwt.wakeup(wake, `Error);
      Lwt.return_unit;
    });
    drain();
    Lwt_main.run(Lwt_unix.sleep(0.06));
    target.emit(`Null);
    target.finish(Revoked);
    drain();
    let code = expire_first ? 4000 : 1011;
    check("one close wins pending write", codes^ == [code] && count^ == 1
      && writes^ == 1 && !target.current());
    P.stop(s);
  }, [true, false]);
};

let close_code = ws => {
  let (result, wake) = Lwt.wait();
  let unexpected = () => Lwt.wakeup(wake, -1);
  Dream_pure.Stream.read(fst(ws),
    ~data=(_, _, _, _, _) => unexpected(), ~flush=unexpected,
    ~ping=(_, _, _) => unexpected(), ~pong=(_, _, _) => unexpected(),
    ~close=code => Lwt.wakeup(wake, code), ~exn=exn => Lwt.wakeup_exn(wake, exn));
  result;
};

let wire_close = () => {
  let (participants, targets, count, _) = owner(~lease_ms=150, ());
  let t = runtime(~participants, ~resolve=Lwt.return_some, ~load=_ => Lwt.return("null"),
    ~disconnect=ref(0), F.Fake_adapter.create());
  dream(() => {
    let* a = socket(t);
    let* b = socket(t);
    let* _ = Lwt.both(join(a, "p.a"), join(b, "p.b"));
    let target = Hashtbl.find(targets, "p.b");
    for (_i in 1 to 51) {target.emit(`Null)};
    let* (expired, overflow) = Lwt.both(close_code(a), close_code(b));
    check("Dream close codes", expired == 4000 && overflow == 1011 && count^ == 2);
    Lwt.return_unit;
  });
};

/* Dream hands the close frame of a client to the reader of the server. What the
   server sends goes another way, and the client waits for a close frame there. */
let client_closes = ws =>
  Dream_pure.Stream.forward(
    Dream_pure.Stream.reader(
      ~read=(~data as _, ~flush as _, ~ping as _, ~pong as _, ~close, ~exn as _) => close(1000),
      ~close=ignore,
      ~abort=ignore,
    ),
    fst(ws),
  );

let answered_close = () => {
  let (participants, _, _, _) = owner();
  let managed = runtime(~participants, ~resolve=Lwt.return_some, ~load=_ => Lwt.return("null"),
    ~disconnect=ref(0), F.Fake_adapter.create());
  let closes = (name, t) =>
    dream(() => {
      let* ws = socket(t);
      client_closes(ws);
      let* code = close_code(ws);
      check(name, code == 1000);
      Lwt.return_unit;
    });
  closes("connection with participants", managed);
  closes("ordinary connection", F.make_runtime(F.Fake_adapter.create()));
};

/* The connection lets a ping overtake waiting inputs, so its predicate has
   to agree with the parser on every message. */
let ping_spellings = () => {
  let long = String.make(100000, 'x');
  List.iter(((name, message, expected)) => {
    let parsed = Frame.parse_managed(~private_channel=_ => false, message) == Frame.Ping;
    check(name, Frame.is_ping(message) == expected && parsed == expected);
  }, [
    ("bare word", "ping", true),
    ("object", {|{"type":"ping"}|}, true),
    ("whitespace", "{" ++ String.make(5000, ' ') ++ "\"type\"\n:\t\"ping\"\r\n}" ++ String.make(5000, '\n'), true),
    ("escapes", {|{"\u0074\u0079\u0070\u0065":"\u0070\u0069\u006e\u0067"}|}, true),
    ("block comment", {|{"type":"ping"/* |} ++ long ++ {| */}|}, true),
    ("line comment", {|{"type":"ping"}// |} ++ long, true),
    ("bare key", {|{type:"ping"}|}, true),
    ("extra field", {|{"type":"ping","extra":true}|}, false),
    ("repeated field", {|{"type":"ping","type":"ping"}|}, false),
    ("trailing value", {|{"type":"ping"} 1|}, false),
    ("string", {|"ping"|}, false),
    ("other type", {|{"type":"pong"}|}, false),
    ("capital", "Ping", false),
    ("large input", {|{"type":"select","subscription":"|} ++ long ++ {|"}|}, false),
    ("comment marks in a string", {|{"a":"//|} ++ long ++ {|"}|}, false),
    ("unfinished comment", {|{"type":"ping"}/* |} ++ long, false),
    ("unfinished object", "{", false),
    ("whitespace only", String.make(5000, ' '), false),
  ]);
};

/* One viewer on the real handler whose commands stay pending until released. */
let slow = (~lease_ms) => {
  let (gate, wake) = Lwt.wait();
  let (participants, _, detached, calls) = owner(~lease_ms, ~effect=() => gate, ());
  let t = runtime(~participants, ~resolve=Lwt.return_some, ~load=_ => Lwt.return("null"),
    ~disconnect=ref(0), F.Fake_adapter.create());
  (t, () => Lwt.wakeup(wake, ()), detached, calls);
};
/* A harmless input of any size: leaving an ordinary channel nobody selected. */
let filler = size =>
  {|{"type":"unsubscribe","channel":"|} ++ String.make(size, 'x') ++ {|"}|};
let rec eventually = (~attempts=200, condition) =>
  if (condition()) {Lwt.return(true)} else if (attempts == 0) {Lwt.return(false)} else {
    let* () = Lwt_unix.sleep(0.01);
    eventually(~attempts=attempts - 1, condition);
  };

/* A command that outlasts the lease must not cost a pinging client its
   socket: every spelling of a ping is read and answered while the command
   is still running. */
let heartbeat_during_command = () => {
  let (t, release, _, calls) = slow(~lease_ms=300);
  let padded = "{" ++ String.make(300, ' ') ++ {|"type" : "ping"|} ++ String.make(300, '\n') ++ "}";
  let commented = {|{"type":"ping"/* |} ++ String.make(300, 'c') ++ {| */}|};
  dream(() => {
    let* ws = socket(t);
    let* _ = join(ws, "p.a");
    let* () = send(ws, wire("p.a", 1));
    let beat = ping => {
      let* () = send(ws, ping);
      let* reply = W.receive(fst(ws));
      check("pong while the command is pending", reply == Some(Frame.pong) && calls^ == 1);
      Lwt_unix.sleep(0.1);
    };
    /* Three lease periods. */
    let* () = Lwt_list.iter_s(beat,
      List.concat(List.init(3, _ => ["ping", {|{"type":"ping"}|}, padded])) @ [commented]);
    /* Anything else waits its turn and is not answered as a ping. */
    let* () = send(ws, {|{"type":"ping","extra":true}|});
    let* () = beat("ping");
    release();
    let* settled = read(ws);
    check("ack next, no other pong", settled == ack(1));
    W.close_websocket(ws);
  });
};

/* Only pings overtake. Inputs read while a command is pending run after it
   in arrival order, and the end of input keeps its place behind them. */
let inputs_keep_order = () => {
  let (t, release, detached, calls) = slow(~lease_ms=5000);
  dream(() => {
    let* ws = socket(t);
    let* _ = join(ws, "p.a");
    let* () = send(ws, wire("p.a", 1));
    let* () = send(ws, wire("p.a", 2));
    let* () = send(ws, "ping");
    let* early = W.receive(fst(ws));
    check("ping overtakes a waiting command", early == Some(Frame.pong) && calls^ == 1);
    let* () = send(ws, wire("p.a", 3));
    let* () = W.close_websocket(ws);
    let* () = Lwt_unix.sleep(0.05);
    check("nothing runs or detaches before the first command settles",
      calls^ == 1 && detached^ == 0);
    release();
    /* A sequence gap would end the binding, so three applications prove the
       order; the detach proves the close was handled after them. */
    let* drained = eventually(() => calls^ == 3 && detached^ == 1);
    check("waiting commands, then the close", drained);
    Lwt.return_unit;
  });
};

/* The reader stops at either mark, so one command cannot make the server
   hold an unlimited number of inputs. */
let backpressure = (~size, ~sent, ~kept) => {
  let (t, release, _, _) = slow(~lease_ms=5000);
  dream(() => {
    let* ws = socket(t);
    let* _ = join(ws, "p.a");
    let* () = send(ws, wire("p.a", 1));
    let accepted = ref(0);
    let rec flood = remaining =>
      if (remaining == 0) {Lwt.return_unit} else {
        let* () = send(ws, filler(size));
        incr(accepted);
        flood(remaining - 1);
      };
    let flooding = flood(sent);
    let* _ = eventually(() => accepted^ >= kept);
    let* () = Lwt_unix.sleep(0.05);
    check("reader stops at the mark", accepted^ == kept && Lwt.is_sleeping(flooding));
    release();
    let* () = flooding;
    let* settled = read(ws);
    check("command settles after the flood", settled == ack(1));
    W.close_websocket(ws);
  });
};
let inputs_are_bounded = () => {
  let limit = Realtime_connection.max_buffered_inputs;
  backpressure(~size=1, ~sent=4 * limit, ~kept=limit);
  /* Far fewer inputs than the count mark: the fourth one reaches the byte mark and is kept. */
  backpressure(~size=300000, ~sent=8, ~kept=4);
};

/* Stopping does not wait for the running command. With the buffer full and
   the client silent, the lease closes the socket, the binding detaches and
   the reader ends while the command is still pending; nothing that was
   waiting runs afterwards. */
let saturated_expiry = () => {
  let (t, release, detached, calls) = slow(~lease_ms=400);
  let reading = Realtime_connection.reading;
  dream(() => {
    let before = Hashtbl.copy(reading);
    let* ws = socket(t);
    let* _ = join(ws, "p.a");
    let mine = Hashtbl.fold((id, (), found) =>
      Hashtbl.mem(before, id) ? found : [id, ...found], reading, []);
    let* () = send(ws, wire("p.a", 1));
    let accepted = ref(0);
    let rec flood = remaining =>
      if (remaining == 0) {Lwt.return_unit} else {
        let* () = send(ws, accepted^ == 0 ? wire("p.a", 2) : filler(1));
        incr(accepted);
        flood(remaining - 1);
      };
    Lwt.async(() => Lwt.catch(() => flood(2 * Realtime_connection.max_buffered_inputs), _ => Lwt.return_unit));
    let* full = eventually(() => accepted^ == Realtime_connection.max_buffered_inputs);
    let* code = close_code(ws);
    check("lease closes a saturated socket", full && code == 4000);
    let* released = eventually(() => detached^ == 1);
    let* () = Lwt_unix.sleep(0.05);
    check("detached and reader ended while the command is pending", released && calls^ == 1
      && List.length(mine) == 1 && List.for_all(id => !Hashtbl.mem(reading, id), mine));
    release();
    let* () = Lwt_unix.sleep(0.05);
    check("nothing that was waiting runs", calls^ == 1);
    Lwt.return_unit;
  });
};

/* Whatever identified a request can end the sockets it opened, and hears
   when one has ended by itself. Both kinds of socket honour it. */
let watched = () => {
  let (participants, _, _, _) = owner();
  let ordinary = Middleware.create(
    ~adapter=Adapter.pack((module F.Fake_adapter), F.Fake_adapter.create()),
    ~resolve_subscription=(_, channel) => Lwt.return_some(channel),
    ~load_snapshot=(_, _) => Lwt.return("null"), ());
  let managed = runtime(~participants, ~resolve=Lwt.return_some, ~load=_ => Lwt.return("null"),
    ~disconnect=ref(0), F.Fake_adapter.create());
  let watched_by = (watcher, t) => {
    let request = Dream.request("");
    Dream.set_field(request, Realtime_connection.watcher, watcher);
    let* response = Middleware.websocket(t, request);
    Lwt.return(Option.get(W.get_websocket(response)));
  };
  let opened = t => {
    let close = ref(_ => failwith("not watched"));
    let ended = ref(0);
    let* ws = watched_by(stop => {
      close := stop;
      () => incr(ended);
    }, t);
    let* () = W.send(fst(ws), select("ordinary"));
    let* _ = W.receive(fst(ws));
    Lwt.return((ws, close^, ended));
  };
  List.iter(t => dream(() => {
    let* (ws, close, ended) = opened(t);
    check("told nothing while it is open", ended^ == 0);
    let closed = close_code(ws);
    close(4401);
    let* code = closed;
    let* told = eventually(() => ended^ == 1);
    check("closed with the given code", code == 4401 && told);
    let* (ws, _, ended) = opened(t);
    let* () = W.close_websocket(ws);
    let* told = eventually(() => ended^ == 1);
    check("told once when the client leaves", told);
    /* The owner of the request may be gone before its socket is open. */
    let left = Weak.create(1);
    let heard = ref(0);
    let* () = {
      let* ws = watched_by(stop => {stop(4401); () => incr(heard)}, t);
      Weak.set(left, 0, Some(ws));
      let* code = close_code(ws);
      check("closed before it was used", code == 4401);
      Lwt.return_unit;
    };
    let* () = Lwt.pause();
    Gc.full_major();
    check("and not kept", !Weak.check(left, 0));
    let* once = eventually(() => heard^ == 1);
    check("its watcher hears of the end all the same", once);
    let* _ = opened(t);
    Lwt.return_unit;
  }), [ordinary, managed]);
};

let rotated = last_processed => J.from_string(Frame.private_snapshot(~channel="p.a",
  ~last_processed, ~credential=Replace(`String("new-token")), `String("p.a")));
let replace = (target: M.target) => {
  target.refresh(~credential=Replace(`String("new-token")), ());
  target.finish(Replaced);
  target.finish(Revoked);
  target.emit(`String("late"));
};

let waiting_command = () => {
  let serial = Lwt_mutex.with_lock(Lwt_mutex.create());
  let (gate, release) = Lwt.wait();
  let (guest, targets, detached, calls) = owner();
  let occupancy = ref(None);
  let attempts = ref(0);
  let (s, take, _) = capture(bind(guest, b => {
    let target = Hashtbl.find(targets, "p.a");
    occupancy := Some(target.generation);
    {...b, serial, execution: {...b.execution, authorize: () => {
      incr(attempts);
      if (occupancy^ != Some(target.generation)) {failwith("no longer seated")};
      b.execution.authorize();
    }}};
  }));
  ignore(take());
  let guest_target = Hashtbl.find(targets, "p.a");
  let (host, _, _, _) = owner(~scope={...Guard_contract.alice, principal: "host"},
    ~effect=() => {
      occupancy := None;
      replace(guest_target);
      Lwt.return_unit;
    }, ());
  let (h, host_frames, _) = capture(bind(host, b => {...b, serial,
    execution: {...b.execution, apply: (db, action) => {
      let* () = gate;
      b.execution.apply(db, action);
    }},
  }));
  ignore(host_frames());
  let committing = P.command(h, cmd(1));
  let waiting = P.command(s, cmd(1));
  check("guest queued behind host", Lwt.is_sleeping(waiting));
  Lwt.wakeup(release, ());
  Lwt_main.run(Lwt.join([committing, waiting]));
  Lwt_main.run(P.command(s, cmd(2)));
  check("host committed", host_frames() == [ack(1)]);
  check("rotation wins before guest authorization",
    take() == [rotated(0), terminal("replaced")] && attempts^ == 0
    && calls^ == 0 && detached^ == 1);
  P.stop(h);
  P.stop(s);
};

let executing_command = () => {
  let (gate, release) = Lwt.wait();
  let published = ref(0);
  let (config, targets, detached, calls) = owner(~effect=() => {
    incr(published); Lwt.return_unit;
  }, ());
  let (s, take, _) = capture(bind(config, b => {...b, execution: {
    ...b.execution, apply: (db, action) => {
      let* () = gate;
      b.execution.apply(db, action);
    },
  }}));
  ignore(take());
  let committing = P.command(s, cmd(1));
  replace(Hashtbl.find(targets, "p.a"));
  let later = P.command(s, cmd(2));
  Lwt.wakeup(release, ());
  Lwt_main.run(Lwt.join([committing, later]));
  check("commit, refresh, first terminal", take() == [ack(1), rotated(1), terminal("replaced")]
    && published^ == 1 && calls^ == 1 && detached^ == 1);
  P.stop(s);
};

let authorization_exception = () => {
  let (config, _, detached, calls) = owner();
  let (s, take, _) = capture(bind(config, b => {...b, execution: {
    ...b.execution, authorize: () => failwith(secret),
  }}));
  ignore(take());
  Lwt_main.run(P.command(s, cmd(1)));
  check("authorization exception without terminal", take() == [terminal("resync")]
    && calls^ == 0 && detached^ == 1);
  P.stop(s);
};

let missing_slot = () => without_secrets(() => {
  let (config, targets, _, calls) = owner();
  let (s, take, _) = capture(config);
  ignore(take());
  let dispatch = channel => {
    let frame = Frame.Command(cmd(~channel, 1));
    ignore(Lwt_main.run(Realtime_dispatch.handle(~participant=s,
      ~resolve=(_, _) => Lwt.return_none, ~execute=(_, ~channel as _, _) => failwith("mutation"),
      ~media=None, ~send=_ => failwith("unexpected direct send"), ~close=() => Lwt.return_unit,
      ~subscribe=_ => Lwt.return_none, ~unsubscribe=_ => Lwt.return_unit,
      F.request, [], frame)));
  };
  dispatch("p.unknown");
  check("never selected", take() == [J.from_string(Frame.terminal(~channel="p.unknown", "resync"))]);
  dispatch("ordinary");
  Lwt_main.run(P.command(s, cmd(~channel="ordinary", 1)));
  check("not an ordinary reply channel", take() == []);
  replace(Hashtbl.find(targets, "p.a"));
  dispatch("p.a");
  check("finish pending", take() == [rotated(0), terminal("replaced")]);
  dispatch("p.a");
  check("fully retired", take() == [terminal("resync")] && !P.occupied(s) && calls^ == 0);
  P.stop(s);
});

/* Both viewers serialize with the same owner. A client may dispatch its
   next revision-checked action as soon as it sees the previous ack. */
let command_output = mode => {
  let serial = Lwt_mutex.with_lock(Lwt_mutex.create());
  let revision = ref(0);
  let (peer, peers, _, _) = owner(~scope={...Guard_contract.alice, principal: "bob"}, ());
  let (p, peer_frames, _) = capture(bind(peer, b =>
    {...b, serial, load_snapshot: () => Lwt.return(`Int(revision^))}));
  ignore(peer_frames());
  let (sender, targets, _, _) = owner();
  let fail_view = ref(false);
  let config = bind(sender, b => {
    let target = Hashtbl.find(targets, "p.a");
    let publish = () => {
      check("current generation", target.generation == Hashtbl.find(targets, "p.a").generation);
      switch (mode) {
      | `Leave => target.finish(Left)
      | `Exception => failwith(secret)
      | _ =>
        fail_view := mode == `SnapshotFailure;
        target.refresh();
        Hashtbl.find(peers, "p.a").refresh();
        if (mode == `Events) {target.emit(`String("notice"))};
      };
      Lwt.return_unit;
    };
    {...b, serial,
      load_snapshot: () => fail_view^ ? Lwt.fail_with(secret) : Lwt.return(`Int(revision^)),
      execution: {...b.execution, apply: (_, action) =>
        if (action != `Int(revision^)) {
          Lwt.return(Mutation_result.Ack(Error("stale_revision")));
        } else {
          incr(revision);
          if (mode == `Apply) {
            let* () = publish();
            Lwt.return(Mutation_result.Ack(Ok(())));
          } else {Lwt.return(Mutation_result.Ack_after_commit(publish))};
        },
      },
    };
  });
  let (s, frames, _) = capture(config);
  ignore(frames());
  let snapshot = (last_processed, value) => J.from_string(Frame.private_snapshot(
    ~channel="p.a", ~last_processed, ~credential=Keep, `Int(value)));
  let run = (sequence, seen) => {
    Lwt_main.run(P.command(s, cmd(~action=`Int(seen), sequence)));
    frames();
  };
  let first = run(1, 0);
  switch (mode) {
  | `Leave => check("leave ack before terminal", first == [ack(1), terminal("left")])
  | `Exception => check("publish failed after commit", first == [ack(1), terminal("resync")])
  | `SnapshotFailure =>
    check("no ack without updated view", first == [terminal("resync")]);
    fail_view := false;
    let (next, take, _) = capture(config);
    check("reattach sees commit", List.map(Frame.field("lastProcessed"), take()) == [Some(`Int(1))]);
    P.stop(next);
  | `Events =>
    check("events before ack", List.map(Frame.text("type"), first)
      == [Some("snapshot"), Some("custom"), Some("ack")])
  | `Next =>
    let rec at_ack = (seen, messages) => switch (messages) {
    | [head, ..._] when head == ack(1) => seen
    | [head, ...rest] => at_ack(J.Util.to_int(J.Util.member("payload", head)), rest)
    | [] => failwith("missing ack")
    };
    check("next revision accepted", run(2, at_ack(0, first)) == [snapshot(2, 2), ack(2)]);
  | `Apply | `Publish =>
    check("sender view with settled position before ok", first == [snapshot(1, 1), ack(1)]);
    check("peer view with independent position", peer_frames() == [snapshot(0, 1)]);
    check("duplicate only replays ok", run(1, 0) == [ack(1)]);
    check("conflict order", run(1, 1) == [
      ack(~error="Action ID already used for another request", 1), terminal("resync"),
    ]);
  };
  P.stop(s);
  P.stop(p);
};

let suite = ("participants", [
  Alcotest.test_case("apply refresh before ok", `Quick, () => command_output(`Apply)),
  Alcotest.test_case("publish refresh before ok", `Quick, () => command_output(`Publish)),
  Alcotest.test_case("sender events before ok", `Quick, () => command_output(`Events)),
  Alcotest.test_case("next revision at ack", `Quick, () => command_output(`Next)),
  Alcotest.test_case("leave ack before terminal", `Quick, () => command_output(`Leave)),
  Alcotest.test_case("publish exception after commit", `Quick, () => command_output(`Exception)),
  Alcotest.test_case("refresh failure after commit", `Quick, () => command_output(`SnapshotFailure)),
  Alcotest.test_case("commands before select and after finish", `Quick, missing_slot),
  Alcotest.test_case("replacement beats waiting command", `Quick, waiting_command),
  Alcotest.test_case("replacement follows executing command", `Quick, executing_command),
  Alcotest.test_case("authorization exception resyncs", `Quick, authorization_exception),
  Alcotest.test_case("overlapping active endings", `Quick, overlap),
  Alcotest.test_case("Dream close codes", `Quick, wire_close),
  Alcotest.test_case("a client that closes gets an answer", `Quick, answered_close),
  Alcotest.test_case("generation replacement and credential ordering", `Quick, replacement),
  Alcotest.test_case("independent routing and active EOF", `Quick, routing),
  Alcotest.test_case("lost ack and exact outcomes", `Quick, lost_ack),
  Alcotest.test_case("invalid ID before hooks", `Quick, invalid),
  Alcotest.test_case("expiry during commit", `Quick, expiry),
  Alcotest.test_case("finish during admission", `Quick, revoke_pending),
  Alcotest.test_case("changed scope replay", `Quick, changed_scope),
  Alcotest.test_case("early command and failed baseline", `Quick, initializing),
  Alcotest.test_case("late resolver after expiry", `Quick, late_resolve),
  Alcotest.test_case("ordinary managed writer failure", `Quick, ordinary_failure),
  Alcotest.test_case("aggregate staged bytes", `Quick, staged),
  Alcotest.test_case("in-flight admission cap", `Quick, admission_limit),
  Alcotest.test_case("conflict, gap and uncertain outcome", `Quick, failures),
  Alcotest.test_case("commit survives physical loss", `Quick, committed),
  Alcotest.test_case("Dream sockets, privacy and lease", `Quick, integration),
  Alcotest.test_case("heartbeat spellings", `Quick, ping_spellings),
  Alcotest.test_case("heartbeats during a slow command", `Quick, heartbeat_during_command),
  Alcotest.test_case("waiting inputs keep their order", `Quick, inputs_keep_order),
  Alcotest.test_case("waiting inputs are bounded", `Quick, inputs_are_bounded),
  Alcotest.test_case("expiry with waiting inputs", `Quick, saturated_expiry),
  Alcotest.test_case("sockets that end with their request's owner", `Quick, watched),
  Alcotest.test_case("late attach and writer loss", `Quick, races),
  Alcotest.test_case("long session and eviction", `Quick, positions),
]);
