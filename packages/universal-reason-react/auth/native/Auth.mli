(** Who is using the application. The same module exists for the server (native)
    and the browser (Melange), so shared code can use it on both sides. *)

type guest = { id : string }
(** A visitor without an account whom the server remembers. The id is random
    and stays the same until this browser signs in or out. *)

type user = {
  id : string;
  role : string;
}
(** A signed-in person. [role] is an application-defined label such as
    ["admin"]. *)

type auth_state =
  | Anonymous
  | Guest of guest
  | Authenticated of user
(** An unknown visitor, a guest or a signed-in user. A guest is not signed
    in. *)

val id_of : auth_state -> string option
(** The id of a guest or of a user, for what both can have, such as a cart. No
    user has the id of a guest. *)

type t
(** A reactive holder of the current [auth_state]. *)

val make : ?initial:auth_state -> unit -> t
(** [make ()] starts [Anonymous]. Pass [~initial] to start with the state that
    the server rendered. *)

val state : t -> auth_state
(** The current state. *)

val set_state : t -> auth_state -> unit
(** Replace the state. Readers of [signal] see the change. *)

val update : t -> (auth_state -> auth_state) -> unit
(** Replace the state with a function of the current one. *)

val guest : t -> guest option
(** The guest, or [None] for anybody else. *)

val user : t -> user option
(** The signed-in user, or [None] for a guest or an unknown visitor. *)

val is_authenticated : t -> bool
(** Whether somebody is signed in. [false] for a guest. *)

val has_role : t -> string -> bool
(** Whether the signed-in user has exactly this role. [false] when nobody is
    signed in. *)

val signal : t -> auth_state StoreSignal.t
(** The underlying store signal, for code that reacts to changes. *)

val guest_to_json : guest -> Melange_json.t
(** JSON for a guest: [{"id":"guest-..."}]. The six codecs below have the names
    [[@@deriving json]] looks for, so a record with a field of one of these types
    can derive its own codec. *)

val guest_of_json : Melange_json.t -> guest
(** Read what [guest_to_json] wrote. Other fields are ignored. Raises
    [Melange_json.Of_json_error] for JSON of another shape. *)

val user_to_json : user -> Melange_json.t
(** JSON for a user: [{"id":"u1","role":"admin"}]. *)

val user_of_json : Melange_json.t -> user
(** Read what [user_to_json] wrote. Other fields are ignored. Raises
    [Melange_json.Of_json_error] for JSON of another shape. *)

val auth_state_to_json : auth_state -> Melange_json.t
(** JSON for a state: [["Anonymous"]], [["Guest",{"id":"guest-..."}]] or
    [["Authenticated",{"id":"u1","role":"admin"}]]. The server and the browser
    write the same JSON. *)

val auth_state_of_json : Melange_json.t -> auth_state
(** Read what [auth_state_to_json] wrote. Raises [Melange_json.Of_json_error]
    for JSON of another shape. *)
