type answer = Js.Promise.t(result(Auth.auth_state, string));

[@melange_only]
module Browser = {
  type response;
  type signal;
  /* Aborts the request, or the reading of its answer. */
  [@mel.scope "AbortSignal"] external after: int => signal = "timeout";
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
        "signal": signal,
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

/* Calls on one holder take turns, in the order they were made. Two calls
   sent at once can be answered in either order, and the later answer would
   win: a refresh overtaken by a sign-out would put the old user back. The
   last call of each holder is kept here, and the holder can still be
   collected. A call has a time limit, or one that hangs would hold up the
   sign-out behind it. */
[@melange_only]
module Turns = {
  type t;
  [@mel.new] external make: unit => t = "WeakMap";
  [@mel.send] [@mel.return undefined_to_opt]
  external last: (t, Auth.t) => option(Js.Promise.t(unit)) = "get";
  [@mel.send] external keep: (t, Auth.t, Js.Promise.t(unit)) => unit = "set";
  let all = make();
};

[@melange_only]
let in_turn = (auth, send: unit => answer): answer => {
  module P = Js.Promise;
  let earlier =
    switch (Turns.last(Turns.all, auth)) {
    | Some(call) => call
    | None => P.resolve()
    };
  /* Nothing below rejects, so one failed call never blocks the next. */
  let mine =
    earlier
    |> P.then_(() => send())
    |> P.catch(error => P.resolve(Error(Browser.describe(error))));
  Turns.keep(Turns.all, auth, mine |> P.then_(_ => P.resolve()));
  mine;
};

[@melange_only]
/* [new_session]: the browser has another session now, even for the same user. */
let call = (~verb, ~url, ~headers, ~timeout, ~body, ~new_session, auth): answer => {
  module P = Js.Promise;
  module Socket = RealtimeClient.Socket;
  in_turn(auth, () => {
    let losses = Socket.losses();
    Browser.fetch(
      url,
      {
        "method": verb,
        "headers": Js.Dict.fromList(headers),
        "body": Js.Undefined.fromOption(body),
        "signal": Browser.after(timeout),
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
             /* The realtime sockets of this page are still whoever it was
                when they opened. One that was lost after the question may be
                newer than this answer. Not so with a new session: it ended the
                old one, and that closed its sockets. */
             Socket.sessionChecked(
               ~changed=new_session || state != Auth.state(auth),
               ~losses=new_session ? Socket.losses() : losses,
             );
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
    |> P.catch(error => P.resolve(Error(Browser.describe(error))))
  });
};

[@melange_only]
let refresh = (~path="/auth", ~headers=[], ~timeout=30000, auth) =>
  call(~verb="GET", ~url=path ++ "/session", ~headers, ~timeout, ~body=None, ~new_session=false, auth);

[@melange_only]
let sign_in = (~path="/auth", ~headers=[], ~timeout=30000, ~body, auth) =>
  call(~verb="POST", ~url=path ++ "/sign-in", ~headers, ~timeout, ~body=Some(body), ~new_session=true, auth);

[@melange_only]
let sign_out = (~path="/auth", ~headers=[], ~timeout=30000, auth) =>
  call(~verb="POST", ~url=path ++ "/sign-out", ~headers, ~timeout, ~body=None, ~new_session=true, auth);

[@melange_only]
let continue_as_guest = (~path="/auth", ~headers=[], ~timeout=30000, auth) =>
  call(~verb="POST", ~url=path ++ "/guest", ~headers, ~timeout, ~body=None, ~new_session=false, auth);

/* The server renders pages; it does not call its own routes. */
[@native_only]
let browser_only = (): answer =>
  Js.Promise.resolve(Error("AuthClient only runs in the browser"));

[@native_only]
let refresh = (~path as _="/auth", ~headers as _=[], ~timeout as _=0, _auth: Auth.t) =>
  browser_only();

[@native_only]
let sign_in =
    (~path as _="/auth", ~headers as _=[], ~timeout as _=0, ~body as _: string, _auth: Auth.t) =>
  browser_only();

[@native_only]
let sign_out = (~path as _="/auth", ~headers as _=[], ~timeout as _=0, _auth: Auth.t) =>
  browser_only();

[@native_only]
let continue_as_guest =
    (~path as _="/auth", ~headers as _=[], ~timeout as _=0, _auth: Auth.t) =>
  browser_only();
