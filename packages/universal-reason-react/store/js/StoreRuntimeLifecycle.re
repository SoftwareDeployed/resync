/* StoreRuntimeLifecycle - Promise-based lifecycle tracking for stores.

   Tracks bootstrap readiness, persistence queue depth, and pending optimistic
   action count so consumers can await specific store states without coupling
   to React or DOM APIs. */

type t = {
  storeName: string,
  boot: ref(option(result(unit, exn))),
  persistenceQueueRef: ref(Js.Promise.t(unit)),
  pendingPersistenceRef: ref(int),
  pendingActionIdsRef: ref(array(string)),
  connectionRef: ref(StoreRuntimeTypes.connection_status),
  statusListenersRef: StoreEvents.callback_registry(StoreRuntimeTypes.status),
};

[@melange_only]
external setTimeout: (unit => unit, int) => int = "setTimeout";

[@melange_only]
external clearTimeout: int => unit = "clearTimeout";

[@native_only]
let setTimeout = (_callback, _timeout) => 0;

[@native_only]
let clearTimeout = _id => ();

let make = (~storeName, ()) => {
  storeName,
  boot: ref(None),
  persistenceQueueRef: ref(Js.Promise.resolve()),
  pendingPersistenceRef: ref(0),
  pendingActionIdsRef: ref([||]),
  connectionRef: ref(StoreRuntimeTypes.NotApplicable),
  statusListenersRef: ref([||]),
};

let currentStatus = (lifecycle: t): StoreRuntimeTypes.status => {
  let pendingActions = Array.length(lifecycle.pendingActionIdsRef^);
  let ready =
    switch (lifecycle.boot.contents) {
    | Some(Ok(())) => true
    | _ => false
    };
  {
    ready,
    idle: ready && lifecycle.pendingPersistenceRef^ == 0 && pendingActions == 0,
    connection: lifecycle.connectionRef^,
    pendingPersistence: lifecycle.pendingPersistenceRef^,
    pendingActions,
  };
};

let notifySubscribers = (lifecycle: t) => {
  /* A listener can start work and notify recursively. Don't overwrite the
     nested update with a stale snapshot when the outer notification resumes. */
  lifecycle.statusListenersRef.contents->Js.Array.forEach(~f=((_, listener)) =>
    listener(currentStatus(lifecycle))
  );
};

[@melange_only]
let cause = error => Js.Exn.anyToExnInternal(error);

[@native_only]
let cause = (error: exn) => error;

