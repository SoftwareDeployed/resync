let replayActions = (~confirmed, ~records, ~reduce) => {
  let sorted = StoreActionLedger.sortByEnqueuedAt(records);
  let length = Array.length(sorted);
  let rec loop = (index, current) =>
    if (index >= length) {
      current;
    } else {
      let record: StoreActionLedger.entry('action) = sorted[index];
      switch (StoreActionLedger.statusOfString(record.status)) {
      | Pending | Syncing =>
          let next = reduce(current, record);
          loop(index + 1, next);
      | _ => loop(index + 1, current)
      };
    };
  loop(0, confirmed);
};

let selectHydrationBase = (~initialState, ~persistedState, ~timestampOfState) => {
  switch (persistedState) {
  | None => initialState
  | Some(persisted) =>
      let initialTimestamp = timestampOfState(initialState);
      let persistedTimestamp = timestampOfState(persisted);
      if (persistedTimestamp > initialTimestamp) {
        persisted;
      } else {
        initialState;
      };
  };
};

let validateAction = (~state, ~action, ~validate) =>
  switch (validate) {
  | Some(validate) => validate(~state, ~action)
  | None => StoreRuntimeTypes.Allow
  };

let rejectStaleCacheResult = (~currentConfirmedState, ~cachedState, ~timestampOfState) =>
  timestampOfState(cachedState) <= timestampOfState(currentConfirmedState);

let filterResumableRecords = (records) => {
  records
  ->Js.Array.filter(~f=(record: StoreActionLedger.entry('action)) =>
       switch (StoreActionLedger.statusOfString(record.status)) {
       | Pending | Syncing => true
       | _ => false
       }
     );
};

let getPrunableAckedActionIds = (~confirmedTimestamp, ~records) => {
  records
  ->Js.Array.filter(~f=(record: StoreActionLedger.entry('action)) =>
       switch (StoreActionLedger.statusOfString(record.status)) {
       | Acked => UUID.timestamp(record.id) <= confirmedTimestamp
       | _ => false
       }
     )
  ->Js.Array.map(~f=(record: StoreActionLedger.entry('action)) => record.id);
};

let shouldApplyScopeGeneration = (~startedGeneration, ~currentGeneration) =>
  startedGeneration == currentGeneration;

/* A read can be obsolete even within one scope (a patch or a second replay
   request arrived). Identity matters: timestamps can tie. */
let shouldApplyReplay = (~startedGeneration, ~currentGeneration, ~confirmed, ~current, ~superseded) =>
  shouldApplyScopeGeneration(~startedGeneration, ~currentGeneration)
  && confirmed === current
  && !superseded;
