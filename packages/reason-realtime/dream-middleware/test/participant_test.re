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

let owner = (~lease_ms=15000, ~gate=Lwt.return_unit, ~effect=() => Lwt.return_unit, ()) => {
  let targets = Hashtbl.create(8);
  let detached = ref(0);
  let calls = ref(0);
  let receipts = In_memory_action_store.create();
  let cursor = Action_guard.cursor(~scope=Guard_contract.alice, ~last_processed=0);
  let serial = Lwt_mutex.with_lock(Lwt_mutex.create());
  let participants = M.participants(~lease_ms,
    ~private_channel=String.starts_with(~prefix="p."),
    ~attach=(_, target, payload) => {
      if (payload != `String(secret)) {failwith(secret)};
      Hashtbl.replace(targets, target.channel, target);
      let* () = gate;
      Lwt.return(Ok({
        M.credential: Replace(`String(secret)),
        load_snapshot: () => Lwt.return(`String(target.channel)),
        serial,
        detach: () => {incr(detached); Lwt.return_unit},
        execution: {
          cursor,
          authorize: () => Lwt.return(Ok(Guard_contract.alice)),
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
  let (participants, targets, detached, calls) = owner(~lease_ms=500, ());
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
    let frame = J.from_string(Option.get(data));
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
    let* first = join(a, "p.a");
    check("credential", Realtime_frame.text("credential", first) == Some(secret));
    let* _ = join(b, "p.b");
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
    let* () = send(a, Printf.sprintf(
      {|{"type":"command","channel":"p.a","actionId":"%s","sequence":1,"action":"private-test-secret"}|},
      F.action_id(1)));
    let* _ = read(a, "p.a", "ack");
    check("command executed", calls^ == 1);
    old.finish(Left);
    let* _ = read(a, "p.a", "error");
    let* replacement = join(b, "p.new");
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
    check("replacement remains", Hashtbl.find(targets, "p.new").current());
    let* eof = W.receive(fst(b));
    check("lease closes without input", eof == None);
    check("one detach per binding", detached^ == 4);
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

let suite = ("participants", [
  Alcotest.test_case("conflict, gap and uncertain outcome", `Quick, failures),
  Alcotest.test_case("commit survives physical loss", `Quick, committed),
  Alcotest.test_case("Dream sockets, privacy and lease", `Quick, integration),
  Alcotest.test_case("late attach and writer loss", `Quick, races),
  Alcotest.test_case("long session and eviction", `Quick, positions),
]);
