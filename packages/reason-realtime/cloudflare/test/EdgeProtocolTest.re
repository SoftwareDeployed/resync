/* Exercise the same browser frame decoder and membership decision as the hub. */
open EdgeProtocol;
[@mel.module "node:test"] external test: (string, unit => unit) => unit = "test";

let recent = "550e8400-e29b-41d4-a716-446655440000";
let origin = "019ebb8d-9185-74d6-a7b7-ed347907b650";
let key = "019ebb8d-9185-74d6-a7b7-ed347907b651";
let target = (~current, channel) => {
  let fields = Js.Dict.empty();
  Js.Dict.set(fields, "type", Json.string("mutation"));
  Js.Dict.set(fields, "actionId", Json.string(key));
  Js.Dict.set(fields, "action", Json.parseExn({|{"kind":"add"}|}));
  Option.iter(value => Js.Dict.set(fields, "channel", value), channel);
  switch (decode(Json.object_(fields))) {
  | Write(target, mutation) =>
    assert(mutation.actionId == key);
    writeChannel(~current, target);
  | Invalid(1008, _) => None
  | _ => failwith("unexpected write frame")
  };
};

let () = {
  let current = [|recent, origin|];
  test("an explicit channel picks an existing membership, not the last select", () => {
    assert(target(~current, Some(Json.string(String.uppercase_ascii(origin)))) == Some(origin));
    assert(target(~current, None) == Some(recent));
  });
  test("the snapshot-only edge preserves revisions and never accepts browser events", () => {
    let snapshot = Json.parseExn({|{"type":"snapshot","channel":"|} ++ origin
      ++ {|","revision":42,"payload":{"cursor":42}}|});
    let response = Js.Dict.empty();
    Js.Dict.set(response, "snapshot", snapshot);
    assert(reply(~channel=origin, ~command=Select, Json.object_(response)) == Selected(Json.stringify(snapshot)));
    let fake = Json.parseExn({|{"type":"custom","eventId":"|} ++ key ++ {|","payload":"fake"}|});
    switch (decode(fake)) {
    | Invalid(_, _) => ()
    | _ => failwith("accepted browser event")
    };
  });
  test("a missing membership or malformed channel never falls back to a peer", () => {
    assert(target(~current=[||], None) == None);
    assert(target(~current, Some(Json.string(key))) == None);
    assert(target(~current, Some(Json.string(""))) == None);
    assert(target(~current, Some(Json.null)) == None);
  });
};