let trackBoot = (lifecycle: t, bootPromise: Js.Promise.t('a)): Js.Promise.t('a) => {
  lifecycle.boot := None;
  let finish = result => {
    lifecycle.boot := Some(result);
    notifySubscribers(lifecycle);
  };
  bootPromise
  |> Js.Promise.then_(value => {
       finish(Ok(()));
       Js.Promise.resolve(value);
     })
  |> Js.Promise.catch(error => {
       let exn = cause(error);
       finish(Error(exn));
       Js.Promise.reject(exn);
     });
};

let trackPersistenceOp = (lifecycle: t, op: unit => Js.Promise.t('a)): Js.Promise.t('a) => {
  lifecycle.pendingPersistenceRef := lifecycle.pendingPersistenceRef^ + 1;
  notifySubscribers(lifecycle);
  let onDone = () => {
    lifecycle.pendingPersistenceRef :=
      lifecycle.pendingPersistenceRef^ > 0 ? lifecycle.pendingPersistenceRef^ - 1 : 0;
    notifySubscribers(lifecycle);
  };
  let chained =
    lifecycle.persistenceQueueRef^
    |> Js.Promise.then_(() => op())
    |> Js.Promise.then_(result => {
         onDone();
         Js.Promise.resolve(result);
       })
    |> Js.Promise.catch(error => {
         onDone();
         Js.Promise.reject(cause(error));
       });
  lifecycle.persistenceQueueRef :=
    chained
    |> Js.Promise.then_(_ => Js.Promise.resolve())
    |> Js.Promise.catch(_ => Js.Promise.resolve());
  chained;
};

let trackPersistence = (lifecycle: t, op: Js.Promise.t('a)): Js.Promise.t('a) =>
  trackPersistenceOp(lifecycle, () => op);


let markActionPending = (lifecycle: t, actionId: string) => {
  if (!(lifecycle.pendingActionIdsRef^)->Js.Array.some(~f=id => id == actionId)) {
    lifecycle.pendingActionIdsRef :=
      (lifecycle.pendingActionIdsRef^)->Js.Array.concat(~other=[|actionId|]);
    notifySubscribers(lifecycle);
  };
};

let markActionSettled = (lifecycle: t, actionId: string) => {
  let pending =
    (lifecycle.pendingActionIdsRef^)->Js.Array.filter(~f=id => id != actionId);
  if (Array.length(pending) != Array.length(lifecycle.pendingActionIdsRef^)) {
    lifecycle.pendingActionIdsRef := pending;
    notifySubscribers(lifecycle);
  };
};

let markConnectionWaiting = (lifecycle: t) => {
  lifecycle.connectionRef := StoreRuntimeTypes.WaitingForOpen;
  notifySubscribers(lifecycle);
};

let markConnectionOpen = (lifecycle: t) => {
  lifecycle.connectionRef := StoreRuntimeTypes.Open;
  notifySubscribers(lifecycle);
};

let markConnectionNotApplicable = (lifecycle: t) => {
  lifecycle.connectionRef := StoreRuntimeTypes.NotApplicable;
  notifySubscribers(lifecycle);
};

/* A single subscription and deadline cover both boot and pending work.
   Waiting before trackBoot starts observes the same outcome as waiting later. */
let waitFor = (~timeout, ~operation, ~satisfied, lifecycle: t) =>
  Js.Promise.make((~resolve, ~reject) => {
    let listener = ref(None);
    let timer = ref(None);
    let finish = outcome =>
      switch (listener.contents) {
      | None => ()
      | Some(id) =>
        listener := None;
        StoreEvents.Callback.unlisten(~registry=lifecycle.statusListenersRef, id);
        Option.iter(clearTimeout, timer.contents);
        switch (outcome) {
        | Ok(value) => resolve(. value)
        | Error(error) => reject(. error)
        };
      };
    /* An earlier listener may have started more work during this notification. */
    let check = () =>
      switch (lifecycle.boot.contents) {
      | Some(Error(error)) => finish(Error(error))
      | _ => if (satisfied(currentStatus(lifecycle))) {finish(Ok(()))};
      };
    listener := Some(StoreEvents.Callback.listen(~registry=lifecycle.statusListenersRef, _ => check()));
    timer := Some(setTimeout(() =>
      finish(Error(Failure(
        "StoreRuntimeLifecycle." ++ operation ++ " timed out after " ++ string_of_int(timeout) ++ "ms",
      ))),
      timeout,
    ));
    check();
  });

let whenReady = (~timeout: int=10000, lifecycle: t): Js.Promise.t(unit) =>
  waitFor(~timeout, ~operation="whenReady", ~satisfied=(status: StoreRuntimeTypes.status) => status.ready, lifecycle);

let whenIdle = (~timeout: int=10000, lifecycle: t): Js.Promise.t(unit) =>
  waitFor(~timeout, ~operation="whenIdle", ~satisfied=(status: StoreRuntimeTypes.status) => status.idle, lifecycle);

let status = (lifecycle: t): StoreRuntimeTypes.status => currentStatus(lifecycle);

let subscribeStatus =
    (lifecycle: t, callback: StoreRuntimeTypes.status => unit): StoreEvents.listener_id =>
  StoreEvents.Callback.listen(~registry=lifecycle.statusListenersRef, callback);

let unsubscribeStatus = (lifecycle: t, listenerId: StoreEvents.listener_id) =>
  StoreEvents.Callback.unlisten(~registry=lifecycle.statusListenersRef, listenerId);
