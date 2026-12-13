/* Exercise the compiled transport with Node's native Fetch and streams.
   data: URLs make the test independent of network access and model APIs. */
open StreamPipeFetch;

module P = Js.Promise;
let (let*) = (promise, fn) => P.then_(fn, promise);

[@mel.module "node:timers/promises"] external nextTurn: unit => P.t(unit) = "setImmediate";
[@mel.module "node:test"] external test: (string, unit => P.t(unit)) => unit = "test";

let collect = url =>
  P.make((~resolve, ~reject as _) => {
    let events = ref([]);
    let pipe = post(~url, ~body="{}");
    let _cancel = StreamPipe.subscribe(pipe, event => {
      events := [event, ...events^];
      switch (event) {
      | Done | Error(_) => resolve(. events)
      | Chunk(_) => ()
      };
    });
    ();
  });

let () = {
  test("UTF-8 chunks are followed by one Done", () => {
    let* events = collect("data:text/plain,%E2%99%A5");
    let* () = nextTurn();
    /* TextDecoder returns a Unicode string, not an OCaml byte string. */
    assert(events^ == [Done, Chunk(Js.String.fromCharCode(0x2665))]);
    P.resolve();
  });
  test("fetch failure emits one error, never Done", () => {
    let* events = collect("data:text/plain;base64,!");
    let* () = nextTurn();
    switch (events^) {
    | [Error(message)] => assert(message != "")
    | _ => failwith("expected one terminal error")
    };
    P.resolve();
  });
  test("unsubscribing before fetch resolves is silent and idempotent", () => {
    let events = ref(0);
    let pipe = post(~url="data:text/plain,early", ~body="{}");
    let cancel = StreamPipe.subscribe(pipe, _ => incr(events));
    cancel();
    cancel();
    let* () = nextTurn();
    assert(events^ == 0);
    P.resolve();
  });
  test("cancelling from the first callback prevents a later Done", () => {
    let events = ref([]);
    let cancel = ref(() => ());
    let pipe = post(~url="data:text/plain,first", ~body="{}");
    cancel := StreamPipe.subscribe(pipe, event => {
      events := [event, ...events^];
      cancel^();
    });
    let* () = nextTurn();
    assert(events^ == [Chunk("first")]);
    P.resolve();
  });
};
