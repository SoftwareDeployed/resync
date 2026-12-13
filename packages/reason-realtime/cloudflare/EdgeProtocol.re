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
  | Write(mutation)
  | Invalid(int, string);

type reply =
  | Selected(string)
  | Committed(string, string)
  | Rejected(string);

let uuid =
  Js.Re.fromStringWithFlags("^[a-f0-9]{8}-(?:[a-f0-9]{4}-){3}[a-f0-9]{12}$", ~flags="i");

let channel = id =>
  uuid->Js.Re.test(~str=id) ? Some(id->Js.String.toLowerCase) : None;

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
        when actionId != "" && String.length(actionId) <= 128
          && Option.is_some(text(action, "kind")) =>
      Write({actionId, action})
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
