open PokerTypes;

let jsonObject = fields => {
  let dict = Js.Dict.empty();
  fields->Js.Array.forEach(~f=((key, value)) => Js.Dict.set(dict, key, value));
  Js.Json.object_(dict);
};

let intent = (kind, fields) =>
  jsonObject(
    Js.Array.concat(
      ~other=fields,
      [|("version", Js.Json.number(1.0)), ("type", Js.Json.string(kind))|],
    ),
  );

let restore = token => intent("restore", [|("token", Js.Json.string(token))|]);
let join = code => intent("join", [|("code", Js.Json.string(code))|]);
let replay = (number, id) => intent("replay", [|
  ("number", Js.Json.number(float_of_int(number))),
  ("requestId", Js.Json.number(float_of_int(id))),
|]);

let host = () => intent("host", [||]);
let leave = () => intent("leave", [||]);
let deal = () => intent("deal", [||]);
let resume = () => intent("resume", [||]);
let returnToPlay = (~post) =>
  intent("return", [|("choice", Js.Json.string(post ? "post" : "wait"))|]);
let requestTime = turn =>
  intent("time", [|("turn", Js.Json.number(float_of_int(turn)))|]);
let restart = () => intent("restart", [||]);
let selectMode = mode =>
  intent("mode", [|("mode", Js.Json.string(mode))|]);

let act = action => {
  let (kind, amount) =
    switch (action) {
    | Fold => ("fold", None)
    | Check => ("check", None)
    | Call => ("call", None)
    | Bet(amount) => ("bet", Some(amount))
    | RaiseTo(amount) => ("raise", Some(amount))
    | AllIn => ("all_in", None)
    };
  let fields =
    switch (amount) {
    | Some(value) => [|("kind", Js.Json.string(kind)), ("amount", Js.Json.number(float_of_int(value)))|]
    | None => [|("kind", Js.Json.string(kind))|]
    };
  intent("action", [|("action", jsonObject(fields))|]);
};
