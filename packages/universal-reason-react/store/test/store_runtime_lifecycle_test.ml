let check_status label expected_pending expected_idle lifecycle =
  let status = StoreRuntimeLifecycle.status lifecycle in
  Alcotest.(check int)
    (label ^ " pending actions")
    expected_pending
    status.StoreRuntimeTypes.pendingActions;
  Alcotest.(check bool)
    (label ^ " idle")
    expected_idle
    status.StoreRuntimeTypes.idle

let suite =
  ( "StoreRuntimeLifecycle",
    [
      Alcotest.test_case "boot errors reach existing and future waiters" `Quick (fun () ->
          let lifecycle = StoreRuntimeLifecycle.make ~storeName:"failure" () in
          let early = StoreRuntimeLifecycle.whenReady lifecycle in
          let failed = StoreRuntimeLifecycle.trackBoot lifecycle (Js.Promise.reject Exit) in
          let expect_failure promise =
            Alcotest.check_raises "original cause" Exit (fun () -> Lwt_main.run promise)
          in
          expect_failure failed;
          expect_failure early;
          expect_failure (StoreRuntimeLifecycle.whenIdle lifecycle);
          Alcotest.(check bool) "not ready" false (StoreRuntimeLifecycle.status lifecycle).ready;
          Alcotest.(check int) "no lingering listeners" 0
            (Array.length !(lifecycle.statusListenersRef)));
      Alcotest.test_case "failed persistence does not poison the queue" `Quick (fun () ->
          let lifecycle = StoreRuntimeLifecycle.make ~storeName:"queue" () in
          Alcotest.check_raises "preserves synchronous exception" Exit (fun () ->
            Lwt_main.run (StoreRuntimeLifecycle.trackPersistenceOp lifecycle (fun () -> raise Exit)));
          let result = StoreRuntimeLifecycle.trackPersistenceOp lifecycle (fun () -> Js.Promise.resolve 7) in
          Alcotest.(check int) "next write" 7 (Lwt_main.run result);
          Alcotest.(check int) "queue empty" 0
            (StoreRuntimeLifecycle.status lifecycle).pendingPersistence);
      Alcotest.test_case "idle waits for persistence started by an earlier listener" `Quick
        (fun () ->
          let lifecycle = StoreRuntimeLifecycle.make ~storeName:"reentrant" () in
          let write, finish = Lwt.wait () in
          let listener = StoreRuntimeLifecycle.subscribeStatus lifecycle (fun status ->
            if status.idle then
              ignore (StoreRuntimeLifecycle.trackPersistence lifecycle write)) in
          let idle = StoreRuntimeLifecycle.whenIdle lifecycle in
          Lwt_main.run (StoreRuntimeLifecycle.trackBoot lifecycle (Js.Promise.resolve ()));
          StoreRuntimeLifecycle.unsubscribeStatus lifecycle listener;
          Alcotest.(check int) "listener started a write" 1
            (StoreRuntimeLifecycle.status lifecycle).pendingPersistence;
          Alcotest.(check bool) "still waiting during write" true (Lwt.is_sleeping idle);
          Lwt.wakeup finish ();
          Alcotest.(check bool) "resolved after write" true (Lwt.state idle = Lwt.Return ()));
      Alcotest.test_case "later listeners see writes started during idle notification" `Quick
        (fun () ->
          let lifecycle = StoreRuntimeLifecycle.make ~storeName:"listeners" () in
          let write, finish = Lwt.wait () in
          let first = StoreRuntimeLifecycle.subscribeStatus lifecycle (fun status ->
            if status.idle then
              ignore (StoreRuntimeLifecycle.trackPersistence lifecycle write)) in
          let last_idle = ref None in
          let second = StoreRuntimeLifecycle.subscribeStatus lifecycle (fun status ->
            last_idle := Some status.idle) in
          Lwt_main.run (StoreRuntimeLifecycle.trackBoot lifecycle (Js.Promise.resolve ()));
          StoreRuntimeLifecycle.unsubscribeStatus lifecycle first;
          Alcotest.(check int) "write outstanding" 1
            (StoreRuntimeLifecycle.status lifecycle).pendingPersistence;
          Alcotest.(check (option bool)) "last notification while writing" (Some false) !last_idle;
          Lwt.wakeup finish ();
          Alcotest.(check (option bool)) "idle after write" (Some true) !last_idle;
          StoreRuntimeLifecycle.unsubscribeStatus lifecycle second);
      Alcotest.test_case "pending actions are tracked by id" `Quick (fun () ->
          let lifecycle = StoreRuntimeLifecycle.make ~storeName:"test" () in
          StoreRuntimeLifecycle.trackBoot lifecycle (Js.Promise.resolve ())
          |> ignore;
          StoreRuntimeLifecycle.markActionPending lifecycle "a";
          StoreRuntimeLifecycle.markActionPending lifecycle "b";
          check_status "two pending" 2 false lifecycle;
          StoreRuntimeLifecycle.markActionSettled lifecycle "a";
          check_status "one pending" 1 false lifecycle;
          StoreRuntimeLifecycle.markActionSettled lifecycle "a";
          check_status "duplicate settle" 1 false lifecycle;
          StoreRuntimeLifecycle.markActionSettled lifecycle "missing";
          check_status "unknown settle" 1 false lifecycle;
          StoreRuntimeLifecycle.markActionSettled lifecycle "b";
          check_status "all settled" 0 true lifecycle);
      Alcotest.test_case "duplicate pending id does not inflate status" `Quick
        (fun () ->
          let lifecycle = StoreRuntimeLifecycle.make ~storeName:"test" () in
          StoreRuntimeLifecycle.trackBoot lifecycle (Js.Promise.resolve ())
          |> ignore;
          StoreRuntimeLifecycle.markActionPending lifecycle "a";
          StoreRuntimeLifecycle.markActionPending lifecycle "a";
          check_status "duplicate pending" 1 false lifecycle;
          StoreRuntimeLifecycle.markActionSettled lifecycle "a";
          check_status "settled once" 0 true lifecycle);
    ] )
