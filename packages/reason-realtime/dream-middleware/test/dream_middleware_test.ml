let () =
  Alcotest.run "dream-middleware"
    [ Middleware_behavior_test.suite; Action_id_test.suite; Transport_contract_test.suite;
      Delivery_test.suite; Participant_test.suite; Action_store_test.suite; Scoped_guard_test.suite;
      Cloudflare_compat_test.suite; Websocket_frames_test.suite ]
