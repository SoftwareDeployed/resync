/* Untrusted browser frames never name an upstream, choose a mutation's
   scope, or supply snapshots and acknowledgments for other browsers. */
module Json = Js.Json;

type mutation = {actionId: string, action: Json.t};
type command =
  | Select
  | Mutate(mutation);

type message =
  | Ping
  | Subscribe(string)
  | Unsubscribe(string)
  | Write(option(string), mutation)
  | Invalid(int, string);

type reply =
  | Selected(string)
  | Committed(string, string)
  | Rejected(string);

let channel = id =>
  UUID.hasValidFormat(id) ? Some(id->Js.String.toLowerCase) : None;

let field = (data, name) =>
  data->Json.decodeObject->Option.bind(obj => Js.Dict.get(obj, name));

let text = (data, name) => field(data, name)->Option.bind(Json.decodeString);

let decode = data =>
  switch (text(data, "type")) {
  | Some("ping") => Ping
  | Some("unsubscribe") =>
    switch (text(data, "channel")) {
    | Some(id) => Unsubscribe(id->Js.String.toLowerCase)
    | None => Invalid(1008, "Invalid channel")
    }
  | Some("select") =>
    switch (text(data, "subscription")) {
    | Some(selection) => Subscribe(selection)
    | None => Invalid(1008, "Invalid selection")
    }
  | Some("mutation") =>
    switch (text(data, "actionId"), field(data, "action")) {
    | (Some(actionId), Some(action))
        when UUID.isValidKey(actionId)
          && Option.is_some(text(action, "kind")) =>
      switch (field(data, "channel")) {
      | None => Write(None, {actionId, action})
      | Some(raw) =>
        switch (Json.decodeString(raw)->Option.bind(channel)) {
        | Some(id) => Write(Some(id), {actionId, action})
        | None => Invalid(1008, "Invalid channel")
        }
      }
    | _ => Invalid(1008, "Unsupported command")
    }
  | _ => Invalid(1008, "Invalid command")
  };

let parse = data =>
  switch (Json.decodeString(data)) {
  | None => Invalid(1009, "Invalid frame")
  | Some(raw) when String.length(raw) > 65536 => Invalid(1009, "Invalid frame")
  | Some("ping") => Ping
  | Some(raw) =>
    try (decode(Json.parseExn(raw))) {
    | _ => Invalid(1007, "Invalid JSON")
    }
  };

let selection = (~prefix, ~current, subscription) =>
  if (Js.String.startsWith(~prefix, subscription)) {
    switch (channel(Js.String.slice(~start=String.length(prefix), subscription))) {
    | Some(id) when Array.length(current) < 8 || current->Js.Array.includes(~value=id) => Some(id)
    | _ => None
    };
  } else {
    None;
  };

/* Only select grants membership. Older writers sent no channel. */
let writeChannel = (~current, target) =>
  switch (target) {
  | Some(id) when current->Js.Array.includes(~value=id) => Some(id)
  | None when Array.length(current) > 0 => Some(current[0])
  | _ => None
  };

let body = (~subscription, command) => {
  let data = Js.Dict.empty();
  Js.Dict.set(data, "subscription", Json.string(subscription));
  switch (command) {
  | Select => Js.Dict.set(data, "type", Json.string("select"))
  | Mutate({actionId, action}) =>
    Js.Dict.set(data, "type", Json.string("mutation"));
    Js.Dict.set(data, "actionId", Json.string(actionId));
    Js.Dict.set(data, "action", action);
  };
  data->Json.object_->Json.stringify;
};

/* Reject incomplete or cross-channel replies. An ambiguous write must lead
   to resubscription, not a made-up ack or another attempt by the hub. */
let reply = (~channel, ~command, data) => {
  let matches = (frame, kind) =>
    text(frame, "type") == Some(kind) && text(frame, "channel") == Some(channel);
  let snapshot = () =>
    switch (field(data, "snapshot")) {
    | Some(frame) when matches(frame, "snapshot") && Option.is_some(field(frame, "payload")) =>
      Json.stringify(frame)
    | _ => Js.Exn.raiseError("Invalid subscription snapshot")
    };
  switch (command) {
  | Select => Selected(snapshot())
  | Mutate({actionId, _}) =>
    switch (field(data, "ack")) {
    | Some(ack) when matches(ack, "ack") && text(ack, "actionId") == Some(actionId) =>
      switch (text(ack, "status")) {
      | Some("ok") => Committed(snapshot(), Json.stringify(ack))
      | Some("error") => Rejected(Json.stringify(ack))
      | _ => Js.Exn.raiseError("Invalid acknowledgment status")
      }
    | _ => Js.Exn.raiseError("Invalid acknowledgment")
    }
  };
};
