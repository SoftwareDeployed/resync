type pending_mutation = (string, StoreJson.json);

let hasPendingMutation = (~actionId: string, pending: array(pending_mutation)) =>
  pending->Js.Array.some(~f=((pendingActionId, _action)) =>
    pendingActionId == actionId
  );

let enqueuePendingMutation =
    (
      ~actionId: string,
      ~action: StoreJson.json,
      pending: array(pending_mutation),
    )
    : array(pending_mutation) =>
  if (hasPendingMutation(~actionId, pending)) {
    pending;
  } else {
    pending->Js.Array.concat(~other=[|(actionId, action)|]);
  };

let removePendingMutation =
    (~actionId: string, pending: array(pending_mutation))
    : array(pending_mutation) =>
  pending->Js.Array.filter(~f=((pendingActionId, _action)) =>
    pendingActionId != actionId
  );

[@melange_only]
module Multiplexed = {
  /* The store explicitly owns one RealtimeClient socket. Sharing this
     handle with a query never shares state with another store or tab. */
  module Socket = RealtimeClient.Socket;
  type subscription_handle = {channel: string, id: int};
  type t = {
    owner: Socket.multiplexed_state,
    mutable disposed: bool,
    mutable nextId: int,
    handles: Hashtbl.t(int, Socket.connection_handle),
    mutable pending: array(pending_mutation),
  };

  let sendFrame = (~frame, t) =>
    !t.disposed && Socket.sendOwnedFrame(t.owner, frame);

  let sendAction = (~actionId, ~action, t) => {
    if (t.disposed || t.owner.manual) {
      false;
    } else if (sendFrame(~frame=RealtimeClient.mutationFrameString(actionId, action), t)) {
      t.pending = removePendingMutation(~actionId, t.pending);
      true;
    } else {
      t.pending = enqueuePendingMutation(~actionId, ~action, t.pending);
      false;
    };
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
      pending->Js.Array.forEach(~f=((id, action)) =>
        sendAction(~actionId=id, ~action, t)->ignore
      );
    };
    /* Legacy mutation replies can carry a different channel from the
       originating store. Keep action-id correlation for those consumers. */
    owner.onAck = Some((id, status, error) =>
      owner.subscriptions->Js.Dict.entries->Js.Array.forEach(~f=((_, callbacks)) =>
        callbacks->Socket.activeCallbacks->Js.Array.forEach(~f=callback =>
          callback.onAck(id, status, error)
        )
      )
    );
    t;
  };

  let subscribe = (
    ~channel, ~updatedAt=0.0, ~onOpen=() => (), ~onClose=() => (),
    ~onPatch, ~onSnapshot, ~onAck, ~onCustom=?, ~onMedia=?, ~onError=?, t,
  ) => {
    if (t.disposed) {invalid_arg("Cannot subscribe to a disposed connection")};
    let id = t.nextId;
    t.nextId = id + 1;
    let handle = Socket.subscribeSynced(
      ~subscription=channel, ~updatedAt, ~onOpen, ~onClose, ~onPatch,
      ~onSnapshot, ~onAck, ~onCustom?, ~onMedia?, ~onError?,
      ~eventUrl=t.owner.eventUrl, ~baseUrl=t.owner.baseUrl, ~owner=t.owner, (),
    );
    Hashtbl.replace(t.handles, id, handle);
    {channel: handle.channelId, id};
  };

  let unsubscribe = (t, handle: subscription_handle) =>
    switch (Hashtbl.find_opt(t.handles, handle.id)) {
    | Some(entry) when entry.channelId == handle.channel =>
      Hashtbl.remove(t.handles, handle.id);
      Socket.disposeHandle(entry);
    | _ => ()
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
        ~onAck as _,
        ~onCustom as _=?,
        ~onMedia as _=?,
        ~onError as _=?,
        _t,
      ) => {
    channel: "",
    id: 0,
  };
  let unsubscribe = (_t, _handle) => ();
  let sendAction = (~actionId as _, ~action as _, _t) => false;
  let sendFrame = (~frame as _, _t) => false;
  let dispose = _t => ();
};
