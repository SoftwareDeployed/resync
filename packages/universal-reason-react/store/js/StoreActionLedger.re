type status =
  | Pending
  | Syncing
  | Acked
  | Failed;

type entry('action) = StoreIndexedDB.ledger_entry('action);
type t = entry(StoreJson.json);

let ackTimeoutMs = 5000;
let maxRetries = 3;

let statusToString = status =>
  switch (status) {
  | Pending => "pending"
  | Syncing => "syncing"
  | Acked => "acked"
  | Failed => "failed"
  };

let statusOfString = status =>
  switch (status) {
  | "pending" => Pending
  | "syncing" => Syncing
  | "acked" => Acked
  | "failed" => Failed
  | _ => Pending
  };

let isTerminalStatus = status =>
  switch (status) {
  | Acked
  | Failed => true
  | Pending
  | Syncing => false
  };

let shouldAcceptAck = status => !isTerminalStatus(status);

let shouldSendOnOpen = status =>
  switch (status) {
  | Pending
  | Syncing => true
  | Acked
  | Failed => false
  };

let make =
    (~id: string, ~scopeKey: string, ~identity=?, ~subscription=?, ~action: 'action, ())
    : entry('action) => {
  id,
  scopeKey,
  action,
  status: statusToString(Pending),
  enqueuedAt: Js.Date.now(),
  retryCount: 0,
  error: None,
  identity,
  subscription,
};

let put = (~storeName: string, record: t) =>
  StoreIndexedDB.putAction(~name=storeName, record);

let get = (~storeName: string, ~id: string, ()) =>
  StoreIndexedDB.getAction(~name=storeName, ~id, ());

let getByScope = (~storeName: string, ~scopeKey: string, ()) =>
  StoreIndexedDB.getActionsByScope(~name=storeName, ~scopeKey, ());

let updateStatus = (~storeName: string, ~id: string, ~status: status, ~error: option(string)=?, ()) =>
  Js.Promise.then_(
    current =>
      switch (current) {
      | Some(record) =>
        put(
          ~storeName,
          {
            ...record,
            status: statusToString(status),
            error,
          },
        )
      | None => Js.Promise.resolve()
      },
    get(~storeName, ~id, ()),
  );

let deleteByIds = (~storeName: string, ~ids: array(string), ()) =>
  StoreIndexedDB.deleteActions(~name=storeName, ~ids, ());

/* Ids are made in order as well, which decides within one millisecond. */
let compareByEnqueuedAt = (a: entry('action), b: entry('action)) =>
  if (a.enqueuedAt < b.enqueuedAt) {
    (-1);
  } else if (a.enqueuedAt > b.enqueuedAt) {
    1;
  } else {
    compare(a.id, b.id);
  };

[@melange_only]
let sortByEnqueuedAt = (records: array(entry('action))) => {
  let copy = Js.Array.slice(~start=0, ~end_=Array.length(records), records);
  Js.Array.sortInPlaceWith(~f=compareByEnqueuedAt, copy);
};

[@native_only]
let sortByEnqueuedAt = (records: array(entry('action))) => {
  let copy = Array.copy(records);
  Array.stable_sort(compareByEnqueuedAt, copy);
  copy;
};
