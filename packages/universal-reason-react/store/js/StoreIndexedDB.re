type state_record = {
  scopeKey: string,
  value: StoreJson.json,
  timestamp: float,
};

type ledger_entry('action) = {
  id: string,
  scopeKey: string,
  action: 'action,
  status: string,
  enqueuedAt: float,
  retryCount: int,
  error: option(string),
  /* Whose action it is, and the subscription that it goes over. Rows from
     before this was recorded have neither. */
  identity: option(string),
  subscription: option(string),
};

type action_record = ledger_entry(StoreJson.json);

[@melange_only]
type database = IndexedDB.database;

[@native_only]
type database = unit;

/* Open database with schema upgrade handler */
[@melange_only]
let openDbJs = (name: string) => {
  Js.Promise.make((~resolve, ~reject) => {
    let req = IndexedDB.openRaw(name, 2);
    IndexedDB.setOnsuccess(req, () => resolve(. IndexedDB.resultAsDatabase(req)));
    IndexedDB.setOnerror(req, () =>
      reject(. Failure(
        "IndexedDB open error: "
        ++ IndexedDB.errorMessage(IndexedDB.resultError(req)),
      ))
    );
    IndexedDB.setOnupgradeneeded(req, () => {
      let db = IndexedDB.resultAsDatabase(req);
      let storeNames = IndexedDB.objectStoreNames(db);
      if (!IndexedDB.includes(storeNames, "confirmed_state")) {
        let _ = IndexedDB.createObjectStore(db, "confirmed_state", [%obj {keyPath: "scopeKey"}]);
        ()
      };
      if (!IndexedDB.includes(storeNames, "actions")) {
        let store = IndexedDB.createObjectStore(db, "actions", [%obj {keyPath: "id"}]);
        let _ = IndexedDB.createIndex(store, "scopeKey", "scopeKey", [%obj {unique: false}]);
        ()
      };
    });
  });
};

[@native_only]
let openDbJs = (_name: string) => Js.Promise.resolve(());

/* Get state record by scope key */
[@melange_only]
let getStateJs = (db: database, scopeKey: string) => {
  let tx = IndexedDB.transaction(db, [|"confirmed_state"|], "readonly");
  let store = IndexedDB.objectStore(tx, "confirmed_state");
  Js.Promise.make((~resolve, ~reject) => {
    let req = IndexedDB.getRaw(store, scopeKey);
    IndexedDB.setOnsuccess(req, () => resolve(. IndexedDB.resultAsNullable(req)));
    IndexedDB.setOnerror(req, () => reject(. Failure("IndexedDB get error")));
  });
};

[@native_only]
let getStateJs = (_db, _scopeKey) => Js.Promise.resolve(Js.Nullable.null);

/* Resolve writes on commit, not request success: a later abort can still
   roll back a successful request. */
[@melange_only]
let writeTransaction = (db, name, write) =>
  Js.Promise.make((~resolve, ~reject) => {
    let tx = IndexedDB.transaction(db, [|name|], "readwrite");
    let fail = () => reject(. Failure("IndexedDB write failed: " ++ name));
    IndexedDB.setTxOncomplete(tx, () => {
      let doneValue = ();
      resolve(. doneValue);
    });
    IndexedDB.setTxOnerror(tx, fail);
    IndexedDB.setTxOnabort(tx, fail);
    write(IndexedDB.objectStore(tx, name));
  });

/* Compare in the same read/write transaction so a delayed tab cannot
   overwrite a newer snapshot. Equal timestamps retain last-write behavior. */
[@melange_only]
let setStateJs = (db: database, record: state_record) =>
  writeTransaction(db, "confirmed_state", store => {
    let req = IndexedDB.getRaw(store, record.scopeKey);
    IndexedDB.setOnsuccess(req, () =>
      switch (Js.Nullable.toOption(IndexedDB.resultAsNullable(req))) {
      | Some(previous: state_record) when previous.timestamp > record.timestamp => ()
      | _ =>
        let _ = IndexedDB.putRaw(store, record);
        ();
      }
    );
  });

[@native_only]
let setStateJs = (_db, _record) => Js.Promise.resolve();

/* Get action record by id */
[@melange_only]
let getActionJs = (db: database, id: string) => {
  let tx = IndexedDB.transaction(db, [|"actions"|], "readonly");
  let store = IndexedDB.objectStore(tx, "actions");
  Js.Promise.make((~resolve, ~reject) => {
    let req = IndexedDB.getRaw(store, id);
    IndexedDB.setOnsuccess(req, () => resolve(. IndexedDB.resultAsNullable(req)));
    IndexedDB.setOnerror(req, () => reject(. Failure("IndexedDB get error")));
  });
};

