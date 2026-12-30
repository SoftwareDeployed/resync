[@melange_only]
module Browser = {

  [@mel.scope "sessionStorage"] external getItem: string => Js.Null.t(string) = "getItem";
  [@mel.scope "sessionStorage"] external setItem: (string, string) => unit = "setItem";
  [@mel.scope "sessionStorage"] external removeItem: string => unit = "removeItem";
  [@mel.scope "location"] external origin: string = "origin";
  [@mel.scope "location"] external pathname: string = "pathname";
  [@mel.scope "location"] external search: string = "search";
  [@mel.scope "location"] external hash: string = "hash";
  [@mel.scope "history"] external state: Js.Json.t = "state";
  [@mel.scope "history"] external replaceState: (Js.Json.t, string, string) => unit = "replaceState";
  [@mel.scope "history"] external replaceEntry: (Js.Json.t, string) => unit = "replaceState";
  [@mel.scope "window"] external listen: (string, unit => unit) => unit = "addEventListener";
  [@mel.scope "window"] external unlisten: (string, unit => unit) => unit = "removeEventListener";
};

[@melange_only]
module Session = {
  let invitePattern = Js.Re.fromString("^[a-zA-Z0-9_-]{24}$");
  let validInvite = code => invitePattern->Js.Re.test(~str=code);
  let tokenPattern = Js.Re.fromString("^[a-zA-Z0-9_-]{43}$");
  let validToken = token => String.length(token) == 43 && tokenPattern->Js.Re.test(~str=token);
  let key = "poker.session.v1";
  /* Some privacy modes throw or silently drop sessionStorage writes.
     Fall back to this tab's navigation entry, never a URL, localStorage,
     an invite code or a copy of the game. Preserve the router's fields. */
  let readTab = () =>
    try (Browser.getItem(key)->Js.Null.toOption) { | _ => None };
  let readEntry = () =>
    try {
      switch (Js.Json.decodeObject(Browser.state)) {
      | Some(dict) =>
        switch (Js.Dict.get(dict, key)) {
        | Some(value) => Js.Json.decodeString(value)
        | None => None
        }
      | None => None
      }
    } { | _ => None };
  let load = () =>
    switch (readEntry(), readTab()) {
    | (Some(token), _) when validToken(token) => Some(token)
    | (_, Some(token)) when validToken(token) => Some(token)
    | _ => None
    };
  let save = token => {
    try {
      switch (token) {
      | Some(value) => Browser.setItem(key, value)
      | None => Browser.removeItem(key)
      };
    } { | _ => () };
    let stored = readTab() == token;
    if (!stored || readEntry() != None) {
      try {
        let dict = switch (Js.Json.decodeObject(Browser.state)) {
        | Some(previous) => Js.Dict.fromArray(Js.Dict.entries(previous))
        | None => Js.Dict.empty()
        };
        let backup = switch (token) {
        | Some(value) when !stored => Js.Json.string(value)
        | _ => Js.Json.null
        };
        Js.Dict.set(dict, key, backup);
        Browser.replaceEntry(Js.Json.object_(dict), "");
      } { | _ => () };
    };
  };

  let invited = () => Js.String.startsWith(~prefix="#table=", Browser.hash);
  let takeInvite = (~attached, ~join, ~onServerError) => {
    /* Keep the capability out of request URLs, access logs and referrers. */
    if (invited()) {
      let code = Js.String.slice(~start=7, Browser.hash);
      if (!attached) {save(None)};
      Browser.replaceState(Browser.state, "", Browser.pathname ++ Browser.search);
      if (validInvite(code)) {
        join(code);
      } else {
        onServerError("Invalid table link. Ask the host for a new invite.");
      };
    };
  };
  let inviteUrl = code => Browser.origin ++ Browser.pathname ++ "#table=" ++ code;
  let listen = callback => Browser.listen("hashchange", callback);
  let unlisten = callback => Browser.unlisten("hashchange", callback);
};
