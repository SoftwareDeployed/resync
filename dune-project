(lang dune 3.21)

(name resync)

(generate_opam_files true)

(source
 (github SoftwareDeployed/resync))

(authors "Brian Kaplan <brian@equalslashed.net>")

(maintainers "Brian Kaplan <brian@equalslashed.net>")

(license MIT)

(using melange 1.0)

(pin
 (package
  (name gluten-lwt)
  (version 0.5.2))
 (url
  "git+https://github.com/futurGH/gluten.git#956e753dc0ee81dbe53f0979fe89d57d960e7856"))

; Dream reads WebSocket frames through httpun-ws. Release 0.2.0 hands the
; application only the first two frames of a socket read and then stays one
; frame behind, so a message waits for the client's next ping. It also keeps a
; connection that both sides have closed. This commit is upstream master plus
; the fixes proposed in anmonteiro/httpun-ws#83 and #86. Remove the pin once a
; release contains both.
(pin
 (package
  (name httpun-ws)
  (version 0.2.0))
 (url
  "git+https://github.com/brianwk/httpun-ws.git#96c9a41672a35f8c095ff9663edf02e5aedd06bd"))

(pin
 (url "git+https://github.com/ml-in-barcelona/server-reason-react.git")
 (package
  (name server-reason-react)))

(pin
 (url "git+https://github.com/reasonml/reason-react.git")
 (package
  (name reason-react)))

(pin
 (url "git+https://github.com/reasonml/reason-react.git")
 (package
  (name reason-react-ppx)))

(package
 (name resync)
 (synopsis "Realtime Universal Reason React")
 (description
  "Tools for creating a realtime universal reason react application")
 (depends
  (ocaml
   (= "5.5.2"))
  (caqti-lwt
   (= "3.1.0"))
  (lwt
   (= "6.1.3"))
  caqti-driver-postgresql
  dream
  pg_query
  cohttp-lwt-unix
  melange
  melange-json
  melange-json-native
  ocaml-lsp-server
  ocamlformat
  reason
  melange-webapi
  ppxlib
  ctypes-foreign
  reason-react-ppx
   reason-react
   server-reason-react
   ppx_platform
   uuidm
   (alcotest :with-test)
   (alcobar :with-test)
   (crowbar :with-test))
  (allow_empty)
 (tags
  ("web" "commerce" "lease" "subscription" "cart")))

; See the complete stanza docs at https://dune.readthedocs.io/en/stable/reference/dune-project/index.html
