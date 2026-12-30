type t = {
  doc_root : string;
  db_uri : string option;
  interface : string;
  port : int;
  cloudflare : bool;
  adapter : Adapter.packed option;
  middleware : Dream.route list;
  mounted_health : bool;
  extra_routes : Dream.route list;
  pre_start : (unit -> unit) list;
  dream_middlewares : Dream.middleware list;  (* newest first *)
}

let getenv ~var ~default =
  match Sys.getenv_opt var with
  | Some value -> value
  | None -> default

let getenv_required var =
  match Sys.getenv_opt var with
  | Some value -> value
  | None -> failwith (var ^ " is required")

let make
    ?doc_root
    ?(doc_root_var = "DOC_ROOT")
    ?db_uri
    ?db_url_var
    ?interface
    ?(interface_var = "SERVER_INTERFACE")
    ?port
    ?(port_var = "SERVER_PORT")
    ?default_interface
    ?default_port
    () =
  let doc_root = match doc_root with Some d -> d | None -> getenv_required doc_root_var in
  let db_uri =
    match db_uri with
    | Some d -> Some d
    | None -> match db_url_var with Some v -> Some (getenv_required v) | None -> None
  in
  let interface = match interface with Some i -> i | None -> match default_interface with Some i -> i | None -> "127.0.0.1" in
  let port = match port with Some p -> p | None -> match default_port with Some p -> p | None -> 8080 in
  let interface = getenv ~var:interface_var ~default:interface in
  let port =
    match int_of_string_opt (getenv ~var:port_var ~default:(string_of_int port)) with
    | Some p -> p
    | None -> port
  in
  {
    doc_root;
    db_uri;
    interface;
    port;
    cloudflare = Cloudflare_compat.parse (Sys.getenv_opt "RESYNC_CLOUDFLARE");
    adapter = None;
    middleware = [];
    mounted_health = false;
    extra_routes = [];
    pre_start = [];
    dream_middlewares = [];
  }

let doc_root t = t.doc_root

let db_uri t = t.db_uri

let with_packed_adapter adapter t = { t with adapter = Some adapter }


let realtime_binding middleware =
  UniversalRouter.Realtime.events, Middleware.websocket middleware

let with_middleware
    ~resolve_subscription
    ~load_snapshot
    ?participants
    ?snapshot_revision
    ?edge_token
    ?handle_mutation
    ?handle_mutation_without_db
    ?dispatch_mutation
    ?authorize_action
    ?scoped_action_store
    ?memory_receipt_capacity
    ?memory_receipt_ttl
    ?validate_mutation
    ?handle_media
    ?handle_disconnect
    t =
  match t.adapter with
  | None -> failwith "Server_builder.with_middleware requires an adapter"
  | Some adapter ->
      let middleware =
        Middleware.create ?participants ~adapter ~resolve_subscription ~load_snapshot ?snapshot_revision
          ?handle_mutation ?handle_mutation_without_db ?dispatch_mutation
          ?authorize_action ?scoped_action_store ?validate_mutation
          ?memory_receipt_capacity ?memory_receipt_ttl
          ?handle_media ?handle_disconnect ()
      in
      let extra_routes =
        Cloudflare_compat.addFrameRoute ~enabled:t.cloudflare ~token:edge_token middleware t.extra_routes
      in
      let router = UniversalRouter.(create [mount (Realtime.routes ())]) in
      let routes = UniversalRouterDream.endpointRoutes ~router [realtime_binding middleware] in
      { t with extra_routes; middleware = routes }


let with_routes routes t = { t with extra_routes = t.extra_routes @ routes }

(* Shared routes every demo UI needs: static assets under doc_root, the
   esbuild bundle pair, and a favicon. *)
let asset_bindings ~doc_root =
  let open UniversalRouter.Assets in
  [ files, Dream.static doc_root
  ; script, (fun req -> Dream.from_filesystem doc_root "Index.re.js" req)
  ; style, (fun req -> Dream.from_filesystem doc_root "Index.re.css" req)
  ; favicon, (fun _ -> Dream.respond ~status:`No_Content "") ]

let ui_routes ~doc_root =
  let router = UniversalRouter.(create [mount (Assets.routes ())]) in
  UniversalRouterDream.endpointRoutes ~router (asset_bindings ~doc_root)

let ready _ =
  Dream.respond ~status:`OK ~headers:[("Access-Control-Allow-Origin", "*")] "ok"

let health_binding = UniversalRouter.Health.ready, ready

let with_providers ~router ?page ?(middleware = []) bindings t =
  let routes = match page with
    | None -> UniversalRouterDream.endpointRoutes ~router ~middleware bindings
    | Some page -> UniversalRouterDream.mount ~router ~page ~middleware bindings
  in
  let mounted_health = List.mem_assoc UniversalRouter.Health.ready bindings in
  { t with extra_routes = t.extra_routes @ routes;
           mounted_health = t.mounted_health || mounted_health }

let with_pre_start f t = { t with pre_start = f :: t.pre_start }

let with_dream_middleware middleware t =
  { t with dream_middlewares = middleware :: t.dream_middlewares }

let handler t =
  (* Compatibility for apps not yet mounting Health explicitly. *)
  let health = if t.mounted_health then [] else
    let router = UniversalRouter.(create [mount (Health.routes ())]) in
    UniversalRouterDream.endpointRoutes ~router [health_binding]
  in
  let all_routes =
    match List.rev t.dream_middlewares with
    | [] -> t.middleware @ health @ t.extra_routes
    | middlewares ->
        (* The readiness probe stays outside, so a middleware that refuses
           requests or opens a session cannot affect health checks. *)
        health @ [ Dream.scope "/" middlewares (t.middleware @ t.extra_routes) ]
  in
  Cloudflare_compat.wrap ~enabled:t.cloudflare ~ready (Dream.router all_routes)

let run t =
  (match t.adapter with
   | Some adapter ->
       (match Lwt_main.run (Adapter.start adapter) with
        | () -> ()
        | exception Failure msg ->
            Printf.eprintf "Failed to connect notification listener: %s\n%!" msg)
   | None -> ());
  List.iter (fun f -> f ()) (List.rev t.pre_start);
  let app = handler t in
  let with_pool =
    match t.db_uri with
    | Some db_uri -> Dream.sql_pool ~size:10 db_uri @@ app
    | None -> app
  in
  Dream.run ~interface:t.interface ~port:t.port @@ Dream.logger @@ with_pool
