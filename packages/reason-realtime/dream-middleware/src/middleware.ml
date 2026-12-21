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
  resolve_subscription : Dream.request -> string -> string option Lwt.t;
  load_snapshot : Dream.request -> string -> string Lwt.t;
  execute : Actions.t;
  media : (Dream.request -> string -> string -> (unit, string) result Lwt.t) option;
}

let create ~adapter ~resolve_subscription ~load_snapshot ?handle_mutation
    ?handle_mutation_without_db ?dispatch_mutation ?validate_mutation
    ?handle_media ?handle_disconnect
    ?(action_store = (module Sql_action_store : Action_store.S))
    ?(use_db = Dream.sql) () =
  let membership =
    Membership.create ~adapter ~handle_disconnect ~make_delivery:Connection.make_delivery
  in
  let broadcast = Membership.broadcast_fn membership in
  let execute =
    Actions.create ~broadcast ~action_store ~use_db ~handle_mutation
      ~handle_mutation_without_db ~dispatch_mutation ~validate_mutation
  in
  let media = Option.map (fun handler -> handler broadcast) handle_media in
  { membership; resolve_subscription; load_snapshot; execute; media }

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

let subscribe_websocket ?(connection_id = 0) t request websocket channel =
  Membership.subscribe t.membership ~connection_id
    ~load_snapshot:(t.load_snapshot request) websocket channel

let remove_websocket_from_channel ?connection_id:(_ : int option) t channel websocket =
  Membership.remove t.membership channel websocket

let detach_websocket ?connection_id t websocket =
  Option.iter Connection.detached connection_id;
  Membership.detach t.membership websocket

let send_websocket ?connection_id:(_ : int option) t websocket message =
  match Membership.find t.membership websocket with
  | Some peer -> Delivery.enqueue peer.delivery message
  | None -> Lwt.map ignore (Connection.send websocket message)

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
    ~close:(fun () -> Connection.close websocket)
    ~subscribe:(subscribe_websocket t request websocket)
    ~unsubscribe:(fun channel -> remove_websocket_from_channel t channel websocket)

let handle_message t request websocket connection_id channels message =
  handle_message_with_io ~connection_id t request channels message
    ~send:(send_websocket ~connection_id t websocket)
    ~close:(fun () -> Connection.close websocket)
    ~subscribe:(subscribe_websocket ~connection_id t request websocket)
    ~unsubscribe:(fun channel ->
      remove_websocket_from_channel ~connection_id t channel websocket)

let websocket t =
  Connection.websocket ~handle:(handle_message t)
    ~detach:(fun ws connection_id -> detach_websocket ~connection_id t ws)

let route path t = Dream.get path (websocket t)
