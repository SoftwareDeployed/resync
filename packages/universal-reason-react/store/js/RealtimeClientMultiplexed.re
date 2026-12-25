/* The wire ID keeps its original spelling. Only comparisons use the
   canonical form, including retries queued before the socket opens. */
type recovery = RealtimeClient.recovery = Automatic | Manual;

type pending_mutation = (string, StoreJson.json);

let sameId = (a, b) => String.lowercase_ascii(a) == String.lowercase_ascii(b);

let hasPendingMutation = (~actionId: string, pending: array((string, 'a))) =>
  pending->Js.Array.some(~f=((pendingActionId, _action)) =>
    sameId(pendingActionId, actionId)
  );

let enqueuePendingMutation =
    (
      ~actionId: string,
      ~action,
      pending,
    ) =>
  if (hasPendingMutation(~actionId, pending)) {
    pending;
  } else {
    pending->Js.Array.concat(~other=[|(actionId, action)|]);
  };

let removePendingMutation =
    (~actionId: string, pending) =>
  pending->Js.Array.filter(~f=((pendingActionId, _action)) =>
    !sameId(pendingActionId, actionId)
  );

[@melange_only]
module Multiplexed = {
  /* The store explicitly owns one RealtimeClient socket. Sharing this
     handle with a query never shares state with another store or tab. */
  module Socket = RealtimeClient.Socket;
  type subscription_handle = {
    channel: string,
    id: int,
    socket: Socket.connection_handle,
    onClose: int => unit,
  };
  type t = {
    owner: Socket.multiplexed_state,
    mutable disposed: bool,
    mutable nextId: int,
    handles: Hashtbl.t(int, Socket.connection_handle),
    mutable pending: array((string, (option(Socket.connection_handle), StoreJson.json))),
  };

  let sendFrame = (~frame, t) =>
    !t.disposed && Socket.sendOwnedFrame(t.owner, frame);

  let active = (t, subscription) =>
    !t.disposed &&
    switch (Hashtbl.find_opt(t.handles, subscription.id)) {
    | Some(socket) => socket === subscription.socket
    | None => false
    };

  /* The store owns its replay policy. Never queue a second copy here. */
  let sendMutation = (~subscription, ~actionId, ~action, t) =>
    active(t, subscription) && Socket.sendAction(~handle=subscription.socket, ~actionId, ~action);

  let sendCommand = (~subscription, ~actionId, ~sequence, ~action, t) =>
    active(t, subscription) && Socket.sendCommand(
      ~handle=subscription.socket, ~actionId, ~sequence, ~action,
    );

  let sendPositionedCommand = (~subscription, ~actionId, ~sequence, ~action, t) =>
    active(t, subscription) && subscription.socket.sendWrite(
      ~actionId, ~sequence=Some(sequence), ~action,
    );

  /* Legacy callers may queue a write before registering their one
     subscription. Never guess between multiple subscribers. */
  let sendLegacy = (~actionId, ~action, origin, t) => {
    let handle = switch (origin) {
    | Some(_) => origin
    | None when Hashtbl.length(t.handles) == 1 =>
      Hashtbl.fold((_, socket, _) => Some(socket), t.handles, None)
    | None => None
    };
    switch (handle) {
    | Some(socket) when socket.disposedRef^ => false
    | Some(socket) when Socket.sendAction(~handle=socket, ~actionId, ~action) =>
      t.pending = removePendingMutation(~actionId, t.pending);
      true;
    | None when Hashtbl.length(t.handles) > 1 => false
    | _ =>
      t.pending = enqueuePendingMutation(~actionId, ~action=(handle, action), t.pending);
      false;
    };
  };

  let sendAction = (~actionId, ~action, t) =>
    if (t.disposed || t.owner.manual || t.owner.shared) {
      false;
    } else if (!UUID.isValidKey(actionId)) {
      invalid_arg("actionId must be a valid UUID");
    } else {
      sendLegacy(~actionId, ~action, None, t);
    };

  /* Manual scopes never enqueue or fan out acks, including when callers
     share this handle with other subscriptions. */
  let setManual = t => {
    if (t.owner.shared) {invalid_arg("Set recovery per subscription on a shared owner")};
    t.owner.manual = true;
    Socket.clearReconnectTimeout(t.owner);
    t.pending = [||];
  };
  let closeCode = t => t.owner.closeCode;
  let disconnect = t => if (!t.disposed) {Socket.disconnected(t.owner, 1006)};

  let make = (~eventUrl, ~baseUrl) => {
    let owner = Socket.createOwner(~eventUrl, ~baseUrl, ~key="");
    let t = {owner, nextId: 0, disposed: false, handles: Hashtbl.create(4), pending: [||]};
    owner.onConnected = () => {
      let pending = t.pending;
      t.pending = [||];
      pending->Js.Array.forEach(~f=((actionId, (origin, action))) =>
        sendLegacy(~actionId, ~action, origin, t)->ignore
      );
    };
    t;
  };

  let needsSnapshot = subscription => subscription.socket.needsSnapshot();

  let unsubscribe = (t, handle: subscription_handle) =>
    if (active(t, handle)) {
      Hashtbl.remove(t.handles, handle.id);
      t.pending = t.pending->Js.Array.filter(~f=((_, (origin, _))) =>
        switch (origin) {
        | Some(socket) => socket !== handle.socket
        | None => true
        }
      );
      Socket.disposeHandle(handle.socket);
    };

  let endSubscription = (~code=1006, t, handle) =>
    if (active(t, handle)) {
      unsubscribe(t, handle);
      Socket.safely(() => handle.onClose(code));
    };

  let subscribeChecked = (
    ~channel, ~recovery=?, ~session=?, ~onRegistered=_ => (), ~updatedAt=0.0, ~onOpen=() => (), ~onClose=() => (),
    ~onCloseCode=?, ~onPatch, ~onSnapshot, ~onSnapshotConfirmed=?, ~onAck, ~onCustom=?, ~onMedia=?, ~onError=?, t,
  ) => {
    if (t.disposed) {invalid_arg("Cannot subscribe to a disposed connection")};
    let id = t.nextId;
    t.nextId = id + 1;
    let recovery = Option.value(recovery, ~default=t.owner.manual ? Manual : Automatic);
    let notify = code => {
      Option.iter(handler => handler(code), onCloseCode);
      onClose();
    };
    let registered = ref(None);
    let register = (socket: Socket.connection_handle) => {
      let handle = {channel: socket.channelId, id, socket, onClose: notify};
      registered := Some(handle);
      Hashtbl.replace(t.handles, id, socket);
      onRegistered(handle);
    };
    let close = () => switch (registered^) {
    | Some(handle) when t.owner.manual || recovery == Manual =>
      endSubscription(~code=t.owner.closeCode, t, handle)
    | _ => notify(t.owner.closeCode)
    };
    try {
      let _ = Socket.subscribeChecked(
        ~subscription=channel, ~updatedAt, ~onOpen, ~onClose=close, ~onPatch,
        ~recovery, ~session?, ~onRegistered=register,
        ~onSnapshot, ~onSnapshotConfirmed?, ~onAck, ~onCustom?, ~onMedia?, ~onError?,
        ~eventUrl=t.owner.eventUrl, ~baseUrl=t.owner.baseUrl, ~owner=t.owner, (),
      );
      Option.get(registered^);
    } {
    | exn =>
      Hashtbl.remove(t.handles, id);
      raise(exn);
    };
  };

  let subscribe = (
    ~channel, ~updatedAt=?, ~onOpen=?, ~onClose=?, ~onPatch, ~onSnapshot,
    ~onAck, ~onCustom=?, ~onMedia=?, ~onError=?, t,
  ) =>
    subscribeChecked(
      ~channel, ~updatedAt?, ~onOpen?, ~onClose?, ~onAck, ~onCustom?, ~onMedia?, ~onError?,
      ~onPatch=(~payload, ~timestamp) => {onPatch(~payload, ~timestamp); true;},
      ~onSnapshot=data => {onSnapshot(data); true;},
      t,
    );

  let dispose = t => {
    t.disposed = true;
    t.pending = [||];
    Socket.disposeState(t.owner);
    Hashtbl.iter((_, handle) => Socket.disposeHandle(handle), t.handles);
    Hashtbl.clear(t.handles);
  };
};

[@native_only]
module Multiplexed = {
  type t = unit;
  type subscription_handle = { channel: string, id: int };
  let setManual = _t => ();
  let closeCode = _t => 1006;
  let disconnect = _t => ();
  let make = (~eventUrl as _, ~baseUrl as _) => ();
  let subscribeChecked = (
    ~channel: string, ~recovery as _: option(recovery)=?, ~onRegistered as _: option((subscription_handle => unit))=?,
    ~updatedAt as _: option(float)=?, ~onOpen as _: option((unit => unit))=?, ~onClose as _: option((unit => unit))=?,
    ~onCloseCode as _: option((int => unit))=?,
    ~onPatch as _: ((~payload: StoreJson.json, ~timestamp: float) => bool),
    ~session as _: option(RealtimeClient.sessionBinding)=?,
    ~onSnapshot as _: (StoreJson.json => bool), ~onSnapshotConfirmed as _: option(unit => unit)=?,
    ~onAck as _: ((string, string, option(string)) => unit),
    ~onCustom as _: option((StoreJson.json => unit))=?, ~onMedia as _: option((StoreJson.json => unit))=?,
    ~onError as _: option((string => unit))=?, _t: t,
  ) => {channel, id: 0};

  let subscribe = (
    ~channel, ~updatedAt=?, ~onOpen=?, ~onClose=?, ~onPatch, ~onSnapshot,
    ~onAck, ~onCustom=?, ~onMedia=?, ~onError=?, t,
  ) =>
    subscribeChecked(
      ~channel, ~updatedAt?, ~onOpen?, ~onClose?, ~onAck, ~onCustom?, ~onMedia?, ~onError?,
      ~onPatch=(~payload, ~timestamp) => {onPatch(~payload, ~timestamp); true;},
      ~onSnapshot=data => {onSnapshot(data); true;},
      t,
    );
  let needsSnapshot = _ => false;
  let unsubscribe = (_t, _handle) => ();
  let endSubscription = (~code as _: option(int)=?, _t: t, _handle: subscription_handle) => ();
  let sendAction = (~actionId as _, ~action as _, _t) => false;
  let sendMutation = (~subscription as _, ~actionId as _, ~action as _, _t) => false;
  let sendPositionedCommand = (~subscription as _, ~actionId as _, ~sequence as _: float, ~action as _, _t) => false;
  let sendCommand = (~subscription as _, ~actionId as _, ~sequence as _, ~action as _, _t) => false;
  let sendFrame = (~frame as _, _t) => false;
  let dispose = _t => ();
};

/* One identity, never pooled by URL. The active subscriptions themselves
   are the leases; merely retaining this object does not hold a socket. */
module Owner: {
  type t;
  let make: (~eventUrl: string, ~baseUrl: string, unit) => t;
  let retire: t => unit;
  let isRetired: t => bool;
  let checkEndpoint: (~eventUrl: string, ~baseUrl: string, t) => unit;
  let borrow: t => Multiplexed.t;
  let onRetire: (t, unit => unit) => (unit => unit);
} = {
  type t = {
    eventUrl: string,
    baseUrl: string,
    mutable retired: bool,
    mutable mux: option(Multiplexed.t),
    mutable next: int,
    listeners: Hashtbl.t(int, unit => unit),
  };

  let make = (~eventUrl, ~baseUrl, ()) => {
    eventUrl, baseUrl, retired: false, mux: None, next: 0, listeners: Hashtbl.create(4),
  };

  let isRetired = owner => owner.retired;
  let ensureLive = owner =>
    if (owner.retired) {invalid_arg("Cannot use a retired connection owner")};

  let checkEndpoint = (~eventUrl, ~baseUrl, owner) => {
    ensureLive(owner);
    if (eventUrl != owner.eventUrl || baseUrl != owner.baseUrl) {
      invalid_arg("Store transport must match its connection owner");
    };
  };

  let borrow = owner => {
    ensureLive(owner);
    switch (owner.mux) {
    | Some(mux) => mux
    | None =>
      let mux = Multiplexed.make(~eventUrl=owner.eventUrl, ~baseUrl=owner.baseUrl);
      switch%platform () {
      | Melange => mux.owner.shared = true
      | Native => ()
      };
      owner.mux = Some(mux);
      mux;
    };
  };

  let onRetire = (owner, listener) => {
    ensureLive(owner);
    let id = owner.next;
    owner.next = id + 1;
    Hashtbl.add(owner.listeners, id, listener);
    () => Hashtbl.remove(owner.listeners, id);
  };

  let retire = owner =>
    if (!owner.retired) {
      owner.retired = true;
      Option.iter((mux: Multiplexed.t) => {
        switch%platform () {
        | Melange =>
          let state = mux.owner;
          RealtimeClient.Socket.disposeState(state);
          Js.Dict.entries(state.subscriptions)->Js.Array.forEach(~f=((_, callbacks)) =>
            callbacks->Js.Array.forEach(~f=RealtimeClient.Socket.notifyClosed)
          );
        | Native => ()
        };
        Multiplexed.dispose(mux);
      }, owner.mux);
      owner.mux = None;
      let listeners = Hashtbl.copy(owner.listeners);
      Hashtbl.clear(owner.listeners);
      Hashtbl.iter((_, listener) => try {listener()} { | _ => () }, listeners);
    };
};
