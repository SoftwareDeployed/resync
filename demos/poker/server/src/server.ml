open Lwt.Syntax

let configured_model () =
  match Sys.getenv_opt "JEV_MODEL" with
  | Some model when String.trim model <> "" -> String.trim model
  | _ -> "jev-latest"

let configured_key () =
  match Sys.getenv_opt "TYPESAFE_API_KEY" with
  | Some key when String.trim key <> "" -> Some key
  | _ -> None

let status_handler _request =
  Dream.json (Yojson.Safe.to_string (PokerRealtime.status ~configured_key ~configured_model))

let upstream_decision ~key body =
  let operation =
    Lwt.catch
      (fun () ->
         let* response, response_body =
           Cohttp_lwt_unix.Client.post
             ~body:(Cohttp_lwt.Body.of_string body)
             ~headers:
               (Cohttp.Header.of_list
                  [ ("Content-Type", "application/json");
                    ("Accept", "application/json");
                    ("Authorization", "Bearer " ^ key) ])
             (Uri.of_string "https://api.typesafe.ai/v1/systemone")
         in
         let status = Cohttp.Response.status response |> Cohttp.Code.code_of_status in
         let* response_body = Cohttp_lwt.Body.to_string response_body in
         if status < 200 || status >= 300 then Lwt.return (Error `Upstream)
         else Lwt.return (Ok response_body))
      (fun _exn -> Lwt.return (Error `Upstream))
  in
  let timeout =
    let* () = Lwt_unix.sleep 25.0 in
    Lwt.return (Error `Timeout)
  in
  Lwt.pick [ operation; timeout ]

let no_store_file root path mime request =
  let* response = Dream.from_filesystem root path request in
  if Dream.status response = `OK then
    Dream.set_header response "Content-Type" (mime ^ "; charset=utf-8");
  Dream.set_header response "Cache-Control" "no-store";
  Lwt.return response

let app = EntryServer.app ~resync:(Sys.getenv_opt "POKER_TRANSPORT" = Some "resync") ()

let ssr request =
  let* response = UniversalRouterDream.handler ~app request in
  Dream.set_header response "Content-Type" "text/html; charset=utf-8";
  Dream.set_header response "Cache-Control" "no-store";
  Lwt.return response

let () =
  Random.self_init();
  let doc_root =
    match Sys.getenv_opt "POKER_DOC_ROOT" with
    | Some doc_root -> doc_root
    | None -> failwith "POKER_DOC_ROOT is required"
  in
  let store = Option.map (fun url ->
      let pool = PokerStore.create url in
      Lwt_main.run (PokerStore.check pool);
      pool) (Sys.getenv_opt "DB_URL") in
  let realtime = PokerRealtime.create ?store ~configured_key ~configured_model ~upstream_decision () in
  Server_builder.make
    ~doc_root
    ~port_var:"POKER_SERVER_PORT"
    ~default_interface:"127.0.0.1"
    ~default_port:8090
    ()
  |> Server_builder.with_packed_adapter PokerRealtime.adapter
  |> Server_builder.with_providers ~router:Routes.router ~page:ssr
       (let open UniversalRouter.Assets in
        let assets = Server_builder.asset_bindings ~doc_root
          |> List.map (fun (endpoint, handler) ->
            if endpoint = files then
              endpoint, Dream.static ~loader:(fun root file req ->
                let root = if String.starts_with ~prefix:"sounds/" file
                  then "demos/poker/ui/src/static" else root in
                Dream.from_filesystem root file req) doc_root
            else if endpoint = script then endpoint, no_store_file doc_root "Index.re.js" "application/javascript"
            else if endpoint = style then endpoint, no_store_file doc_root "Index.re.css" "text/css"
            else endpoint, handler) in
        Server_builder.health_binding :: PokerRealtime.binding realtime :: assets @ RoutesRegistry.bindings
          ~status:status_handler
          ~stream:(PokerStream.handler ?store ~configured_model ~configured_key ~upstream_decision) ())
  |> Server_builder.run
