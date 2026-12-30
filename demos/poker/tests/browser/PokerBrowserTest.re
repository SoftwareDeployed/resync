open Js.Promise;
module P = Playwright;
module Server = PokerTestServer;
let (let*) = (promise, f) => then_(f, promise);
let sleep = TestServer.sleep;
let check = (condition, label) => if (!condition) {failwith(label)};
let wait = (page, selector) => P.waitForSelectorWithTimeout(page, selector, ~timeout=30000);

type socket;
type frame;
type cdp;
type response;
[@mel.send] external socketUrl: socket => string = "url";
[@mel.send] external onSocket: (P.page, string, socket => unit) => unit = "on";
[@mel.send] external onFrame: (socket, string, frame => unit) => unit = "on";
[@mel.get] external payload: frame => string = "payload";
[@mel.send] external session: (P.browserContext, P.page) => t(cdp) = "newCDPSession";
[@mel.send] external send: (cdp, string) => t(unit) = "send";
[@mel.send] external once: (cdp, string, unit => unit) => unit = "once";
[@mel.send] external count: P.locator => t(int) = "count";
[@mel.send] external attribute: (P.locator, string) => t(Js.Nullable.t(string)) = "getAttribute";
[@mel.send] external inputValue: P.locator => t(string) = "inputValue";
[@mel.send] external html: response => t(string) = "text";
[@mel.send] external init: (P.page, string => unit, string) => t(unit) = "addInitScript";
[@mel.scope "sessionStorage"] external setItem: (string, string) => unit = "setItem";
[@mel.scope "window"] external bust: unit => unit = "pokerBust";
[@mel.scope "window"] external idle: unit => unit = "pokerIdle";
[@mel.scope "window"] external closeCode: int = "pokerCloseCode";
[@mel.send] external finally: (t('a), unit => t(unit)) => t('a) = "finally";

[@mel.scope "window"] external runFixture: string => unit = "pokerFixture";
[@mel.send] external evaluate: (P.page, string => unit, string) => t(unit) = "evaluate";
let fixture = (page, name) => evaluate(page, value => runFixture(value), name);

[@mel.scope "window"] external privacy: string => t(bool) = "pokerPrivacy";
[@mel.send] external audit: (P.page, string => t(bool), string) => t(bool) = "evaluate";
[@mel.scope "sessionStorage"] external getItem: string => Js.Null.t(string) = "getItem";
let privateOnly = (~persisted=false, page, expected) => {
  let* clean = audit(page, expected => privacy(expected), persisted ? "!" ++ expected : expected);
  check(clean, "capability escaped its tab or share control");
  resolve();
};

let using = (acquire, release, run) => {
  let* resource = acquire;
  finally(resolve() |> then_(() => run(resource)), () => release(resource));
};

/* Finding: WebSocket frames delivered one read late (httpun-ws 0.2.0).
   Measure on Playwright's side of each real socket. Only the command
   deliberately sent to a SIGSTOP'd server in loss tests has no deadline. */
type timings = {
  mutable outstanding: int,
  mutable slowest: float,
  mutable interruptNext: bool,
};
let prompt = timings => timings.slowest < 900. && timings.outstanding == 0;
let assertPrompt = timings =>
  check(prompt(timings),
    "Missing or late ack: check the WebSocket frame queue (httpun-ws)");

/* A scoped terminal is not evidence of a committed or rejected command.
   Track the exact socket/channel/action tuple, even across channel changes. */
let track = (timings, waiting, id, dict, now) => {
  let field = key => Js.Dict.unsafeGet(dict, key)->Js.Json.decodeString->Option.get;
  let key = () => (id, field("channel"), field("actionId"));
  switch (field("type")) {
  | "command" when timings.interruptNext => timings.interruptNext = false
  | "command" =>
    Hashtbl.add(waiting, key(), now);
    timings.outstanding = timings.outstanding + 1;
  | "ack" =>
    let key = key();
    Option.iter(sent => {
      timings.slowest = max(timings.slowest, now -. sent);
      timings.outstanding = timings.outstanding - 1;
      Hashtbl.remove(waiting, key);
    }, Hashtbl.find_opt(waiting, key));
  | _ => ()
  };
};

let verifyWatchdog = () => {
  let timings = {slowest: 0., outstanding: 0, interruptNext: false};
  let waiting = Hashtbl.create(1);
  let frame = (kind, id, now) => track(timings, waiting, 1, Js.Dict.fromArray([|
    ("type", Js.Json.string(kind)), ("actionId", Js.Json.string(id)),
    ("channel", Js.Json.string("test")),
  |]), now);
  frame("command", "a", 0.);
  frame("error", "a", 10.);
  frame("ack", "b", 20.);
  check(!prompt(timings), "terminal or unrelated ack settled command");
  frame("ack", "a", 1000.);
  check(timings.outstanding == 0 && !prompt(timings), "watchdog accepted a late ack");
};

type counts = {
  timings,
  mutable sockets: int,
  mutable socketPath: string,
  mutable restores: int,
  mutable attaches: int,
  mutable publicViews: int,
  mutable sequence: int,
  mutable cursor: int,
  mutable rejected: int,
  mutable rejection: string,
  mutable replaced: int,
  mutable restored: int,
  mutable lifecycleOk: bool,
  mutable actions: int,
  mutable kinds: array(ref(array(string))),
  mutable states: int,
  mutable lastPing: float,
  mutable pingGap: float,
  mutable maxPongGap: float,
  mutable pongs: int,
  mutable lastPong: float,
};

/* Compare the last credential in memory only. Never print it or retain any frame. */
let observe = (~viewer="host", ~timings={outstanding: 0, slowest: 0., interruptNext: false}, page) => {
  let waiting = Hashtbl.create(4);
  let frames = {
    timings, rejection: "", replaced: 0, restored: 0, lifecycleOk: true,
    sockets: 0, socketPath: "", restores: 0, attaches: 0, publicViews: 0, sequence: 0, cursor: 0, rejected: 0, actions: 0, kinds: [||], states: 0,
    lastPing: 0., pingGap: 0., pongs: 0, lastPong: 0., maxPongGap: 0.,
  };
  let channels = Hashtbl.create(4);
  let retired = Hashtbl.create(4);
  let credential = ref(None);
  let rotated = ref(false);
  let restoring = ref(false);
  let tracing = Js.Dict.get(TestServer.env, "POKER_BROWSER_TRACE") == Some("1");
  let rec kind = (id, payload) => {
    let object_ = value => value->Js.Json.decodeObject->Option.get;
    let field = (dict, key) => Js.Dict.unsafeGet(dict, key)->Js.Json.decodeString->Option.get;
    let dict = object_(payload);
    let number = key => Js.Dict.unsafeGet(dict, key)->Js.Json.decodeNumber->Option.get->int_of_float;
    track(timings, waiting, id, dict, Js.Date.now());
    if (tracing) {
      let name = field(dict, "type");
      let optional = (dict, key) => Option.value(Js.Dict.get(dict, key), ~default=Js.Json.null);
      let body = key => optional(dict, key)->Js.Json.decodeObject->Option.get;
      Js.log4(viewer, id, name, Js.Date.now());
      switch (name) {
      | "snapshot" when field(dict, "channel") != "poker-status" =>
        let state = object_(optional(body("payload"), "state"));
        let game = object_(optional(state, "game"));
        Js.log4("cursor / revision / hand", number("lastProcessed"), optional(body("payload"), "revision"), optional(game, "handNumber"))
      | "command" =>
        let action = body("action");
        Js.log4("sequence / revision / hand", number("sequence"), optional(action, "revision"), optional(action, "hand"));
        Js.log2("turn", optional(action, "turn"))
      | "ack" => Js.log3("ack", field(dict, "status"), optional(dict, "error"))
      | "error" when Js.Dict.get(dict, "channel") != None => Js.log2("terminal", optional(dict, "message"))
      | _ => ()
      };
    };
    let verify = ok => if (!ok) {frames.lifecycleOk = false};
    Option.iter(channel => verify(!Hashtbl.mem(retired, channel)), Js.Dict.get(dict, "channel"));
    switch (field(dict, "type")) {
    | "batch" =>
      Js.Dict.unsafeGet(dict, "messages")->Js.Json.decodeArray->Option.get
      ->Js.Array.forEach(~f=item => {
        if (kind(id, item) == "snapshot") {frames.states = frames.states + 1};
      })
    | "snapshot" when field(dict, "channel") == "poker-status" => frames.publicViews = frames.publicViews + 1
    | "snapshot" =>
      frames.cursor = number("lastProcessed");
      Option.iter(value => {
        let token = Js.Json.decodeString(value);
        rotated := credential^ != None && token != None && token != credential^;
        credential := token;
      }, Js.Dict.get(dict, "credential"))
    | "error" when Js.Dict.get(dict, "channel") != None && field(dict, "message") == "replaced" =>
      verify(rotated^ && !restoring^);
      rotated := false;
      restoring := true;
      frames.replaced = frames.replaced + 1;
      Hashtbl.add(retired, Js.Dict.unsafeGet(dict, "channel"), ())
    | "command" => frames.sequence = number("sequence")
    | "ack" when field(dict, "status") == "error" =>
      frames.rejected = frames.rejected + 1;
      frames.rejection = field(dict, "error")
    | "attach" =>
      frames.attaches = frames.attaches + 1;
      let channel = field(dict, "channel");
      verify(!Hashtbl.mem(channels, channel));
      Hashtbl.add(channels, channel, ());
      let payload = object_(Js.Dict.unsafeGet(dict, "payload"));
      if (field(payload, "type") == "restore") {frames.restores = frames.restores + 1};
      if (restoring^) {
        verify(field(payload, "type") == "restore"
          && Option.map(Js.Json.decodeString, Js.Dict.get(payload, "token")) == Some(credential^));
        restoring := false;
        frames.restored = frames.restored + 1;
      }
    | _ => ()
    };
    let intent = field(dict, "type") == "command"
      ? object_(Js.Dict.unsafeGet(object_(Js.Dict.unsafeGet(dict, "action")), "intent"))
      : dict;
    switch (field(intent, "type")) {
    | "action" => field(object_(Js.Dict.unsafeGet(intent, "action")), "kind")
    | name => name
    };
  };
  onSocket(page, "websocket", socket => {
    let original = frames.sockets == 0;
    let url = socketUrl(socket);
    frames.socketPath = String.ends_with(~suffix="/_events", url) ? "resync"
      : String.ends_with(~suffix="/api/poker/stream", url) ? "bridge" : "unexpected";
    let sent = ref([||]);
    frames.kinds = frames.kinds->Js.Array.concat(~other=[|sent|]);
    frames.sockets = frames.sockets + 1;
    let id = frames.sockets;
    onFrame(socket, "framesent", frame => switch (kind(id, payload(frame)->Js.Json.parseExn)) {
    | "ping" =>
      let now = Js.Date.now();
      frames.pingGap = now -. frames.lastPing;
      frames.lastPing = now;
    | "restore" => frames.restores = frames.restores + 1
    | "select" | "attach" | "unsubscribe" => ()
    | action =>
      sent := (sent^)->Js.Array.concat(~other=[|action|]);
      frames.actions = frames.actions + 1
    });
    onFrame(socket, "framereceived", frame => switch (kind(id, payload(frame)->Js.Json.parseExn)) {
    | "state" | "snapshot" => frames.states = frames.states + 1
    | "pong" when original =>
      let now = Js.Date.now();
      if (frames.pongs > 0) {
        frames.maxPongGap = max(frames.maxPongGap, now -. frames.lastPong);
      };
      frames.pongs = frames.pongs + 1;
      frames.lastPong = now;
    | _ => ()
    });
  });
  frames;
};

type table = {transport: string, page: P.page, context: P.browserContext, server: Server.child, frames: counts};
let deal = "button:text-is('Deal first hand'):enabled";
let call = ".action-buttons button:has-text('Call'):enabled";
let reconnect = "role=button[name='Reconnect']";
let disconnected = ".next-hand-status:has-text('Disconnected from the table')";
let idleMessage = ".next-hand-status:has-text('Disconnected after 10 minutes of inactivity')";
let hand = ".eyebrow:text-is('HAND 1')";

[@mel.scope "window"] external loaded: int = "pokerQueryResults";
[@mel.scope "window"] external held: bool = "pokerHeld";
[@mel.scope "location"] external fragment: string = "hash";
[@mel.set] external setHash: (Js.Json.t, string) => unit = "hash";
external location: Js.Json.t = "location";

let rec until = (condition, attempts, label) => {
  let* done_ = condition();
  if (done_) {resolve()} else if (attempts == 0) {reject(Failure(label))} else {
    let* () = sleep(20);
    until(condition, attempts - 1, label);
  };
};

let heldShell = page => {
  let* () = until(() => P.evaluate(page, () => held), 250, "initial frame not held");
  let* interactive = count(P.locator(page,
    ".seat, .your-stack, .game-layout, .seat-cards, button:enabled, input:enabled, a[href], select:enabled"));
  check(interactive == 0, "unconfirmed hydrated client exposed a table or control");
  resolve();
};

let scenario = (~base=Server.baseUrl, ~override=true, ~transport, browser, server, label, test) =>
  using(P.newContext(browser), P.closeContext, context => {
    let label = transport ++ " " ++ label;
    Js.log("[RUN] " ++ label);
    let* page = P.newPageInContext(context);
    let frames = observe(page);
    let errors = ref(0);
    P.onPageError(page, "pageerror", _ => errors := errors^ + 1);
    let* () = override ? init(page, value => setItem("poker.transport", value), transport) : resolve();
    let* () = P.addInitScriptFile(page, {"path": "demos/poker/tests/browser/generated/poker-probe.js"});
    let hold = BrowserTestUtils.includes(label, "SSR, hydration");
    let* response = P.goto(page, base ++ (hold ? "/?hold" : ""));
    let* body = html(response->Js.Nullable.toOption->Option.get);
    check(BrowserTestUtils.includes(body, "Connecting to the table stream"), "missing SSR lobby");
    check(!BrowserTestUtils.includes(body, "Deal first hand") && !BrowserTestUtils.includes(body, "your-stack"),
      "private table rendered by SSR");
    let* () = if (hold) {
      let* () = heldShell(page);
      fixture(page, "release");
    } else {resolve()};
    let* _ = wait(page, deal);
    check(frames.sockets == 1 && frames.socketPath == transport
      && frames.attaches == (transport == "bridge" ? 0 : 1), "wrong transport path or admission");
    let* () = test({transport, page, context, server, frames})
      |> catch(error => {
        assertPrompt(frames.timings);
        Js.log4("actions / views / rejections", frames.actions, frames.states, frames.rejected);
        Js.log4("sequence / cursor / page errors", frames.sequence, frames.cursor, errors^);
        reject(Js.Exn.anyToExnInternal(error));
      });
    assertPrompt(frames.timings);
    check(errors^ == 0, "uncaught page error");
    Js.log("[PASS] " ++ label);
    resolve();
  });

let startHand = page => {
  let* () = P.click(page, deal);
  let* _ = wait(page, hand);
  resolve();
};

let mounted = (browser, server, transport, label) =>
  using(PokerMount.start(), PokerMount.stop, edge =>
    scenario(~base=edge.base, ~transport, browser, server, label, ({page, frames, _}) => {
      let* () = startHand(page);
      let* _ = wait(page, call);
      let resync = transport == "resync";
      check(!edge.outside, "request escaped the poker mount");
      check(edge.refused == [], "non-GET request through the poker mount");
      check(List.mem("/app.js", edge.paths) && List.mem("/style.css", edge.paths), "missing mounted assets");
      /* The bridge upgrades directly; only the store probes readiness. */
      check(List.mem("/readyz", edge.paths) == resync, "unexpected mounted readiness traffic");
      check(edge.upgrades == [resync ? "/_events" : "/api/poker/stream"] && frames.actions == 1,
        "expected one stripped upgrade and one confirmed deal");
      resolve();
    })
  );

let smoke = ({page, server, frames, _}) => {
  let* () = startHand(page);
  let* _ = wait(page, call);
  let stack = () => BrowserTestUtils.textOrEmpty(page, ".your-stack");
  let* before = stack();
  Server.pause(server);
  let states = frames.states;
  let* () = P.click(page, call);
  let* () = if (frames.attaches > 0) {P.click(page, call)} else {resolve()};
  let* () = sleep(350);
  let* pending = stack();
  check(frames.actions == 2 && states == frames.states && before == pending, "unconfirmed call changed chips");
  Server.resume(server);
  let* _ = wait(page, ".seat-0 .last-action:has-text('Call')");
  let* after = stack();
  check(after != before && frames.states > states, "missing confirmed debit");
  resolve();
};

let assertLost = (page, ~focused=false, ()) => {
  let* _ = wait(page, reconnect);
  let* buttons = count(P.locator(page, reconnect));
  let* stale = count(P.locator(page, ".action-buttons button:enabled, .felted-overlay, " ++ deal));
  check(buttons == 1 && stale == 0, "missing unique recovery control or stale actions");
  if (focused) {
    let* _ = wait(page, "button:focus:text-is('Reconnect')");
    resolve();
  } else {resolve()};
};

let recover = ({page, frames, server, transport, _}, ~focused=false, ()) => {
  let* _ = wait(page, disconnected);
  let* () = assertLost(page, ~focused, ());
  let actions = frames.actions;
  let expected = focused ? [|"deal"|] : [|"deal", "call"|];
  check(frames.sockets == 1 && frames.kinds[0]^ == expected, "unexpected actions before recovery");
  Server.resume(server);
  let* () = sleep(300);
  let* () = P.click(page, reconnect);
  let* _ = wait(page, deal);
  let* () = sleep(500);
  let sockets = frames.sockets;
  check(frames.actions == actions && (transport == "bridge" ? sockets == 2 : frames.attaches == 2),
    "replayed action or extra binding on reconnect");
  let* () = startHand(page);
  /* Also cover retries deferred until it is our turn on the new hand. */
  let* _ = wait(page, call);
  check(frames.sockets == sockets && frames.actions == actions + 1
    && (sockets == 1 || frames.kinds[sockets - 1]^ == [|"deal"|]),
    "expected only a fresh deal on the new socket");
  resolve();
};

let idleHeartbeat = ({page, frames, server, transport, _}) => {
  /* Several failures end on the same disconnected screen. Require the
     client's own heartbeat verdict, not just a disconnect in the window. */
  let pingTimeout = ref(false);
  P.onConsole(page, "console", message =>
    if (BrowserTestUtils.includes(P.text(message), "Ping timeout")) {pingTimeout := true}
  );
  let* () = until(() => resolve(frames.pongs > 0), 300, "missing initial pong");
  let pongs = frames.pongs;
  let lastPong = frames.lastPong;
  Server.pause(server);
  let* () = sleep(11000);
  check(frames.pongs == pongs && frames.lastPing > lastPong, "heartbeat still answered or no ping sent");
  let* _ = wait(page, disconnected);
  let elapsed = Js.Date.now() -. lastPong;
  check(frames.pongs == pongs && frames.sockets == 1 && frames.actions == 0 &&
    elapsed >= 14900. && elapsed < 26000., "expected idle heartbeat timeout without commands");
  check(pingTimeout^, "disconnected without the client's ping timeout");
  let* () = assertLost(page, ());
  Server.resume(server);
  let* () = P.click(page, reconnect);
  let* _ = wait(page, deal);
  check(transport == "bridge" ? frames.sockets == 2 : frames.attaches == 2, "missing manual recovery");
  resolve();
};

let silent = (({page, frames, server, _}) as table) => {
  let* () = startHand(page);
  let* _ = wait(page, call);
  Server.pause(server);
  frames.timings.interruptNext = true;
  let submitted = Js.Date.now();
  let* () = P.click(page, call);
  let* _ = wait(page, disconnected);
  let elapsed = Js.Date.now() -. frames.lastPong;
  Js.log2("silent from last pong (ms)", elapsed);
  /* The private command deadline precedes the transport deadline. */
  let delay = Js.Date.now() -. submitted;
  check(frames.actions == 2 && (table.transport == "resync"
    ? delay >= 4900. && delay < 9000.
    : frames.lastPong > 0. && elapsed >= 14900. && elapsed < 26000.), "heartbeat or ack window");
  recover(table, ());
};

let felted = (({page, server, _}) as table) => {
  let* () = startHand(page);
  Server.pause(server);
  let* () = P.evaluate(page, () => bust());
  let* _ = wait(page, ".felted-overlay button:focus");
  recover(table, ~focused=true, ());
};

let background = (({page, context, server, frames, _}) as table) => {
  let* cdp = session(context, page);
  /* Headless Chromium can keep ticking an active WebSocket under
     Page.setWebLifecycleState. Suspend JS execution itself instead. */
  let* () = send(cdp, "Debugger.enable");
  let* () = startHand(page);
  let* _ = wait(page, call);
  Server.pause(server);
  frames.timings.interruptNext = true;
  let* () = P.click(page, call);
  let paused = ref(false);
  once(cdp, "Debugger.paused", () => paused := true);
  let* () = send(cdp, "Debugger.pause");
  let rec confirm = attempts =>
    if (paused^) {
      resolve();
    } else if (attempts == 0) {
      reject(Failure("Chromium did not suspend the tab"));
    } else {
      let* () = sleep(50);
      confirm(attempts - 1);
    };
  let* () = confirm(120);
  let prior = frames.lastPing;
  let* () = sleep(20500);
  check(prior > 0. && frames.lastPing == prior, "heartbeat continued while frozen");
  let resumed = Js.Date.now();
  let* () = send(cdp, "Debugger.resume");
  let* _ = P.waitForSelectorWithTimeout(page, disconnected, ~timeout=7000);
  let delay = Js.Date.now() -. resumed;
  Js.log3("frozen ping gap / detection after resume (ms)", frames.pingGap, delay);
  check(frames.lastPing >= resumed && frames.pingGap > 15000. && delay < 7000.,
    "expected stale heartbeat detection within one tick plus scheduling margin");
  check(frames.actions == 2, "missing in-flight action");
  recover(table, ());
};

let expiry = (~slow, {page, frames, transport, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let* _ = wait(page, "#table-invite");
  let* views = transport == "bridge" ? resolve(0) : P.evaluate(page, () => loaded);
  let started = Js.Date.now();
  let* () = slow ? resolve() : P.evaluate(page, () => idle());
  let* _ = P.waitForSelectorWithTimeout(page, idleMessage, ~timeout=slow ? 625000 : 5000);
  let elapsed = Js.Date.now() -. started;
  let* () = if (transport == "bridge") {
    let* code = P.evaluate(page, () => closeCode);
    check(code == 4001, "not player-idle close");
    resolve();
  } else {
    let* () = until(() => {
      let* updates = P.evaluate(page, () => loaded);
      resolve(updates > views);
    }, 100, "no new poker-status result reached the query consumer after idle");
    check(frames.sockets == 1 && views > 0 && frames.publicViews > views && frames.attaches == 2,
      "idle ended sibling query or retried");
    resolve();
  };
  if (slow) {
    Js.log3("seated idle elapsed ms / pongs", elapsed, frames.pongs);
    Js.log2("maximum original socket pong gap (ms)", frames.maxPongGap);
    check(frames.sockets == 1 && frames.maxPongGap < 15000., "replacement socket or interrupted heartbeat");
    check(elapsed > 595000. && elapsed < 620000. && frames.pongs >= 115
      && Js.Date.now() -. frames.lastPong < 10000., "idle or heartbeat deadline");
  };
  assertLost(page, ());
};

let persisted = ({page, server, frames, transport, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let invite = () => inputValue(P.locator(page, "#table-invite"));
  let* before = invite();
  let* () = privateOnly(~persisted=true, page, before);
  Server.pause(server);
  let* () = assertLost(page, ());
  Server.resume(server);
  let* () = sleep(500);
  let* () = P.click(page, reconnect);
  let* after = invite();
  check(before == after && before != "", "host seat changed");
  let* () = P.click(page, "button:text-is('Leave table')");
  let* _ = wait(page, deal);
  let* saved = P.evaluate(page, () => getItem("poker.session.v1"));
  check(Js.Null.toOption(saved) == None, "leave retained the resume credential");
  let* _ = P.reload(page);
  let* _ = wait(page, deal);
  let* () = startHand(page);
  let cards = () => {
    let card = index => attribute(P.locator(page, ".seat-0 .seat-cards > :nth-child(" ++ index ++ ")"), "aria-label");
    let* first = card("1");
    let* second = card("2");
    let faceUp = value => switch (Js.Nullable.toOption(value)) {
    | Some(label) => BrowserTestUtils.includes(label, " of ")
    | None => false
    };
    check(faceUp(first) && faceUp(second) && first != second, "expected two distinct face-up cards");
    resolve((first, second));
  };
  let* original = cards();
  let* _ = wait(page, call);
  let* history = BrowserTestUtils.textOrEmpty(page, ".rr-log");
  check(history != "", "missing action history");
  Server.pause(server);
  let* () = assertLost(page, ());
  Server.resume(server);
  let* () = sleep(500);
  let* () = P.click(page, reconnect);
  let* _ = wait(page, hand);
  let* restored = cards();
  let* restoredHistory = BrowserTestUtils.textOrEmpty(page, ".rr-log");
  check(BrowserTestUtils.includes(restoredHistory, history), "action history lost on restore");
  check(original == restored && frames.actions == (transport == "bridge" ? 3 : 2), "hand changed or action replayed");
  resolve();
};

/* Three players: the first button times out, the other two complete
   hand one, and the button misses the next natural big blind. */
let bank = ({page, context, transport, frames, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let* url = inputValue(P.locator(page, "#table-invite"));
  let guest = () => {
    let* other = P.newPageInContext(context);
    let _ = observe(~timings=frames.timings, ~viewer="guest", other);
    let* () = init(other, value => setItem("poker.transport", value), transport);
    let* _ = P.goto(other, url);
    let* _ = wait(other, ".next-hand-status:has-text('Waiting for the host')");
    resolve(other);
  };
  let* _big = guest();
  let* small = guest();
  let* _ = wait(page, ".opponent-card:has-text('3 players')");
  let* () = startHand(page);
  let* _ = wait(page, ".bank-action");
  let* () = P.click(page, ".bank-action");
  let* _ = wait(page, ".turn-time:has-text('19s'), .turn-time:has-text('18s'), .turn-time:has-text('17s'), .turn-time:has-text('16s'), .turn-time:has-text('15s')");
  let* _ = wait(page, ".seat-0.seat-away");
  let* () = P.click(small, ".action-buttons .fold-action:enabled");
  let* _ = wait(page, ".eyebrow:text-is('HAND 2')");
  let* () = P.click(page, "button:text-is('Wait for big blind')");
  let* _ = wait(page, "button:text-is('Waiting for BB'):disabled");
  let* () = P.click(page, ".rr-hands button");
  let* _ = wait(page, ".rr-controls");
  resolve();
};

let rejectedTurn = (frames, code) =>
  frames.rejected == 1 && frames.rejection == code && frames.sequence == 3;

let expiredTurn = ({page, frames, _}) => {
  let* () = startHand(page);
  let* _ = wait(page, call);
  let* () = fixture(page, "remember");
  let* () = P.click(page, call);
  let* _ = wait(page, ".seat-0 .last-action:has-text('Call')");
  let* debit = BrowserTestUtils.textOrEmpty(page, ".seat-0 .stack");
  let* () = fixture(page, "stale");
  let* () = P.click(page, call);
  let* _ = wait(page, ".status-bar:has-text('The table rejected that request')");
  let* after = BrowserTestUtils.textOrEmpty(page, ".seat-0 .stack");
  check(!rejectedTurn(frames, "stale_revision"), "rejected for revision rather than expired turn");
  check(after == debit && rejectedTurn(frames, "stale_turn"),
    "stale turn with a fresh ID was not rejected without a second debit");
  resolve();
};

let events = ({page, _}) => {
  let* () = startHand(page);
  let* _ = wait(page, call);
  let* () = fixture(page, "old-hand");
  let* _ = wait(page, ".opponent-state:has-text('Jev preparing')");
  let* () = fixture(page, "old-street");
  let* _ = wait(page, ".opponent-state:has-text('Jev preparing')");
  let* () = fixture(page, "thinking");
  let* _ = wait(page, ".opponent-state:has-text('Jev thinking')");
  let* () = fixture(page, "events");
  let* _ = wait(page, ".jev-log-card article:has-text('Second decision')");
  let* first = count(P.locator(page, ".jev-log-card article:has-text('First decision')"));
  let* total = count(P.locator(page, ".jev-log-card article"));
  check(first == 1 && total == 2, "duplicate or missing same-hand event");
  resolve();
};

let shared = (~persisted=false, ~guest, ~sameContext, browser, {page, context, frames, transport, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let* url = inputValue(P.locator(page, "#table-invite"));
  let join = guestContext => {
    let* other = P.newPageInContext(guestContext);
    let otherFrames = observe(~timings=frames.timings, ~viewer="guest", other);
    let* () = init(other, value => setItem("poker.transport", value), guest);
    let* () = P.addInitScriptFile(other, {"path": "demos/poker/tests/browser/generated/poker-probe.js"});
    let* _ = P.goto(other, url);
    let* _ = wait(other, ".next-hand-status:has-text('Waiting for the host')");
    let play = round => {
      let* url = inputValue(P.locator(page, "#table-invite"));
      let* () = privateOnly(~persisted, page, url);
      let* () = privateOnly(~persisted, other, Js.String.slice(~start=(-24), url));
      let* () = startHand(page);
      let* _ = wait(other, hand);
      let verify = viewer => {
        let* own = count(P.locator(viewer, ".seat-0 .seat-cards [aria-label*=' of ']"));
        let* visible = count(P.locator(viewer, ".seat-cards [aria-label*=' of ']"));
        check(own == 2 && visible == own, "unexpected hole card visibility");
        resolve();
      };
      let* () = verify(page);
      let* () = verify(other);
      let stack = (viewer, seat) => BrowserTestUtils.textOrEmpty(viewer, ".seat-" ++ seat ++ " .stack");
      let* host = stack(page, "0");
      let* visitor = stack(other, "0");
      let* hostSeen = BrowserTestUtils.textOrEmpty(other, ".seat:not(.seat-0) .stack");
      let* visitorSeen = BrowserTestUtils.textOrEmpty(page, ".seat:not(.seat-0) .stack");
      check(host == hostSeen && visitor == visitorSeen && host != visitor, "inconsistent blind stacks");
      check(frames.sockets == 1 && otherFrames.sockets == 1
        && frames.attaches == (transport == "resync" ? 1 + round : 0)
        && otherFrames.attaches == (guest == "resync" ? round : 0), "wrong socket or binding count");
      let* () = P.click(page, ".action-buttons .raise-action:enabled");
      let* _ = wait(other, call);
      let* raised = stack(page, "0");
      let* onGuest = BrowserTestUtils.textOrEmpty(other, ".seat:not(.seat-0) .stack");
      check(raised == "960 chips" && onGuest == raised, "raise to 40 was not projected to both viewers");
      let* () = P.click(other, ".action-buttons .fold-action:enabled");
      let* _ = wait(page, "button:text-is('Reopen lobby')");
      let* () = P.click(page, "button:text-is('Reopen lobby')");
      let* _ = wait(page, "#table-invite");
      let* _ = wait(other, ".next-hand-status:has-text('Waiting for the host')");
      if (persisted) {
        let restored = (f, initial) => f.lifecycleOk && f.replaced == round && f.restored == round
          && f.attaches == initial + round;
        check(restored(frames, 2) && restored(otherFrames, 1),
          "expected exactly one fresh restore per replacement on both viewers");
      };
      resolve();
    };
    let* () = play(1);
    let* () = persisted ? play(2) : resolve();
    let* () = P.click(other, "button:text-is('Leave table')");
    let* _ = wait(other, deal);
    check(frames.sockets == 1 && otherFrames.sockets == 1, "reopened a physical connection");
    resolve();
  };
  sameContext ? join(context) : using(P.newContext(browser), P.closeContext, join);
};

let duringAdmission = ({page, context, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let* url = inputValue(P.locator(page, "#table-invite"));
  let* guest = P.newPageInContext(context);
  let frames = observe(~viewer="guest", guest);
  let* () = init(guest, value => setItem("poker.transport", value), "resync");
  let* () = P.addInitScriptFile(guest, {"path": "demos/poker/tests/browser/generated/poker-probe.js"});
  let* _ = P.goto(guest, Server.baseUrl ++ "/?hold");
  let* () = heldShell(guest);
  let* () = evaluate(guest, code => setHash(location, "table=" ++ code), Js.String.slice(~start=(-24), url));
  let* () = until(() => P.evaluate(guest, () => fragment == ""), 100, "pending invite was left in URL");
  check(frames.attaches == 1, "invite raced the first admission");
  let* () = fixture(guest, "release");
  let* _ = wait(guest, ".next-hand-status:has-text('Waiting for the host')");
  check(frames.attaches == 2 && frames.sockets == 1, "did not join after the held admission");
  resolve();
};

let shellRecovery = page => {
  let* () = assertLost(page, ~focused=true, ());
  let* active = count(P.locator(page, "button:enabled, input:enabled, select:enabled, a[href], textarea:enabled"));
  let* hash = P.evaluate(page, () => fragment);
  check(active == 1 && hash == "", "unexpected control or retained invite");
  resolve();
};

let invalid = ({page, frames, _}) => {
  let* _ = P.goto(page, Server.baseUrl ++ "/?invite#table=invalid");
  let* _ = wait(page, ".next-hand-status:has-text('Invalid table link')");
  let* () = shellRecovery(page);
  check(frames.attaches == 1, "invalid invite fell back to solo");
  let* _ = P.goto(page, Server.baseUrl ++ "/?denied#table=" ++ String.make(24, 'X'));
  let* _ = wait(page, ".next-hand-status:has-text('Invalid table link')");
  let* () = shellRecovery(page);
  check(frames.attaches == 2, "denied invite fell back to solo");
  resolve();
};

let followInvite = page =>
  evaluate(page, code => setHash(location, "table=" ++ code), String.make(24, 'X'));
let stripped = page =>
  until(() => P.evaluate(page, () => fragment == ""), 100, "invite was not scrubbed");

let switchDuringDeal = (~host, {page, frames, _}) => {
  let* () = fixture(page, "hold");
  let* () = P.click(page, deal);
  let* () = until(() => resolve(frames.cursor == 1), 100, "missing held Deal confirmation");
  let* _ = wait(page, deal);
  let* () = if (host) {
    P.click(page, "button:text-is('Play with friends')");
  } else {
    let* () = followInvite(page);
    stripped(page);
  };
  let* () = fixture(page, "release");
  let* _ = wait(page, hand ++ ", #table-invite, .next-hand-status:has-text('Invalid table link')");
  check(frames.attaches == 1 && frames.actions == 1, "switch replaced a binding with Deal outstanding");
  let* _ = wait(page, hand);
  let* _ = wait(page, ".status-bar:has-text('Return to the lobby before changing tables.')");
  resolve();
};

let inviteFromSeat = (~shared, ~restore, {page, transport, frames, _}) => {
  let* () = if (shared) {
    let* () = P.click(page, "button:text-is('Play with friends')");
    let* _ = wait(page, "#table-invite");
    resolve();
  } else {
    let* () = startHand(page);
    let* _ = wait(page, call);
    resolve();
  };
  let stored = () => P.evaluate(page, () => getItem("poker.session.v1"));
  let* original = stored();
  if (restore) {
    check(Js.Null.toOption(original) != None, "missing persisted credential");
  };
  let* () = if (restore) {
    let* _ = P.goto(page, Server.baseUrl ++ "/?hold");
    let* () = heldShell(page);
    check(frames.restores == 1, "expected a real restore before following the invite");
    resolve();
  } else {resolve()};
  let attaches = frames.attaches;
  let* () = followInvite(page);
  let* () = if (restore) {
    let* () = transport == "resync" ? stripped(page) : resolve();
    fixture(page, "release");
  } else {resolve()};
  let* () = stripped(page);
  let notice = shared ? "Leave this table first." : "Return to the lobby before changing tables.";
  let* _ = wait(page, ".status-bar:has-text('" ++ notice ++ "'), .next-hand-status:has-text('Invalid table link')");
  let* shown = count(P.locator(page, ".status-bar:has-text('" ++ notice ++ "')"));
  let* saved = stored();
  check(saved == original && frames.attaches == attaches && shown == 1,
    "refused switch lost the seat, sent another attach or changed the bridge notice");
  let* _ = wait(page, shared ? "#table-invite" : call);
  resolve();
};

let deniedFromLobby = ({page, transport, frames, _}) => {
  let* () = followInvite(page);
  let* () = stripped(page);
  if (transport == "bridge") {
    let* _ = wait(page, ".status-bar:has-text('This table link has expired.')");
    let* _ = wait(page, deal);
    resolve();
  } else {
    let* _ = wait(page, ".next-hand-status:has-text('Invalid table link')");
    let* () = shellRecovery(page);
    check(frames.attaches == 2, "denied join retried itself");
    let* () = P.click(page, reconnect);
    let* _ = wait(page, deal);
    check(frames.restores == 0 && frames.attaches == 3, "expected a fresh lobby on explicit reconnect");
    resolve();
  };
};

/* A different document has no confirmed table yet. Its fragment wins
   over restore, but a denial is not a revocation of the stored seat. */
/* A saved solo lobby is not restorable: PokerSolo requires handNumber > 0.
   On initial navigation the bridge forgets the old seat before trying
   the invite. Resync deliberately keeps it for an explicit Reconnect. */
let deniedWithSeat = ({page, frames, transport, _}) => {
  let* () = startHand(page);
  let* _ = wait(page, call);
  let stored = () => P.evaluate(page, () => getItem("poker.session.v1"));
  let* original = stored();
  check(Js.Null.toOption(original) != None, "no saved hand before admission");
  let* _ = P.goto(page, Server.baseUrl ++ "/?denied#table=" ++ String.make(24, 'X'));
  if (transport == "bridge") {
    let* _ = wait(page, ".status-bar:has-text('This table link has expired.')");
    let* _ = wait(page, deal);
    let* saved = stored();
    check(Js.Null.toOption(saved) == None && frames.restores == 0, "bridge did not discard the previous seat");
    resolve();
  } else {
    let* _ = wait(page, ".next-hand-status:has-text('Invalid table link')");
    let* () = shellRecovery(page);
    let* saved = stored();
    check(saved == original && frames.attaches == 2 && frames.restores == 0,
      "denied admission forgot or automatically restored the saved hand");
    let* () = P.click(page, reconnect);
    let* _ = wait(page, hand);
    check(frames.attaches == 3 && frames.restores == 1, "expected a single manual restore");
    resolve();
  };
};

let refused = ({page, context, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let* _ = wait(page, "#table-invite");
  let* token = P.evaluate(page, () => getItem("poker.session.v1"));
  let token = Js.Null.toOption(token)->Option.get;
  let attempt = (secret, text, keep) => {
    let* tab = P.newPageInContext(context);
    let frames = observe(~viewer="copy", tab);
    let* () = init(tab, value => {
      setItem("poker.transport", "resync");
      setItem("poker.session.v1", value);
    }, secret);
    let* _ = P.goto(tab, Server.baseUrl);
    let* _ = wait(tab, ".next-hand-status:has-text('" ++ text ++ "')");
    let* () = shellRecovery(tab);
    let* () = sleep(700);
    let* saved = P.evaluate(tab, () => getItem("poker.session.v1"));
    assertPrompt(frames.timings);
    check(frames.attaches == 1 && Js.Null.toOption(saved) == (keep ? Some(secret) : None),
      "restore loop or wrong credential disposition");
    resolve();
  };
  let* () = attempt(token, "active in another tab", true);
  attempt(String.make(43, 'x'), "no longer available", false);
};

let ackLoss = ({page, frames, _}) => {
  let* () = startHand(page);
  let* _ = wait(page, call);
  let* before = BrowserTestUtils.textOrEmpty(page, ".seat-0 .stack");
  let* amount = BrowserTestUtils.textOrEmpty(page, call);
  let lastNumber = text => {
    let words = Js.String.split(~sep=" ", text);
    int_of_string(words[Array.length(words) - 1]);
  };
  let initial = int_of_string(Js.String.split(~sep=" ", before)[0]);
  let* () = fixture(page, "drop");
  let* () = P.click(page, call);
  let* () = assertLost(page, ());
  let* () = sleep(750);
  check(frames.attaches == 1 && frames.actions == 2, "automatic private retry");
  let* () = P.click(page, reconnect);
  let* _ = wait(page, hand);
  let* _ = wait(page, ".seat-0 .last-action:has-text('Call')");
  let* after = BrowserTestUtils.textOrEmpty(page, ".seat-0 .stack");
  check(after == string_of_int(initial - lastNumber(amount)) ++ " chips", "call was not debited exactly once");
  check(frames.actions == 2 && frames.cursor == 2 && frames.attaches == 2, "lost ack replay or cursor reset");
  let* _ = wait(page, ".rr-log:has-text('Call')");
  let* () = P.click(page, "button:text-is('Local')");
  let* () = sleep(200);
  check(frames.sequence == 3, "next command did not use the restored cursor");
  resolve();
};

let verifyAdmission = () => {
  let (take, _) = PokerAdmission.once("test");
  check(take() == Some("test") && take() == None, "admission reused after attach");
  let (unused, dispose) = PokerAdmission.once("test");
  dispose();
  check(unused() == None, "admission available after disposal");
};

let run = browser => {
  verifyAdmission();
  verifyWatchdog();
  let selected = (transport, name) =>
    switch (Js.Dict.get(TestServer.env, "POKER_BROWSER_FILTER")) {
    | Some(filter) => BrowserTestUtils.includes(transport ++ " " ++ name, filter)
    | None => true
    };
  let label = "mounted assets, readiness, upgrade and deal";
  let* () = if (selected("bridge", label) || selected("resync", label)) {
    using(Server.start(~mount=PokerMount.prefix, None), Server.stop, server => {
      let test = transport => selected(transport, label) ? mounted(browser, server, transport, label) : resolve();
      let* () = test("bridge");
      test("resync");
    });
  } else {resolve()};
  let scenario = (~override=true, ~transport, browser, server, name, run) =>
    selected(transport, name) ? scenario(~override, ~transport, browser, server, name, run) : resolve();
  let rollout = (server, label, default) => {
    let run = (~override=true, transport) =>
      scenario(~transport, ~override, browser, server,
        "rollout " ++ label ++ (override ? " overridden by " ++ transport : " without override"),
        _ => resolve());
    let* () = run(~override=false, default);
    let* () = run("bridge");
    run("resync");
  };
  let checkDefault = (value, expected) =>
    if (selected("resync", "rollout " ++ value) || selected("bridge", "rollout " ++ value)) {
      using(Server.start(~transport=value, None), Server.stop, server => rollout(server, value, expected));
    } else {resolve()};
  let* () = checkDefault("resync", "resync");
  let* () = checkDefault("unknown", "bridge");
  let* () = using(Server.start(None), Server.stop, server => {
    let* () = rollout(server, "unset", "bridge");
    let runFor = transport => {
      let test = (name, run) => scenario(~transport, browser, server, name, run);
      let* () = test("SSR, hydration and confirmed chips", smoke);
      let* () = test("denied invite from lobby", deniedFromLobby);
      let* () = test("invite from active solo", inviteFromSeat(~shared=false, ~restore=false));
      let* () = test("invite from shared lobby", inviteFromSeat(~shared=true, ~restore=false));
      let* () = test("two viewers, betting, restart and leave", shared(~guest=transport, ~sameContext=false, browser));
      let* () = if (transport == "resync") {
        let* () = test("mixed same-origin tabs", shared(~guest="bridge", ~sameContext=true, browser));
        let* () = test("invite during admission", duringAdmission);
        let* () = test("host during pending Deal", switchDuringDeal(~host=true));
        let* () = test("invite during pending Deal", switchDuringDeal(~host=false));
        let* () = test("invalid invite", invalid);
        let* () = test("stale second click", expiredTurn);
        test("same-hand events and duplicate batches", events);
      } else {resolve()};
      let* () = test("time bank, missed blind return and replay", bank);
      let* () = test("idle heartbeat stops with Dream", idleHeartbeat);
      let* () = test("silent server with action in flight", silent);
      let* () = test("reconnect focus replaces empty-stack dialog", felted);
      let* () = test("frozen tab with action in flight", background);
      let* () = test("idle close event fixture", expiry(~slow=false));
      if (Js.Dict.get(TestServer.env, "POKER_BROWSER_SLOW") == Some("1")) {
        test("ten-minute player idle with transport heartbeat", expiry(~slow=true));
      } else {resolve()};
    };
    let* () = runFor("resync");
    runFor("bridge");
  });
  switch (Server.database()) {
  | None => resolve()
  | Some(_) as db => using(Server.start(db), Server.stop, server => {
      let invites = transport => {
        let test = (shared, restore) => scenario(~transport, browser, server,
          "invite " ++ (restore ? "during persisted " : "from persisted ")
          ++ (shared ? "shared" : "solo") ++ (restore ? " restore" : " seat"),
          inviteFromSeat(~shared, ~restore));
        let* () = test(false, false);
        let* () = test(false, true);
        let* () = test(true, false);
        test(true, true);
      };
      let* () = invites("bridge");
      let* () = invites("resync");
      let* () = scenario(~transport="bridge", browser, server, "denied invite with saved seat", deniedWithSeat);
      let* () = scenario(~transport="resync", browser, server, "denied invite with saved seat", deniedWithSeat);
      let* () = scenario(~transport="resync", browser, server, "persisted double replacement",
        shared(~persisted=true, ~guest="resync", ~sameContext=false, browser));
      let test = transport => scenario(~transport, browser, server, "persisted host, explicit leave and solo hand", persisted);
      let* () = test("bridge");
      let* () = test("resync");
      let* () = scenario(~transport="resync", browser, server, "busy and revoked restore", refused);
      scenario(~transport="resync", browser, server, "committed call without ack", ackLoss);
    })
  };
};

using(P.launch(P.chromium, P.makeLaunchOptions(~headless=true, ())), P.close, run)
|> catch(error => {
     Js.log(error);
     BrowserTestUtils.exitProcess(1);
     resolve();
   })
|> ignore;
