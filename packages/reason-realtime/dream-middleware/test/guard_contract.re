/* Exactly the same write, replay and cursor cases run against both stores.
   SQL supplies two independent connections plus a real transactional effect. */
open Lwt.Syntax;
open Mutation_result;
module G = Action_guard;
let id = n => Printf.sprintf("019ebb8d-9185-74d6-a7b7-%012x", n);
let alice: Action_claim.scope = {principal: "alice", resource: "room:1"};
let payload = Yojson.Basic.from_string({|{"bet":{"chips":3,"cards":[1,2]}}|});
let ok = Ack(Ok(()));
let forbidden = () => failwith("unexpected callback");
let check = (label, b) => Alcotest.(check(bool, label, true, b));
let expect = (label, expected, actual) =>
  switch (expected, actual) {
  | (NoAck, NoAck) => ()
  | (Ack(a), Ack(b)) => check(label, a == b)
  | _ => Alcotest.fail(label)
  };

let write = (~scope=alice, ~action=payload, ~name="bet", ~uppercase=false, run: G.run, n, callback) =>
  G.mutation(
    ~authorize=() => Lwt.return(Ok(scope)),
    ~action_id=uppercase ? String.uppercase_ascii(id(n)) : id(n),
    ~mutation_name=name, ~action, run, callback,
  );

let exercise = (~first: G.run, ~second: G.run, ~effect, ~expire, ~blocked) => {
  let reject = Ack(Error("business rejection: " ++ String.make(4500, 'x')));
  let perform = (n, outcome) => {
    let* () = effect(n);
    Lwt.return(outcome);
  };
  let effects = ref(0);
  let after = Ack_after_commit(() => {incr(effects); Lwt.return_unit;});
  let race = (n, outcome, replay) => {
    let (entered, signal) = Lwt.wait();
    let (gate, release) = Lwt.task();
    let original = write(first, n, () => {
      Lwt.wakeup(signal, ());
      let* () = gate;
      perform(n, outcome);
    });
    let* () = entered;
    let duplicate = write(~uppercase=true, second, n, forbidden);
    let* () = blocked();
    check("other caller waits", Lwt.is_sleeping(duplicate));
    Lwt.cancel(original);
    check("cancellation cannot interrupt a claim", Lwt.is_sleeping(original));
    Lwt.wakeup(release, ());
    let* (result, retry) = Lwt.both(original, duplicate);
    expect("contender gets only the original ack", replay, retry);
    let* () = switch (result) {
    | Ack_after_commit(run) => run()
    | _ => expect("first outcome", outcome, result); Lwt.return_unit
    };
    let* later = write(second, n, forbidden);
    expect("later replay", replay, later);
    Lwt.return_unit;
  };
  let* () = race(2, after, ok);
  let* () = race(3, reject, reject);
  check("effect belongs to original", effects^ == 1);
  let* same = write(~action=Yojson.Basic.from_string({|{"bet":{"cards":[1,2],"chips":3}}|}),
                    second, 2, forbidden);
  expect("recursive order independent", ok, same);
  let* changed = write(~action=Yojson.Basic.from_string({|{"bet":{"cards":[2,1],"chips":3}}|}),
                       second, 3, forbidden);
  expect("array change hides earlier rejection", Action_claim.conflict, changed);
  let* other = write(~name="fold", first, 2, forbidden);
  expect("operation conflict", Action_claim.conflict, other);
  let* () = Lwt_list.iter_s(scope => {
    let* result = write(~scope, first, 3, () => perform(4, ok));
    expect("independent scope", ok, result);
    let* retry = write(~scope, second, 3, forbidden);
    expect("independent replay", ok, retry);
    Lwt.return_unit;
  }, [{...alice, principal: "bob"}, {...alice, resource: "room:2"}]);
  let* empty = write(first, 5, () => perform(5, NoAck));
  expect("no definitive result", NoAck, empty);

  let cursor = G.cursor(~scope=alice, ~last_processed=0);
  let command = (n, pos, callback) =>
    Realtime_actions.command({
      cursor, authorize: () => Lwt.return(Ok(alice)),
      with_claim: (claim, apply) => second(claim, () => apply(None)),
      apply: (_, _) => callback(),
    }, {channel: "private", action_id: id(n), sequence: pos, action: payload});
  let* collision = command(2, 1, forbidden);
  expect("commands share the mutation ledger", Action_claim.conflict, collision);
  check("key conflict did not advance cursor", G.last_processed(cursor) == 0);
  let* gap = command(7, 2, forbidden);
  expect("gap", Action_claim.unavailable, gap);
  let other = G.cursor(~scope=alice, ~last_processed=0);
  let retry = (n, pos) =>
    G.command(other, ~authorize=() => Lwt.return(Ok(alice)), ~action_id=id(n),
      ~action=payload, ~sequence=pos, first, forbidden);
  let* accepted = command(7, 1, () => perform(7, ok));
  expect("command", ok, accepted);
  let* matched = retry(7, 1);
  expect("overlapping cursor replays success", ok, matched);
  check("matching replay restores position", G.last_processed(other) == 1);
  let* replay = command(7, 1, forbidden);
  expect("ordered replay", ok, replay);
  let* reused = command(7, 2, forbidden);
  expect("cannot bind a new position", Action_claim.conflict, reused);
  let* () = expire();
  let* stale = command(7, 1, forbidden);
  expect("evicted position", Action_claim.unavailable, stale);
  let* replaced = command(8, 1, forbidden);
  expect("new UUID cannot bypass cursor", Action_claim.unavailable, replaced);
  let* next = command(8, 2, () => perform(8, reject));
  expect("business rejection still consumes position", reject, next);
  let* matched = retry(8, 2);
  expect("restored cursor continues to next rejection", reject, matched);
  check("rejection restores position", G.last_processed(other) == 2);
  check("cursor independent of receipts", G.last_processed(cursor) == 2);
  let* reused = write(first, 7, () => perform(7, ok));
  expect("unsequenced key reusable beyond retention", ok, reused);
  Lwt.return_unit;
};
