/** Who is using the application. The same module exists for the server (native)
    and the browser (Melange), so shared code can use it on both sides. */;

/** A visitor without an account whom the server remembers. The id is random
    and stays the same until this browser signs in or out. */
type guest = {id: string};

/** A signed-in person. [role] is an application-defined label such as
    ["admin"]. */
type user = {
  id: string,
  role: string,
};

/** An unknown visitor, a guest or a signed-in user. A guest is not signed
    in. */
type auth_state =
  | Anonymous
  | Guest(guest)
  | Authenticated(user);

/** The id of a guest or of a user, for what both can have, such as a cart. No
    user has the id of a guest. */
let id_of: auth_state => option(string);

/** A reactive holder of the current [auth_state]. */
type t;

/** [make()] starts [Anonymous]. Pass [~initial] to start with the state that
    the server rendered. */
let make: (~initial: auth_state=?, unit) => t;

/** The current state. */
let state: t => auth_state;

/** Replace the state. Readers of [signal] see the change. */
let set_state: (t, auth_state) => unit;

/** Replace the state with a function of the current one. */
let update: (t, auth_state => auth_state) => unit;

/** The guest, or [None] for anybody else. */
let guest: t => option(guest);

/** The signed-in user, or [None] for a guest or an unknown visitor. */
let user: t => option(user);

/** Whether somebody is signed in. [false] for a guest. */
let is_authenticated: t => bool;

/** Whether the signed-in user has exactly this role. [false] when nobody is
    signed in. */
let has_role: (t, string) => bool;

/** The underlying store signal, for code that reacts to changes. */
let signal: t => StoreSignal.t(auth_state);

/** JSON for a guest: [{"id":"guest-..."}]. The six codecs below have the names
    [@deriving json] looks for, so a record with a field of one of these types
    can derive its own codec. */
let guest_to_json: guest => Melange_json.t;

/** Read what [guest_to_json] wrote. Other fields are ignored. Raises
    [Melange_json.Of_json_error] for JSON of another shape. */
let guest_of_json: Melange_json.t => guest;

/** JSON for a user: [{"id":"u1","role":"admin"}]. */
let user_to_json: user => Melange_json.t;

/** Read what [user_to_json] wrote. Other fields are ignored. Raises
    [Melange_json.Of_json_error] for JSON of another shape. */
let user_of_json: Melange_json.t => user;

/** JSON for a state: [["Anonymous"]], [["Guest",{"id":"guest-..."}]] or
    [["Authenticated",{"id":"u1","role":"admin"}]]. The server and the browser
    write the same JSON. */
let auth_state_to_json: auth_state => Melange_json.t;

/** Read what [auth_state_to_json] wrote. Raises [Melange_json.Of_json_error]
    for JSON of another shape. */
let auth_state_of_json: Melange_json.t => auth_state;
