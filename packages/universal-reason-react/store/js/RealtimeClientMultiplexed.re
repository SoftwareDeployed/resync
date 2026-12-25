/* The wire ID keeps its original spelling. Only comparisons use the
   canonical form, including retries queued before the socket opens. */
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
  type subscription_handle = {channel: string, id: int, socket: Socket.connection_handle};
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
    if (t.disposed || t.owner.manual) {
      false;
    } else if (!UUID.isValidKey(actionId)) {
      invalid_arg("actionId must be a valid UUID");
    } else {
      sendLegacy(~actionId, ~action, None, t);
    };

  /* Manual scopes never enqueue or fan out acks, including when callers
     share this handle with other subscriptions. */
  let setManual = t => {
    t.owner.manual = true;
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

  let subscribeChecked = (
    ~channel, ~updatedAt=0.0, ~onOpen=() => (), ~onClose=() => (),
    ~onPatch, ~onSnapshot, ~onSnapshotConfirmed=?, ~onAck, ~onCustom=?, ~onMedia=?, ~onError=?, t,
  ) => {
    if (t.disposed) {invalid_arg("Cannot subscribe to a disposed connection")};
    let id = t.nextId;
    t.nextId = id + 1;
    let handle = Socket.subscribeChecked(
      ~subscription=channel, ~updatedAt, ~onOpen, ~onClose, ~onPatch,
      ~onSnapshot, ~onSnapshotConfirmed?, ~onAck, ~onCustom?, ~onMedia?, ~onError?,
      ~eventUrl=t.owner.eventUrl, ~baseUrl=t.owner.baseUrl, ~owner=t.owner, (),
    );
    Hashtbl.replace(t.handles, id, handle);
    {channel: handle.channelId, id, socket: handle};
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
  let subscribe =
      (
        ~channel as _,
        ~updatedAt as _,
        ~onOpen as _,
        ~onClose as _,
        ~onPatch as _,
        ~onSnapshot as _,
        ~onSnapshotConfirmed as _=?,
        ~onAck as _,
        ~onCustom as _=?,
        ~onMedia as _=?,
        ~onError as _=?,
        _t,
      ) => {
    channel: "",
    id: 0,
  };
  let subscribeChecked = subscribe;
  let needsSnapshot = _ => false;
  let unsubscribe = (_t, _handle) => ();
  let sendAction = (~actionId as _, ~action as _, _t) => false;
  let sendMutation = (~subscription as _, ~actionId as _, ~action as _, _t) => false;
  let sendCommand = (~subscription as _, ~actionId as _, ~sequence as _, ~action as _, _t) => false;
  let sendFrame = (~frame as _, _t) => false;
  let dispose = _t => ();
};
