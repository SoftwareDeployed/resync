(** Opt-in contract. The scope is resolved before the lookup. A duplicate
    may only replay an Ack, never the original post-commit closure. A
    replay-only miss must not execute the callback. *)
module type Scoped = sig
  val with_claim :
    (module Caqti_lwt.CONNECTION) ->
    Action_claim.t ->
    (unit -> Mutation_result.t Lwt.t) ->
    Mutation_result.t Lwt.t
end

(** Compatibility contract for stores with their own key scheme. *)
module type S = sig
  val with_guard :
    (module Caqti_lwt.CONNECTION) ->
    mutation_name:string ->
    action_id:string ->
    (unit -> Mutation_result.t Lwt.t) ->
    Mutation_result.t Lwt.t

  val record_failed :
    (module Caqti_lwt.CONNECTION) ->
    mutation_name:string ->
    action_id:string ->
    msg:string ->
    (unit, Caqti_error.t) result Lwt.t
end
