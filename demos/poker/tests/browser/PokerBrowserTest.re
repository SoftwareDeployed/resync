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
let privateOnly = (page, expected) => {
  let* clean = audit(page, expected => privacy(expected), expected);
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
let assertPrompt = timings =>
  check(timings.slowest < 900. && timings.outstanding == 0,
    "Missing or late ack: check the WebSocket frame queue (httpun-ws)");

type counts = {
  timings,
  mutable sockets: int,
  mutable attaches: int,
  mutable publicViews: int,
  mutable sequence: int,
  mutable cursor: int,
  mutable rejected: int,
  mutable actions: int,
  mutable kinds: array(ref(array(string))),
  mutable states: int,
  mutable lastPing: float,
  mutable pingGap: float,
  mutable maxPongGap: float,
  mutable pongs: int,
  mutable lastPong: float,
};

/* Observe across reloads without retaining credentials, cards or frame bodies. */
let observe = (~viewer="host", ~timings={outstanding: 0, slowest: 0., interruptNext: false}, page) => {
  let waiting = Hashtbl.create(4);
  let frames = {
    timings,
    sockets: 0, attaches: 0, publicViews: 0, sequence: 0, cursor: 0, rejected: 0, actions: 0, kinds: [||], states: 0,
    lastPing: 0., pingGap: 0., pongs: 0, lastPong: 0., maxPongGap: 0.,
  };
  let tracing = Js.Dict.get(TestServer.env, "POKER_BROWSER_TRACE") == Some("1");
  let rec kind = (id, payload) => {
    let object_ = value => value->Js.Json.decodeObject->Option.get;
    let field = (dict, key) => Js.Dict.unsafeGet(dict, key)->Js.Json.decodeString->Option.get;
    let dict = object_(payload);
    let number = key => Js.Dict.unsafeGet(dict, key)->Js.Json.decodeNumber->Option.get->int_of_float;
    let settle = (key, sent) => {
      timings.slowest = max(timings.slowest, Js.Date.now() -. sent);
      timings.outstanding = timings.outstanding - 1;
      Hashtbl.remove(waiting, key);
    };
    switch (field(dict, "type")) {
    | "command" when timings.interruptNext => timings.interruptNext = false
    | "command" =>
      let key = (id, field(dict, "channel"), field(dict, "actionId"));
      Hashtbl.add(waiting, key, Js.Date.now());
      timings.outstanding = timings.outstanding + 1;
    | "ack" =>
      let key = (id, field(dict, "channel"), field(dict, "actionId"));
      Option.iter(sent => settle(key, sent), Hashtbl.find_opt(waiting, key));
    | "error" when Js.Dict.get(dict, "channel") != None =>
      let channel = field(dict, "channel");
      let ended = Hashtbl.fold((((socket, name, _) as key), sent, acc) =>
        socket == id && name == channel ? [(key, sent), ...acc] : acc, waiting, []);
      List.iter(((key, sent)) => settle(key, sent), ended);
    | _ => ()
    };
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
    switch (field(dict, "type")) {
    | "batch" =>
      Js.Dict.unsafeGet(dict, "messages")->Js.Json.decodeArray->Option.get
      ->Js.Array.forEach(~f=item => {
        if (kind(id, item) == "snapshot") {frames.states = frames.states + 1};
      })
    | "snapshot" when field(dict, "channel") == "poker-status" => frames.publicViews = frames.publicViews + 1
    | "snapshot" => frames.cursor = number("lastProcessed")
    | "command" => frames.sequence = number("sequence")
    | "ack" when field(dict, "status") == "error" =>
      frames.rejected = frames.rejected + 1;
      Js.log2("rejection", field(dict, "error"))
    | "attach" => frames.attaches = frames.attaches + 1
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
    let sent = ref([||]);
    frames.kinds = frames.kinds->Js.Array.concat(~other=[|sent|]);
    frames.sockets = frames.sockets + 1;
    let id = frames.sockets;
    onFrame(socket, "framesent", frame => switch (kind(id, payload(frame)->Js.Json.parseExn)) {
    | "ping" =>
      let now = Js.Date.now();
      frames.pingGap = now -. frames.lastPing;
      frames.lastPing = now;
    | "restore" | "select" | "attach" | "unsubscribe" => ()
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

let scenario = (~transport, browser, server, label, test) =>
  using(P.newContext(browser), P.closeContext, context => {
    let label = transport ++ " " ++ label;
    Js.log("[RUN] " ++ label);
    let* page = P.newPageInContext(context);
    let frames = observe(page);
    let errors = ref(0);
    P.onPageError(page, "pageerror", _ => errors := errors^ + 1);
    let* () = init(page, value => setItem("poker.transport", value), transport);
    let* () = P.addInitScriptFile(page, {"path": "demos/poker/tests/browser/generated/poker-probe.js"});
    let* response = P.goto(page, Server.baseUrl);
    let* body = html(response->Js.Nullable.toOption->Option.get);
    check(BrowserTestUtils.includes(body, "Connecting to the table stream"), "missing SSR lobby");
    check(!BrowserTestUtils.includes(body, "Deal first hand") && !BrowserTestUtils.includes(body, "your-stack"),
      "private table rendered by SSR");
    let* _ = wait(page, deal);
    check(frames.sockets == 1 && frames.attaches == (transport == "bridge" ? 0 : 1), "wrong transport");
    let* () = test({transport, page, context, server, frames})
      |> catch(error => {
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
  let started = Js.Date.now();
  let* () = slow ? resolve() : P.evaluate(page, () => idle());
  let* _ = P.waitForSelectorWithTimeout(page, idleMessage, ~timeout=slow ? 625000 : 5000);
  let elapsed = Js.Date.now() -. started;
  let* () = if (transport == "bridge") {
    let* code = P.evaluate(page, () => closeCode);
    check(code == 4001, "not player-idle close");
    resolve();
  } else {
    let views = frames.publicViews;
    let* () = fixture(page, "status");
    let* () = sleep(400);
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
  let* () = privateOnly(page, before);
  Server.pause(server);
  let* () = assertLost(page, ());
  Server.resume(server);
  let* () = sleep(500);
  let* () = P.click(page, reconnect);
  let* after = invite();
  check(before == after && before != "", "host seat changed");
  let* () = P.click(page, "button:text-is('Leave table')");
  let* _ = wait(page, deal);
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
  Server.pause(server);
  let* () = assertLost(page, ());
  Server.resume(server);
  let* () = sleep(500);
  let* () = P.click(page, reconnect);
  let* _ = wait(page, hand);
  let* restored = cards();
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

let expiredTurn = ({page, frames, _}) => {
  let* () = startHand(page);
  let* _ = wait(page, call);
  let* () = fixture(page, "remember");
  let* () = P.click(page, call);
  let* _ = wait(page, ".seat-0 .last-action:has-text('Call')");
  let* () = fixture(page, "stale");
  let* () = sleep(500);
  check(frames.rejected == 1 && frames.sequence == 3, "stale turn with a fresh ID was not rejected");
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

let shared = (~guest, ~sameContext, browser, {page, context, frames, transport, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let* url = inputValue(P.locator(page, "#table-invite"));
  let join = guestContext => {
    let* other = P.newPageInContext(guestContext);
    let otherFrames = observe(~timings=frames.timings, ~viewer="guest", other);
    let* () = init(other, value => setItem("poker.transport", value), guest);
    let* () = P.addInitScriptFile(other, {"path": "demos/poker/tests/browser/generated/poker-probe.js"});
    let* _ = P.goto(other, url);
    let* _ = wait(other, ".next-hand-status:has-text('Waiting for the host')");
    let* () = privateOnly(page, url);
    let* () = privateOnly(other, Js.String.slice(~start=(-24), url));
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
      && frames.attaches == (transport == "resync" ? 2 : 0)
      && otherFrames.attaches == (guest == "resync" ? 1 : 0), "wrong socket or binding count");
    let* () = P.click(page, ".action-buttons .raise-action:enabled");
    let* _ = wait(other, call);
    let* () = P.click(other, ".action-buttons .fold-action:enabled");
    let* _ = wait(page, "button:text-is('Reopen lobby')");
    let* () = P.click(page, "button:text-is('Reopen lobby')");
    let* _ = wait(page, "#table-invite");
    let* () = P.click(other, "button:text-is('Leave table')");
    let* _ = wait(other, deal);
    check(frames.sockets == 1 && otherFrames.sockets == 1, "reopened a physical connection");
    resolve();
  };
  sameContext ? join(context) : using(P.newContext(browser), P.closeContext, join);
};

let invalid = ({page, frames, _}) => {
  let* _ = P.goto(page, Server.baseUrl ++ "/?invite#table=invalid");
  let* _ = wait(page, ".next-hand-status:has-text('Invalid table link')");
  let* () = assertLost(page, ());
  let* buttons = count(P.locator(page, "button:enabled"));
  check(buttons == 1 && frames.attaches == 1, "invalid invite fell back to solo");
  resolve();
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
    let* () = assertLost(tab, ());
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

let run = browser => {
  let* () = using(Server.start(None), Server.stop, server => {
    let runFor = transport => {
      let test = (name, run) =>
        switch (Js.Dict.get(TestServer.env, "POKER_BROWSER_FILTER")) {
        | Some(filter) when !BrowserTestUtils.includes(transport ++ " " ++ name, filter) => resolve()
        | _ => scenario(~transport, browser, server, name, run)
        };
      let* () = test("SSR, hydration and confirmed chips", smoke);
      let* () = test("two viewers, betting, restart and leave", shared(~guest=transport, ~sameContext=false, browser));
      let* () = if (transport == "resync") {
        let* () = test("mixed same-origin tabs", shared(~guest="bridge", ~sameContext=true, browser));
        let* () = test("invalid invite", invalid);
        let* () = test("stale second click", expiredTurn);
        test("same-hand events and duplicate batches", events);
      } else {resolve()};
      let* () = test("time bank, missed blind return and replay", bank);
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
