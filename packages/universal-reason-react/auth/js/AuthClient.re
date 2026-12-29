type answer = Js.Promise.t(result(Auth.auth_state, string));

[@melange_only]
module Browser = {
  type response;
  [@mel.get] external status: response => int = "status";
  [@mel.send] external text: response => Js.Promise.t(string) = "text";
  external fetch:
    (
      string,
      {
        .
        "method": string,
        "headers": Js.Dict.t(string),
        "body": Js.Undefined.t(string),
      }
    ) =>
    Js.Promise.t(response) =
    "fetch";
  external describe: Js.Promise.error => string = "String";
};

/* The message in {"error": message}, the body of a refused sign-in. */
[@melange_only]
let refusal = text =>
  switch (StoreJson.tryParse(text)) {
  | None => None
  | Some(json) =>
    switch (StoreJson.field(json, "error")) {
    | None => None
    | Some(message) => StoreJson.tryDecode(Melange_json.Of_json.string, message)
    }
  };

[@melange_only]
let call = (~verb, ~url, ~headers, ~body, auth): answer => {
  module P = Js.Promise;
  Browser.fetch(
    url,
    {
      "method": verb,
      "headers": Js.Dict.fromList(headers),
      "body": Js.Undefined.fromOption(body),
    },
  )
  |> P.then_(response =>
       Browser.text(response)
       |> P.then_(text => P.resolve((Browser.status(response), text)))
     )
  |> P.then_(((status, text)) =>
       P.resolve(
         switch (status, StoreJson.tryDecodeString(Auth.auth_state_of_json, text)) {
         | (200, Some(state)) =>
           Auth.set_state(auth, state);
           Ok(state);
         | (200, None) => Error("The server did not answer with a sign-in state")
         | (401, _) =>
           switch (refusal(text)) {
           | Some(message) => Error(message)
           | None => Error("HTTP 401")
           }
         | (status, _) => Error("HTTP " ++ string_of_int(status))
         },
       )
     )
  |> P.catch(error => P.resolve(Error(Browser.describe(error))));
};

[@melange_only]
let refresh = (~path="/auth", ~headers=[], auth) =>
  call(~verb="GET", ~url=path ++ "/session", ~headers, ~body=None, auth);

[@melange_only]
let sign_in = (~path="/auth", ~headers=[], ~body, auth) =>
  call(~verb="POST", ~url=path ++ "/sign-in", ~headers, ~body=Some(body), auth);

[@melange_only]
let sign_out = (~path="/auth", ~headers=[], auth) =>
  call(~verb="POST", ~url=path ++ "/sign-out", ~headers, ~body=None, auth);

/* The server renders pages; it does not call its own routes. */
[@native_only]
let browser_only = (): answer => Js.Promise.resolve(Error("AuthClient only runs in the browser"));

[@native_only]
let refresh = (~path as _="/auth", ~headers as _=[], _auth: Auth.t) => browser_only();

[@native_only]
let sign_in = (~path as _="/auth", ~headers as _=[], ~body as _: string, _auth: Auth.t) =>
  browser_only();

[@native_only]
let sign_out = (~path as _="/auth", ~headers as _=[], _auth: Auth.t) => browser_only();