[@native_only]
let getActionJs = (_db, _id) => Js.Promise.resolve(Js.Nullable.null);

/* A delayed retry in another tab must not reopen a settled action.
   Check and update inside the same transaction as the competing writer. */
[@melange_only]
let putActionJs = (db: database, record: action_record) =>
  writeTransaction(db, "actions", store => {
    let req = IndexedDB.getRaw(store, record.id);
    IndexedDB.setOnsuccess(req, () =>
      switch (Js.Nullable.toOption(IndexedDB.resultAsNullable(req))) {
      | Some(previous: action_record) when previous.status == "acked"
          || (previous.status == "failed" && record.status != "acked") => ()
      | _ =>
        let _ = IndexedDB.putRaw(store, record);
        ();
      }
    );
  });

[@native_only]
let putActionJs = (_db, _record) => Js.Promise.resolve();

/* Get the actions that a query of the object store finds */
[@melange_only]
let readActionsJs = (db: database, query) => {
  let tx = IndexedDB.transaction(db, [|"actions"|], "readonly");
  let store = IndexedDB.objectStore(tx, "actions");
  Js.Promise.make((~resolve, ~reject) => {
    let req = query(store);
    IndexedDB.setOnsuccess(req, () => {
      switch (Js.Nullable.toOption(IndexedDB.resultAsNullable(req))) {
      | Some(arr) => resolve(. arr)
      | None => resolve(. [||])
      };
    });
    IndexedDB.setOnerror(req, () => reject(. Failure("IndexedDB getAll error")));
  });
};

/* Get all actions for a scope */
[@melange_only]
let getActionsByScopeJs = (db, scopeKey) =>
  readActionsJs(db, store =>
    IndexedDB.getAllRaw(IndexedDB.index(store, "scopeKey"), scopeKey)
  );

[@native_only]
let getActionsByScopeJs = (_db, _scopeKey) => Js.Promise.resolve([||]);

/* Get the actions of every scope */
[@melange_only]
let getActionsJs = db => readActionsJs(db, store => IndexedDB.getEveryRaw(store));

[@native_only]
let getActionsJs = _db => Js.Promise.resolve([||]);

/* Delete multiple actions by id */
[@melange_only]
let deleteActionsJs = (db: database, ids: array(string)) =>
  writeTransaction(db, "actions", store =>
    ids->Js.Array.forEach(~f=id => {
      let _ = IndexedDB.deleteRaw(store, id);
      ();
    })
  );

[@native_only]
let deleteActionsJs = (_db, _ids) => Js.Promise.resolve();

/* Database cache */
let dbsRef: ref(Js.Dict.t(database)) = ref(Js.Dict.empty());

/* Ensure database is open */
let ensureOpen = (~name: string, ()) =>
  switch (dbsRef.contents->Js.Dict.get(name)) {
  | Some(db) => Js.Promise.resolve(db)
  | None =>
    Js.Promise.then_(
      db => {
        dbsRef.contents->Js.Dict.set(name, db);
        Js.Promise.resolve(db);
      },
      openDbJs(name),
    )
  };

/* Public API */
let getState = (~name: string, ~scopeKey: string, ()) =>
  Js.Promise.then_(
    db =>
      Js.Promise.then_(
        result => Js.Promise.resolve(result->Js.Nullable.toOption),
        getStateJs(db, scopeKey),
      ),
    ensureOpen(~name, ()),
  );

let setState = (~name: string, record: state_record) =>
  Js.Promise.then_(db => setStateJs(db, record), ensureOpen(~name, ()));

let getAction = (~name: string, ~id: string, ()) =>
  Js.Promise.then_(
    db =>
      Js.Promise.then_(
        result => Js.Promise.resolve(result->Js.Nullable.toOption),
        getActionJs(db, id),
      ),
    ensureOpen(~name, ()),
  );

let putAction = (~name: string, record: action_record) =>
  Js.Promise.then_(db => putActionJs(db, record), ensureOpen(~name, ()));

let getActionsByScope = (~name: string, ~scopeKey: string, ()) =>
  Js.Promise.then_(
    db => getActionsByScopeJs(db, scopeKey),
    ensureOpen(~name, ()),
  );

let getActions = (~name: string, ()) =>
  Js.Promise.then_(db => getActionsJs(db), ensureOpen(~name, ()));

let deleteActions = (~name: string, ~ids: array(string), ()) =>
  Js.Promise.then_(db => deleteActionsJs(db, ids), ensureOpen(~name, ()));
