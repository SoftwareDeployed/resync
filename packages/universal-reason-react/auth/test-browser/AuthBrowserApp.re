/* The page of AuthBrowserTest. It subscribes to every inbox from the start,
   as an application does whose stores mount before anybody signs in, and
   writes down what arrives. */
type element;
[@mel.scope "document"] external byId: string => element = "getElementById";
[@mel.get] external text: element => string = "textContent";
[@mel.set] external setText: (element, string) => unit = "textContent";
[@mel.send] external on: (element, string, unit => unit) => unit = "addEventListener";
[@mel.scope ("window", "location")] external search: string = "search";
external fetch: string => Js.Promise.t('response) = "fetch";

let note = (id, words) => {
  let element = byId(id);
  setText(element, text(element) ++ "[" ++ words ++ "]");
};
let string = StoreJson.tryDecode(Melange_json.Of_json.string);

let auth = Auth.make();
let show = (answer: result(Auth.auth_state, string)) => {
  note("who",
    switch (answer) {
    | Ok(Authenticated(user)) => user.id
    | Ok(Guest(guest)) => guest.id
    | Ok(Anonymous) => "nobody"
    | Error(message) => message
    });
  Js.Promise.resolve();
};

let listen = channel =>
  ignore(
    RealtimeClient.Socket.subscribeSynced(
      ~subscription=channel,
      ~updatedAt=0.,
      ~onPatch=(~payload, ~timestamp as _) =>
        note("inbox", channel ++ " got " ++ Option.value(string(payload), ~default="?")),
      ~onSnapshot=_ => note("inbox", channel ++ " open"),
      ~onAck=(_, _, _) => (),
      ~eventUrl="/_events",
      ~baseUrl="",
      (),
    ),
  );

/* A socket that this page opens itself and that nothing opens again. */
module Raw = {
  type t;
  type closing;
  [@mel.get] external code: closing => int = "code";
  [@mel.set] external onClose: (t, closing => unit) => unit = "onclose";
  [@mel.new] external make: string => t = "WebSocket";
  [@mel.set] external onOpen: (t, unit => unit) => unit = "onopen";
  [@mel.set] external onError: (t, unit => unit) => unit = "onerror";
};

let click = (id, send) => on(byId(id), "click", () => ignore(send() |> Js.Promise.then_(show)));

let () =
  switch (Js.String.split(~sep="?socket=", search)) {
  | [|"", url|] =>
    let socket = Raw.make(url);
    Raw.onOpen(socket, () => note("socket", "open"));
    Raw.onError(socket, () => note("socket", "refused"));
    Raw.onClose(socket, event => note("socket", "closed " ++ Js.Int.toString(Raw.code(event))));
  | _ =>
    click("ada", () => {
      ignore(fetch("/slow") |> Js.Promise.then_(_ => {note("who", "slow answered"); Js.Promise.resolve()}));
      AuthClient.sign_in(~body="ada", auth);
    });
    click("bob", () => AuthClient.sign_in(~body="bob", auth));
    click("out", () => AuthClient.sign_out(auth));
    click("refresh", () => AuthClient.refresh(auth));
    Js.Array.forEach(~f=listen, [|"news", "inbox-ada", "inbox-bob"|]);
  };
