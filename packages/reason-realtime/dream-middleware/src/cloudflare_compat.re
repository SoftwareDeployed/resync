/* Hosting is independent of a reverse proxy's path prefix. Read the flag
   once per server, never from a request or from the presence of a token. */
let parse = value =>
  switch (value) {
  | None | Some("false") => false
  | Some("true") => true
  | Some(_) => invalid_arg("RESYNC_CLOUDFLARE must be true or false")
  };

let addFrameRoute = (~enabled, ~token, middleware, routes) =>
  switch (enabled, token) {
  | (true, Some(key)) => [Edge_transport.route(middleware, ~token=key), ...routes]
  | _ => routes
  };

let wrap = (~enabled, ~ready, handler: Dream.handler): Dream.handler =>
  if (!enabled) {
    handler;
  } else {
    request =>
      switch (Dream.method(request), Dream.target(request), Dream.header(request, "Host")) {
      /* The Containers SDK probes this host before its configured readiness
         URL. Running the real homepage can create a chat thread or list. */
      | (`GET, "/", Some("containerstarthealthcheck")) => ready(request)
      | _ =>
        open Lwt.Syntax;
        let* response = handler(request);
        /* Avoid reusing a closing socket on the proxy's redirected request. */
        if (Dream.status(response) == `See_Other) {
          Dream.set_header(response, "Connection", "close");
        };
        Lwt.return(response);
      };
  };
