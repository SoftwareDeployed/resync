(* Public entry points and transport wiring. The protocol, execution policy,
   membership, outbound queue and Dream lifecycle own their respective state. *)
module Frame = Realtime_frame
module Actions = Realtime_actions
module Dispatch = Realtime_dispatch
module Delivery = Realtime_delivery
module Membership = Realtime_membership
module Connection = Realtime_connection

type broadcast_fn = Actions.broadcast_fn
type handle_mutation = Actions.handle_mutation
type handle_mutation_without_db = Actions.handle_mutation_without_db
type dispatch_mutation = Actions.dispatch_mutation

type t = {
  membership : Membership.t;
  participants : Membership.participants option;
  resolve_subscription : Dream.request -> string -> string option Lwt.t;
  load_snapshot : Dream.request -> string -> string Lwt.t;
  snapshot_revision : (channel:string -> Yojson.Basic.t -> int option) option;
  execute : Actions.t;
  media : (Dream.request -> string -> string -> (unit, string) result Lwt.t) option;
}

let create ?participants ~adapter ~resolve_subscription ~load_snapshot ?snapshot_revision ?handle_mutation
    ?handle_mutation_without_db ?dispatch_mutation ?validate_mutation
    ?handle_media ?handle_disconnect
    ?action_store ?authorize_action ?scoped_action_store
    ?memory_receipt_capacity ?memory_receipt_ttl
    ?(use_db = Dream.sql) () =
  if Option.is_some action_store && Option.is_some authorize_action then
    invalid_arg "Use scoped_action_store with authorize_action, not action_store";
  if Option.is_some scoped_action_store && Option.is_none authorize_action then
    invalid_arg "scoped_action_store requires authorize_action";
  if Option.is_some scoped_action_store && Option.is_none dispatch_mutation
     && Option.is_none handle_mutation && Option.is_some handle_mutation_without_db then
    invalid_arg "scoped_action_store requires a database handler";
  let action_store =
    Option.value action_store ~default:(module Sql_action_store : Action_store.S)
  in
  let scoped_action_store =
    Option.value scoped_action_store ~default:(module Sql_action_store : Action_store.Scoped)
  in
  let membership =
    Membership.create ~adapter ~handle_disconnect ~make_delivery:Connection.make_delivery
  in
  let broadcast = Membership.broadcast_fn membership in
  let execute =
    Actions.create ~broadcast ~action_store ~scoped_action_store ~authorize_action
      ~memory_receipt_capacity ~memory_receipt_ttl
      ~use_db ~handle_mutation
      ~handle_mutation_without_db ~dispatch_mutation ~validate_mutation
  in
  let media = Option.map (fun handler -> handler broadcast) handle_media in
  { membership; participants; resolve_subscription; load_snapshot; snapshot_revision; execute; media }

let private_channel t channel =
  match t.participants with
  | None -> false
  | Some config -> config.private_channel channel

let custom_event = Frame.custom_event
let patch_event ?event_id ?revision data =
  Frame.patch_event ?event_id ?revision ~timestamp:(Unix.gettimeofday () *. 1000.) data

let wrap_patch = Membership.wrap_patch
let wrap_snapshot = Frame.snapshot
let ack_message = Frame.ack
let pong_message = Frame.pong
let assoc_json = Frame.field
let assoc_string = Frame.text
let action_id_of_frame = Frame.action_id
let batch_payload = Frame.batch

let broadcast t = Membership.broadcast t.membership
let make_broadcast_fn t = Membership.broadcast_fn t.membership
let send_to_channel t = Membership.send_to_channel t.membership
let channels_for_websocket t = Membership.channels_for t.membership

let subscribe_websocket ?(connection_id = 0) ?live t request websocket channel =
  if private_channel t channel then Lwt.return_none else
  Membership.subscribe t.membership ~connection_id ?live
    ~load_snapshot:(t.load_snapshot request) ?snapshot_revision:t.snapshot_revision websocket channel

let remove_websocket_from_channel ?connection_id:(_ : int option) t channel websocket =
  Membership.remove t.membership channel websocket

let detach_websocket ?connection_id t websocket =
  Option.iter Connection.detached connection_id;
  Membership.detach t.membership websocket

let send_websocket ?connection_id:(_ : int option) t websocket message =
  match Membership.find t.membership websocket with
  | Some peer -> Delivery.enqueue peer.delivery message
  | None -> Lwt.map ignore (Connection.send websocket message)

let close_after_delivery t websocket () =
  let drained = match Membership.find t.membership websocket with
    | Some peer -> Delivery.finish peer.delivery
    | None -> Lwt.return_unit
  in
  Lwt.bind drained (fun () -> Connection.close websocket)

let dispatch t request channels frame ~send ~close ~subscribe ~unsubscribe =
  Dispatch.handle ~resolve:t.resolve_subscription ~execute:t.execute ~media:t.media
    ~send ~close ~subscribe ~unsubscribe request channels frame

let handle_json_message_with_io ?connection_id:(_ : int option) t request channels json =
  dispatch t request channels (Frame.decode json)

let handle_message_with_io ?connection_id:(_ : int option) t request channels message
    ~send ~close ~subscribe ~unsubscribe =
  Connection.received ~channels:(Membership.count t.membership);
  dispatch t request channels (Frame.parse message) ~send ~close ~subscribe ~unsubscribe

let handle_json_message t request websocket channels json =
  handle_json_message_with_io t request channels json
    ~send:(send_websocket t websocket)
    ~close:(close_after_delivery t websocket)
    ~subscribe:(subscribe_websocket t request websocket)
    ~unsubscribe:(fun channel -> remove_websocket_from_channel t channel websocket)

let handle_message t request websocket connection_id channels message =
  handle_message_with_io ~connection_id t request channels message
    ~send:(send_websocket ~connection_id t websocket)
    ~close:(close_after_delivery t websocket)
    ~subscribe:(subscribe_websocket ~connection_id t request websocket)
    ~unsubscribe:(fun channel ->
      remove_websocket_from_channel ~connection_id t channel websocket)

let setup t config request socket id delivery stop =
  let module P = Membership.Private in
  let participant = P.create ~config ~delivery ~close:stop in
  Membership.manage t.membership id delivery;
  let detach writer =
    let silent = writer && not (Delivery.is_strict delivery) in
    P.stop participant;
    Membership.release t.membership id;
    if silent then Membership.failed t.membership socket
    else Membership.detach t.membership socket
  in
  let handle channels payload =
    Connection.received ~channels:(Membership.count t.membership);
    let frame = Frame.parse_managed ~private_channel:config.private_channel payload in
    Dispatch.handle ~participant ~protocol_error:stop
      ~resolve:t.resolve_subscription ~execute:t.execute ~media:t.media
      ~send:(Delivery.enqueue delivery)
      ~close:(fun () -> Lwt.map (fun () -> stop 1000) (Delivery.finish delivery))
      ~subscribe:(subscribe_websocket ~connection_id:id ~live:(fun () -> P.live participant) t request socket)
      ~unsubscribe:(fun channel -> remove_websocket_from_channel t channel socket)
      request channels frame
  in
  handle, detach

let websocket t =
  match t.participants with
  | Some config -> Connection.managed ~setup:(setup t config)
  | None -> Connection.websocket ~handle:(handle_message t)
    ~detach:(fun ws connection_id -> detach_websocket ~connection_id t ws)

let route path t = Dream.get path (websocket t)
