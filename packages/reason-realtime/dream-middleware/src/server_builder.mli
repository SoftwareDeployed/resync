type t

val make :
  ?doc_root:string ->
  ?doc_root_var:string ->
  ?db_uri:string ->
  ?db_url_var:string ->
  ?interface:string ->
  ?interface_var:string ->
  ?port:int ->
  ?port_var:string ->
  ?default_interface:string ->
  ?default_port:int ->
  unit -> t

val doc_root : t -> string
val db_uri : t -> string option

val with_packed_adapter : Adapter.packed -> t -> t

val with_middleware :
  resolve_subscription:(Dream.request -> string -> string option Lwt.t) ->
  load_snapshot:(Dream.request -> string -> string Lwt.t) ->
  (* Only adds the authenticated snapshot route when RESYNC_CLOUDFLARE=true.
     The direct WebSocket handler is always registered. *)
  ?edge_token:string ->
  ?handle_mutation:(Middleware.broadcast_fn -> Dream.request -> db:(module Caqti_lwt.CONNECTION) -> action_id:string -> mutation_name:string -> Yojson.Basic.t -> Mutation_result.t Lwt.t) ->
  ?handle_mutation_without_db:Middleware.handle_mutation_without_db ->
  ?dispatch_mutation:Middleware.dispatch_mutation ->
  ?validate_mutation:(Dream.request -> Yojson.Basic.t -> (unit, string) result Lwt.t) ->
  ?handle_media:(Middleware.broadcast_fn -> Dream.request -> string -> string -> (unit, string) result Lwt.t) ->
  ?handle_disconnect:(Middleware.broadcast_fn -> string -> unit Lwt.t) ->
  t -> t

val with_routes : Dream.route list -> t -> t

val ui_routes : doc_root:string -> Dream.route list

val with_pre_start : (unit -> unit) -> t -> t

val with_dream_middleware : Dream.middleware -> t -> t
(** Wrap the realtime endpoint and every route added with [with_routes] in a
    Dream middleware. The first middleware added is the outermost. The
    readiness probe [/readyz] is not wrapped, so a middleware that refuses
    requests cannot fail a health check. Middlewares run inside the SQL pool,
    so one may use [Dream.sql]. *)

val handler : t -> Dream.handler
(** Everything [run] serves as one handler: the realtime endpoint, [/readyz],
    the added routes and the Dream middlewares around them. It leaves out the
    SQL pool, the logger and the listening socket. Use it to test a server in
    process. *)

val run : t -> unit
