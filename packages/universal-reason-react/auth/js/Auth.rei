/** Who is signed in. The same module exists for the server (native) and the
    browser (Melange), so shared code can use it on both sides. */;

/** A signed-in person. [role] is an application-defined label such as
    ["admin"]. */
type user = {
  id: string,
  role: string,
};

/** Either nobody or one user. */
type auth_state =
  | Anonymous
  | Authenticated(user);

/** A reactive holder of the current [auth_state]. */
type t;

/** [make()] starts [Anonymous]. Pass [~initial] to start signed in. */
let make: (~initial: auth_state=?, unit) => t;

/** The current state. */
let state: t => auth_state;

/** Replace the state. Readers of [signal] see the change. */
let set_state: (t, auth_state) => unit;

/** Replace the state with a function of the current one. */
let update: (t, auth_state => auth_state) => unit;

/** The signed-in user, or [None] when anonymous. */
let user: t => option(user);

/** Whether somebody is signed in. */
let is_authenticated: t => bool;

/** Whether the signed-in user has exactly this role. [false] when anonymous. */
let has_role: (t, string) => bool;

/** The underlying store signal, for code that reacts to changes. */
let signal: t => StoreSignal.t(auth_state);

/** JSON for a user: [{"id":"u1","role":"admin"}]. The four codecs below have
    the names [@deriving json] looks for, so a record with a [user] or an
    [auth_state] field can derive its own codec. */
let user_to_json: user => Melange_json.t;

/** Read what [user_to_json] wrote. Other fields are ignored. Raises
    [Melange_json.Of_json_error] for JSON of another shape. */
let user_of_json: Melange_json.t => user;

/** JSON for a state: [["Anonymous"]] or
    [["Authenticated",{"id":"u1","role":"admin"}]]. The server and the browser
    write the same JSON. */
let auth_state_to_json: auth_state => Melange_json.t;

/** Read what [auth_state_to_json] wrote. Raises [Melange_json.Of_json_error]
    for JSON of another shape. */
let auth_state_of_json: Melange_json.t => auth_state;
