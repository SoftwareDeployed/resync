open Lwt.Syntax
open PokerOwner
module M = Realtime_membership
module Frame = Realtime_frame

(* The status query is static; all game updates are unicast by the owner. *)
module Local = struct
  type t = unit
  let start () = Lwt.return_unit
  let stop () = Lwt.return_unit
  let subscribe () ~channel:_ ~handler:_ = Lwt.return_unit
  let unsubscribe () ~channel:_ = Lwt.return_unit
end

let adapter = Adapter.pack (module Local) ()

let private_channel name =
  String.length name = 38 && String.starts_with ~prefix:"poker." name &&
  String.for_all (function '0'..'9' | 'a'..'f' -> true | _ -> false) (String.sub name 6 32)

let admission (payload : Yojson.Basic.t) : admission option =
  match payload with
  | `Assoc fields when P.exact_fields ["version"; "type"] fields &&
      List.assoc "version" fields = `Int 1 && List.assoc "type" fields = `String "solo" -> Some Solo
  | _ ->
      match P.parse_intent (Yojson.Basic.to_string payload) with
      | Ok Host -> Some Host
      | Ok (Join code) -> Some (Join code)
      | Ok (Restore token) -> Some (Restore token)
      | _ -> None

let snapshot (v : view) =
  Yojson.Safe.to_basic (`Assoc ["revision", `Int v.revision; "status", v.status; "state", v.state])

let participants ?store ?wrap_connection ~configured_model ~configured_key ~upstream_decision () =
  let attach _request (target : M.target) payload =
    match admission payload with
    | None -> Lwt.return (Error M.Invalid_attach)
    | Some intent ->
        (* Admission may publish several projections while acquiring the cursor.
           Dream loads one baseline first and stages the targeted events behind it. *)
        let bound = ref false and change = ref Frame.Keep in
        let cleared = ref None in
        let refresh () =
          let credential = !change in
          change := Frame.Keep;
          target.refresh ~credential () in
        let sink = function
          | Credential token ->
              change := (match token with None -> Frame.Clear | Some s -> Replace (`String s))
          | View view when !bound ->
              (* A persisted solo reset ends the viewer before Dream drains
                 the final refresh. Keep only that confirmed closing view. *)
              if !change = Frame.Clear then cleared := Some view;
              refresh ()
          | View _ | End Released -> ()
          | End Replaced -> refresh (); target.finish M.Replaced
          | End Idle -> target.finish M.Idle
          | End Left -> target.finish M.Left
          | End Resync -> target.finish M.Resync
          | Clock json | Thinking json | Decision json | Archive json | Replay json ->
              target.emit (Yojson.Safe.to_basic json)
          | Notice message -> target.emit (Yojson.Basic.from_string (P.error_message message)) in
        let viewer = open_viewer ?store ?wrap_connection ~configured_model ~configured_key
            ~upstream_decision ~expired:(fun () -> not (target.current ())) ~sink () in
        let detach () = viewer.release (); Lwt.return_unit in
        let load_snapshot () = match !cleared with
          | Some view -> Lwt.return (snapshot view)
          | None ->
              let+ projection = viewer.projection () in
              match projection with Some v -> snapshot v | None -> failwith "resync" in
        Lwt.finalize (fun () ->
            let* admitted = viewer.admit intent in
            match admitted with
            | Error reason -> Lwt.return (Error (match reason with
                | Invalid -> M.Invalid_attach | Busy -> Busy | Denied -> Denied | Revoked -> Revoked))
            | Ok () ->
                let+ execution = Lwt.catch viewer.execution (fun _ -> Lwt.return_none) in
                match execution with
                | None -> Error M.Busy
                | Some { cursor; authorize; with_claim; apply } ->
                    let credential = !change in
                    change := Frame.Keep;
                    bound := true;
                    Ok { M.credential; detach; load_snapshot; serial = viewer.serial;
                         execution = { cursor; authorize; with_claim; apply } })
          (fun () -> if !bound then Lwt.return_unit else detach ())
  in
  M.participants ~private_channel ~attach ()

let status ~configured_key ~configured_model =
  `Assoc ["available", `Bool (configured_key () <> None); "model", `String (configured_model ())]

let create ?store ?wrap_connection ~configured_key ~configured_model ~upstream_decision () =
  let participants = participants ?store ?wrap_connection ~configured_key ~configured_model ~upstream_decision () in
  let resolve_subscription _ = function
    | "poker-status" as channel -> Lwt.return_some channel
    | _ -> Lwt.return_none in
  let load_snapshot _ = function
    | "poker-status" ->
        Lwt.return (Yojson.Safe.to_string (`List [status ~configured_key ~configured_model]))
    | _ -> Lwt.fail_with "Unknown subscription" in
  Middleware.create ~adapter ~participants ~resolve_subscription ~load_snapshot ()

let with_origin handler request =
  let origin = Dream.header request "origin" in
  let host = Dream.header request "host" in
  if not (PokerProtocol.origin_allowed ~origin ~host) then
    Dream.respond ~status:`Forbidden "WebSocket origin is not allowed"
  else handler request

let binding runtime =
  let endpoint, handler = Server_builder.realtime_binding runtime in
  endpoint, with_origin handler
