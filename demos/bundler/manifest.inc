; Use the native extractor directly. A failure must fail the build, not
; quietly reuse a stale client manifest.
(rule
 (target bootstrap.js)
 (deps (alias_rec melange) (alias ../../../bundler/melange))
 (action
  (progn
   (run node %{dep:../../../bundler/dist/demos/bundler/CheckText.mjs} app)
   (with-stdout-to %{target}
    (run %{bin:server-reason-react.extract_client_components} app)))))
