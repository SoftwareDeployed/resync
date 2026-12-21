/* Wire data only: neither the clock nor the transport lives here. */
module Json = Yojson.Basic;

type mutation = {action_id: string, mutation_name: string, action: Json.t};
type t =
  | Ping
  | Select(string)
  | Unsubscribe(string)
  | Mutation(option(string), mutation)
  | InvalidMutation(string, string)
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

let decode_mutation = json =>
  switch (action_id(json), field("action", json)) {
  | (Some(action_id), Some(action)) =>
    switch (text("kind", action)) {
    | Some(mutation_name) =>
      let write = {action_id, mutation_name, action};
      switch (field("channel", json)) {
      | None => Mutation(None, write)
      | Some(`String(channel)) when channel != "" => Mutation(Some(channel), write)
      | _ => InvalidMutation(action_id, "Invalid mutation frame: invalid channel")
      }
    | None => InvalidMutation(action_id, "Invalid mutation frame: missing kind")
    }
  | (None, _) when Option.is_some(field("actionId", json)) =>
    InvalidMutation("", "Invalid mutation frame: actionId must be a valid UUID")
  | (id, _) => InvalidMutation(Option.value(id, ~default=""), "Invalid mutation frame")
  };

let decode = json =>
  switch (text("type", json)) {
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

let encode = fields => Json.to_string(`Assoc(fields));
let pong = encode([("type", `String("pong"))]);
let error = message => encode([("type", `String("error")), ("message", `String(message))]);

let payload = message =>
  try(Json.from_string(message)) {
  | Yojson.Json_error(_) => `String(message)
  };

let patch = (~timestamp, ~channel, message) =>
  encode([
    ("type", `String("patch")), ("channel", `String(channel)),
    ("timestamp", `Float(timestamp)), ("payload", payload(message)),
  ]);

let snapshot = (~channel, message) =>
  encode([
    ("type", `String("snapshot")), ("channel", `String(channel)), ("payload", payload(message)),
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
