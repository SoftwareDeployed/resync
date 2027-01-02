let () =
  let doc_root =
    match Sys.getenv_opt "TODO_DOC_ROOT" with
    | Some doc_root -> doc_root
    | None -> failwith "TODO_DOC_ROOT is required"
  in
  Server_builder.make ~doc_root ~default_interface:"127.0.0.1" ~default_port:8080 ()
  |> Server_builder.with_providers ~router:Routes.App.router
       ~page:(UniversalRouterDream.handler ~app:EntryServer.app)
       (Server_builder.health_binding :: Server_builder.asset_bindings ~doc_root)
  |> Server_builder.run
