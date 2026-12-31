open Melange_json.Primitives;

/* The derived codecs are the wire format. Keep both twins of this module the
   same, so the server and the browser agree. */
[@deriving json]
[@json.allow_extra_fields]
type guest = {id: string};

[@deriving json]
[@json.allow_extra_fields]
type user = {
  id: string,
  role: string,
};

[@deriving json]
type auth_state =
  | Anonymous
  | Guest(guest)
  | Authenticated(user);

let id_of =
  fun
  | Anonymous => None
  | Guest({id})
  | Authenticated({id, _}) => Some(id);

type t = {signal: StoreSignal.t(auth_state)};

let make = (~initial=Anonymous, ()) => {signal: StoreSignal.make(initial)};

let state = t => t.signal.get();
let set_state = (t, next) => t.signal.set(next);
let update = (t, reducer) => t.signal.update(reducer);

let guest = t =>
  switch (t.signal.get()) {
  | Guest(guest) => Some(guest)
  | Anonymous
  | Authenticated(_) => None
  };

let user = t =>
  switch (t.signal.get()) {
  | Anonymous
  | Guest(_) => None
  | Authenticated(user) => Some(user)
  };

let is_authenticated = t =>
  switch (t.signal.get()) {
  | Anonymous
  | Guest(_) => false
  | Authenticated(_) => true
  };

let has_role = (t, role) =>
  switch (t.signal.get()) {
  | Anonymous
  | Guest(_) => false
  | Authenticated(user) => user.role == role
  };

let signal = t => t.signal;
