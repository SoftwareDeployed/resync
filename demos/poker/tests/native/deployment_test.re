let ephemeralPort = () => {
  let probe = Unix.socket(Unix.PF_INET, Unix.SOCK_STREAM, 0);
  Fun.protect(~finally=() => Unix.close(probe), () => {
    Unix.bind(probe, Unix.ADDR_INET(Unix.inet_addr_loopback, 0));
    switch (Unix.getsockname(probe)) {
    | Unix.ADDR_INET(_, port) => port
    | Unix.ADDR_UNIX(_) => assert(false)
    };
  });
};

let contains = (body, expected) =>
  switch (Str.search_forward(Str.regexp_string(expected), body, 0)) {
  | exception Not_found => false
  | _ => true
  };

let expect = (body, expected) =>
  if (!contains(body, expected)) {failwith("Missing " ++ expected)};

/* Only the edge sees the prefix. Send the upstream path with the public Host. */
let request = (~origin=?, ~status=200, ~host, ~address, path) => {
  let fd = Unix.socket(Unix.PF_INET, Unix.SOCK_STREAM, 0);
  let input = Unix.in_channel_of_descr(fd);
  Fun.protect(~finally=() => close_in_noerr(input), () => {
    Unix.setsockopt_float(fd, Unix.SO_RCVTIMEO, 5.0);
    Unix.connect(fd, address);
    let headers = switch (origin) {
    | None => "Connection: close\r\n"
    | Some(value) =>
      "Origin: " ++ value ++ "\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n"
      ++ "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
    };
    let output = Unix.out_channel_of_descr(Unix.dup(fd));
    Fun.protect(~finally=() => close_out(output), () =>
      Printf.fprintf(output, "GET %s HTTP/1.1\r\nHost: %s\r\n%s\r\n", path, host, headers));
    let line = input_line(input);
    if (!String.starts_with(line, ~prefix=Printf.sprintf("HTTP/1.1 %d ", status))) {
      failwith(Printf.sprintf("%s: expected %d, got %s", path, status, line));
    };
    let rec readHeaders = acc => switch (input_line(input)) {
    | "\r" => acc
    | header => readHeaders(acc ++ header ++ "\n")
    };
    let response = readHeaders("");
    if (status == 101) {
      expect(response, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
    };
    status == 200 ? In_channel.input_all(input) : "";
  });
};

let check = prefix => {
  let port = ephemeralPort();
  let host = "127.0.0.1:" ++ string_of_int(port);
  let address = Unix.ADDR_INET(Unix.inet_addr_loopback, port);
  /* Allowlist the child environment: no DB_URL, provider key or inherited mount. */
  let env = ["POKER_DOC_ROOT=" ++ Sys.getcwd(), "SERVER_INTERFACE=127.0.0.1",
             "POKER_SERVER_PORT=" ++ string_of_int(port)];
  let env = prefix == "" ? env : ["RESYNC_BASE_PATH=" ++ prefix, ...env];
  let exe = Sys.argv[1];
  let pid = Unix.create_process_env(exe, [|exe|], Array.of_list(env), Unix.stdin, Unix.stdout, Unix.stderr);
  let reaped = ref(false);
  let checkAlive = () =>
    switch (Unix.waitpid([Unix.WNOHANG], pid)) {
    | (0, _) => ()
    | _ =>
      reaped := true;
      failwith("Poker server exited unexpectedly on " ++ host);
    };
  Fun.protect(~finally=() => {
    if (!reaped^) {
      Unix.kill(pid, Sys.sigkill);
      ignore(Unix.waitpid([], pid));
    };
  }, () => {
    let request = (~origin=?, ~status=200, path) => {
      checkAlive();
      let body = request(~host, ~address, ~origin?, ~status, path);
      checkAlive();
      body;
    };
    let rec waitForPage = remaining =>
      switch (request("/")) {
      | exception Unix.Unix_error(Unix.ECONNREFUSED, _, _) =>
        if (remaining == 0) {failwith("Poker server did not start on " ++ host)};
        Unix.sleepf(0.05);
        waitForPage(remaining - 1);
      | html => html
      };
    let html = waitForPage(100);
    expect(html, "href=\"" ++ prefix ++ "/style.css\"");
    expect(html, "src=\"" ++ prefix ++ "/app.js\"");
    expect(html, "name=\"poker-transport\" content=\"bridge\"");
    if (prefix == "") {
      assert(!contains(html, "id=\"resync-mount\""));
    } else {
      expect(html, "id=\"resync-mount\" type=\"text/plain\">" ++ prefix ++ "</script>");
    };
    /* We check SSR's mount marker and asset references, native publicPath and
       the stripped upstream routes and upgrades, not the hydrated page's
       socket and readiness requests. The fixtures test routing, not bundles. */
    Unix.putenv("RESYNC_BASE_PATH", prefix == "" ? "/" : prefix);
    let events = UniversalRouter.Realtime.events.path;
    assert(UniversalRouter.publicPath(events) == prefix ++ "/_events");
    assert(UniversalRouter.publicPath(UniversalRouter.Health.ready.path) == prefix ++ "/readyz");
    expect(request("/style.css"), "/* poker deployment probe */");
    expect(request("/app.js"), "/* poker script probe */");
    expect(request("/readyz"), "ok");
    List.iter(path => {
      ignore(request(~origin="https://foreign.invalid", ~status=403, path));
      ignore(request(~origin="http://" ++ host, ~status=101, path));
    }, ["/api/poker/stream", events]);
  });
};

let () = List.iter(check, ["", "/demos/poker"]);
