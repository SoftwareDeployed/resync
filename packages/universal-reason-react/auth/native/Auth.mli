(** Who is signed in. The same module exists for the server (native) and the
    browser (Melange), so shared code can use it on both sides. *)

type user = {
  id : string;
  role : string;
}
(** A signed-in person. [role] is an application-defined label such as
    ["admin"]. *)

type auth_state =
  | Anonymous
  | Authenticated of user  (** Either nobody or one user. *)

type t
(** A reactive holder of the current [auth_state]. *)

val make : ?initial:auth_state -> unit -> t
(** [make ()] starts [Anonymous]. Pass [~initial] to start signed in. *)

val state : t -> auth_state
(** The current state. *)

val set_state : t -> auth_state -> unit
(** Replace the state. Readers of [signal] see the change. *)

val update : t -> (auth_state -> auth_state) -> unit
(** Replace the state with a function of the current one. *)

val user : t -> user option
(** The signed-in user, or [None] when anonymous. *)

val is_authenticated : t -> bool
(** Whether somebody is signed in. *)

val has_role : t -> string -> bool
(** Whether the signed-in user has exactly this role. [false] when anonymous. *)

val signal : t -> auth_state StoreSignal.t
(** The underlying store signal, for code that reacts to changes. *)

val user_to_json : user -> Melange_json.t
(** JSON for a user: [{"id":"u1","role":"admin"}]. The four codecs below have
    the names [[@@deriving json]] looks for, so a record with a [user] or an
    [auth_state] field can derive its own codec. *)

val user_of_json : Melange_json.t -> user
(** Read what [user_to_json] wrote. Other fields are ignored. Raises
    [Melange_json.Of_json_error] for JSON of another shape. *)

val auth_state_to_json : auth_state -> Melange_json.t
(** JSON for a state: [["Anonymous"]] or
    [["Authenticated",{"id":"u1","role":"admin"}]]. The server and the browser
    write the same JSON. *)

val auth_state_of_json : Melange_json.t -> auth_state
(** Read what [auth_state_to_json] wrote. Raises [Melange_json.Of_json_error]
    for JSON of another shape. *)
