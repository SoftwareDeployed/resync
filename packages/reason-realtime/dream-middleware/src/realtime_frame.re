/* Wire data only: neither the clock nor the transport lives here. */
module Json = Yojson.Basic;

type mutation = {action_id: string, mutation_name: string, action: Json.t};
type command = {channel: string, action_id: string, sequence: int, action: Json.t};
type credential = Keep | Clear | Replace(Json.t);
type t =
  | Attach(string, Json.t)
  | Command(command)
  | InvalidPrivate(option(string))
  | Ping
  | Select(string)
  | Unsubscribe(string)
  | Mutation(option(string), mutation)
  | InvalidMutation(option(string), string, string)
  | Media(string)
  | Malformed
  | Ignore;

let field = (name, json) =>
  switch (json) {
  | `Assoc(fields) => List.assoc_opt(name, fields)
  | _ => None
  };

let text = (name, json) =>
  switch (field(name, json)) {
  | Some(`String(value)) => Some(value)
  | _ => None
  };

let action_id = json =>
  switch (text("actionId", json)) {
  | Some(id) when UUID.isValidKey(id) => Some(id)
  | _ => None
  };

let decode_mutation = json => {
  let channel = switch (text("channel", json)) {
  | Some("") => None
  | other => other
  };
  let invalid = (id, error) => InvalidMutation(channel, id, error);
  switch (action_id(json), field("action", json)) {
  | (Some(action_id), Some(action)) =>
    switch (text("kind", action)) {
    | Some(mutation_name) =>
      let write = {action_id, mutation_name, action};
      switch (field("channel", json)) {
      | None => Mutation(None, write)
      | Some(`String(channel)) when channel != "" => Mutation(Some(channel), write)
      | _ => invalid(action_id, "Invalid mutation frame: invalid channel")
      }
    | None => invalid(action_id, "Invalid mutation frame: missing kind")
    }
  | (None, _) when Option.is_some(field("actionId", json)) =>
    invalid("", "Invalid mutation frame: actionId must be a valid UUID")
  | (id, _) => invalid(Option.value(id, ~default=""), "Invalid mutation frame")
  };
};

/* Never let two decoders disagree about credentials or the request hashed
   by the guard. Bound recursion independently of application validation. */
let rec valid_json = (depth, json: Json.t) =>
  depth <= 64 && switch (json) {
  | `Assoc(fields) =>
    let seen = Hashtbl.create(8);
    List.for_all(((key, value)) =>
      if (Hashtbl.mem(seen, key)) {false} else {
        Hashtbl.add(seen, key, ());
        valid_json(depth + 1, value);
      }, fields);
  | `List(items) => List.for_all(valid_json(depth + 1), items)
  | `Float(n) => Float.is_finite(n)
  | _ => true
  };

let decode_private = (kind, json) => {
  let fields = switch (json) { | `Assoc(fields) => fields | _ => [] };
  let channel = switch (List.filter(((key, _)) => key == "channel", fields)) {
  | [(_, `String(name))] when name != "" => Some(name)
  | _ => None
  };
  switch (channel) {
  | Some(channel) when valid_json(0, json) =>
    switch (kind, List.length(fields), field("payload", json), action_id(json),
            field("sequence", json), field("action", json)) {
    | ("attach", 3, Some(payload), _, _, _) => Attach(channel, payload)
    | ("command", 5, _, Some(action_id), Some(`Int(sequence)), Some(action))
        when sequence > 0 && sequence <= 9007199254740991 =>
      Command({channel, action_id, sequence, action})
    | _ => InvalidPrivate(Some(channel))
    }
  | _ => InvalidPrivate(channel)
  };
};

let decode = json =>
  switch (text("type", json)) {
  | Some(kind) when kind == "attach" || kind == "command" => decode_private(kind, json)
  | Some("ping") => Ping
  | Some("mutation") => decode_mutation(json)
  | Some("select") =>
    switch (text("subscription", json)) {
    | Some(selection) => Select(selection)
    | None => Ignore
    }
  | Some("unsubscribe") =>
    switch (text("channel", json)) {
    | Some(channel) => Unsubscribe(channel)
    | None => Ignore
    }
  | Some("media") =>
    switch (field("payload", json)) {
    | Some(data) => Media(Json.to_string(data))
    | None => Ignore
    }
  | _ => Ignore
  };

let parse = message =>
  message == "ping" ? Ping :
    try(decode(Json.from_string(message))) {
    | Yojson.Json_error(_) => Malformed
    };

/* The only object a managed socket reads as a heartbeat. */
let ping_object = `Assoc([("type", `String("ping"))]);

/* Bytes outside whitespace and comment marks, counted until they exceed
   [limit]. For a message that Yojson reads as the ping object this is the
   exact length of its tokens: no string in it holds a slash, so every
   comment found here is one Yojson skips too. For any other message the
   count is only a filter and can differ from Yojson's. */
let significant = (~limit, message) => {
  let length = String.length(message);
  let rec line = at =>
    at >= length ? length : message.[at] == '\n' ? at + 1 : line(at + 1);
  let rec block = at =>
    at + 1 >= length
      ? length : message.[at] == '*' && message.[at + 1] == '/' ? at + 2 : block(at + 1);
  let rec count = (at, seen) =>
    if (at >= length || seen > limit) {seen} else {
      switch (message.[at]) {
      | ' ' | '\t' | '\n' | '\r' => count(at + 1, seen)
      | '/' when at + 1 < length && message.[at + 1] == '/' => count(line(at + 2), seen)
      | '/' when at + 1 < length && message.[at + 1] == '*' => count(block(at + 2), seen)
      | _ => count(at + 1, seen + 1)
      };
    };
  count(0, 0);
};

/* Whether parse_managed reads this message as a heartbeat. The connection
   asks before it queues an input, so the two must agree on every message and
   this must never raise. The tokens of the ping object take at most 55 bytes
   in any spelling, so a message with more is rejected without parsing it. */
let is_ping = message =>
  message == "ping" || significant(~limit=64, message) <= 64 && (
    switch (Json.from_string(message)) {
    | json => json == ping_object
    | exception _ => false
    }
  );

/* Only opted-in sockets use strict ping and addressed media handling.
   Never route a media frame naming a private target to an ordinary head. */
let parse_managed = (~private_channel, message) =>
  if (message == "ping") {Ping} else {
    try {
      let json = Json.from_string(message);
      switch (decode(json)) {
      | Ping when json != ping_object => Ignore
      | Media(_) as frame =>
        switch (text("channel", json)) {
        | Some(channel) when private_channel(channel) => Ignore
        | _ => frame
        }
      | frame => frame
      };
    } {
    | Yojson.Json_error(_) | Stack_overflow => Malformed
    };
  };

let encode = fields => Json.to_string(`Assoc(fields));
let pong = encode([("type", `String("pong"))]);
let error = message => encode([("type", `String("error")), ("message", `String(message))]);

let payload = message =>
  try(Json.from_string(message)) {
  | Yojson.Json_error(_) => `String(message)
  };

let revision_fields = revision =>
  switch (revision) {
  | None => []
  | Some(n) when n >= 0 && n <= 9007199254740991 => [("revision", `Int(n))]
  | Some(_) => invalid_arg("revision must be a nonnegative safe integer")
  };

/* A producer constructs one renderer per change, not per recipient. Reuse
   the renderer (or the serialized frame) to retransmit that change. */
let event = (~event_id=UUID.make(), kind, fields, data) => {
  if (!UUID.isValidKey(event_id)) {invalid_arg("eventId must be a valid UUID")};
  (~channel, _) => encode([
    ("type", `String(kind)), ("channel", `String(channel)),
    ("eventId", `String(event_id)), ("payload", data), ...fields,
  ]);
};

let custom_event = (~event_id=?, data) => event(~event_id?, "custom", [], data);
let patch_event = (~event_id=?, ~revision=?, ~timestamp, data) =>
  event(~event_id?, "patch", [("timestamp", `Float(timestamp)), ...revision_fields(revision)], data);

/* Adapter messages already have source identities. Lift the metadata to
   the wire envelope without changing what old patch decoders receive. */
let patch = (~timestamp, ~channel, message) => {
  let data = payload(message);
  let metadata = List.filter_map(
    name => Option.map(value => (name, value), field(name, data)),
    ["eventId", "revision"],
  );
  encode([
    ("type", `String("patch")), ("channel", `String(channel)),
    ("timestamp", `Float(timestamp)), ("payload", data), ...metadata,
  ]);
};

/* Compatibility for hand-written Dream broadcasts. This boundary is
   before fan-out; a call without a producer ID is a new emission. */
let identify_broadcast = message =>
  switch (payload(message)) {
  | `Assoc(fields) as frame =>
    switch (text("type", frame), field("eventId", frame)) {
    | (Some("custom" | "patch"), None) =>
      encode([("eventId", `String(UUID.make())), ...fields])
    | _ => message
    }
  | _ => message
  };

let snapshot = (~snapshot_revision=?, ~channel, message) => {
  let data = payload(message);
  let revision = Option.bind(snapshot_revision, get => get(~channel, data));
  encode([
    ("type", `String("snapshot")), ("channel", `String(channel)), ("payload", data),
    ...revision_fields(revision),
  ]);
};

let private_snapshot = (~channel, ~last_processed, ~credential, data) => {
  if (last_processed < 0 || last_processed > 9007199254740991) {
    invalid_arg("Invalid command position");
  };
  let change = switch (credential) {
  | Keep => []
  | Clear => [("credential", `Null)]
  | Replace(value) => [("credential", value)]
  };
  encode([
    ("type", `String("snapshot")), ("channel", `String(channel)),
    ("lastProcessed", `Int(last_processed)), ("payload", data), ...change,
  ]);
};

let terminal = (~channel, message) => encode([
  ("type", `String("error")), ("channel", `String(channel)), ("message", `String(message)),
]);

let ack = (~channel, ~action_id, ~status, ~error=?, ()) => {
  let fields = [
    ("type", `String("ack")), ("channel", `String(channel)),
    ("actionId", `String(action_id)), ("status", `String(status)),
  ];
  switch (error) {
  | Some(reason) => encode([("error", `String(reason)), ...fields])
  | None => encode(fields)
  };
};

/* Queue entries are already serialized frames. Don't decode and re-encode them. */
let batch = messages =>
  switch (messages) {
  | [] => None
  | [single] => Some(single)
  | _ => Some({|{"type":"batch","messages":[|} ++ String.concat(",", messages) ++ "]}")
  };
