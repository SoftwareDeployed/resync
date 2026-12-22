/* One live subscription, not one channel or WebSocket. Keep UUIDs only,
   not the payloads (which can be private). FIFO eviction bounds both
   memory and the number of operations per delivery. */
let capacity = 1024;

type t = {
  seen: Hashtbl.t(string, unit),
  order: Queue.t(string),
  mutable confirmed: option(float),
  mutable required: option(float),
};

let create = () => {
  seen: Hashtbl.create(16),
  order: Queue.create(),
  confirmed: None,
  required: None,
};

let clear = t => {
  Hashtbl.reset(t.seen);
  Queue.clear(t.order);
  t.confirmed = None;
  t.required = None;
};

/* An absent ID is a legacy event, not a shared key. Invalid metadata is
   rejected at the frame boundary, before touching any listener's window. */
let identity = json =>
  switch (StoreJson.optionalField(~json, ~fieldName="eventId", ~decode=Melange_json.Primitives.string_of_json)) {
  | None => None
  | Some(id) when UUID.isValidKey(id) => Some(String.lowercase_ascii(id))
  | Some(_) => invalid_arg("Invalid eventId")
  };

/* Use doubles for wire revisions: integer addition in Melange wraps at 32 bits. */
let revision = json =>
  switch (StoreJson.optionalField(~json, ~fieldName="revision", ~decode=Melange_json.Primitives.float_of_json)) {
  | None => None
  | Some(n) when n >= 0. && n <= 9007199254740991. && Float.floor(n) == n => Some(n)
  | Some(_) => invalid_arg("Invalid revision")
  };

let remember = (t, id) => {
  if (Queue.length(t.order) == capacity) {
    Hashtbl.remove(t.seen, Queue.take(t.order));
  };
  Queue.add(id, t.order);
  Hashtbl.add(t.seen, id, ());
};

let needsSnapshot = t => Option.is_some(t.required);
let requireSnapshot = (t, revision) => t.required = Some(revision);

type decision =
  | Deliver
  | Ignore
  | RequestSnapshot;

/* Only an opt-in, contiguous patch stream has a revision. A custom event
   may describe the very same change and must not consume its position. */
let accept = (t, id, ~revision) =>
  switch (id, revision) {
  | (None, _) => Deliver
  | (Some(key), _) when Hashtbl.mem(t.seen, key) => Ignore
  | (Some(key), None) =>
    remember(t, key);
    Deliver;
  | (Some(key), Some(next)) =>
    switch (t.confirmed, t.required) {
    | (_, Some(required)) =>
      t.required = Some(max(required, next));
      Ignore;
    | (Some(last), _) when next <= last => Ignore
    | (Some(last), _) when next == last +. 1. =>
      remember(t, key);
      t.confirmed = Some(next);
      Deliver;
    | _ =>
      /* Never infer a baseline from the first delta. LISTEN can precede
         the initial snapshot; later deltas can race a recovery read. */
      requireSnapshot(t, next);
      RequestSnapshot;
    }
  };

let acceptsSnapshot = (t, revision) =>
  switch (revision) {
  | None => t.confirmed == None && t.required == None
  | Some(n) =>
    n >= Option.value(t.confirmed, ~default=0.) && n >= Option.value(t.required, ~default=0.)
  };

let confirmedSnapshot = (t, revision) => {
  t.confirmed = revision;
  t.required = None;
};
