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
[@mel.send] external send: (cdp, string, {. "state": string}) => t(unit) = "send";
[@mel.send] external count: P.locator => t(int) = "count";
[@mel.send] external attribute: (P.locator, string) => t(string) = "getAttribute";
[@mel.send] external inputValue: P.locator => t(string) = "inputValue";
[@mel.send] external html: response => t(string) = "text";
[@mel.send] external init: (P.page, string => unit, string) => t(unit) = "addInitScript";
[@mel.scope "sessionStorage"] external setItem: (string, string) => unit = "setItem";
[@mel.scope "window"] external bust: unit => unit = "pokerBust";
[@mel.scope "window"] external idle: unit => unit = "pokerIdle";
[@mel.scope "window"] external closeCode: int = "pokerCloseCode";
[@mel.send] external finally: (t('a), unit => t(unit)) => t('a) = "finally";

let using = (acquire, release, run) => {
  let* resource = acquire;
  finally(resolve() |> then_(() => run(resource)), () => release(resource));
};

type counts = {
  mutable sockets: int,
  mutable actions: int,
  mutable states: int,
  mutable pongs: int,
  mutable lastPong: float,
};

/* Observe across reloads without retaining credentials, cards or frame bodies. */
let observe = page => {
  let frames = {sockets: 0, actions: 0, states: 0, pongs: 0, lastPong: 0.};
  let kind = frame => {
    let dict = payload(frame)->Js.Json.parseExn->Js.Json.decodeObject->Option.get;
    Js.Dict.unsafeGet(dict, "type")->Js.Json.decodeString->Option.get;
  };
  onSocket(page, "websocket", socket => {
    frames.sockets = frames.sockets + 1;
    onFrame(socket, "framesent", frame => switch (kind(frame)) {
    | "ping" | "restore" | "select" | "attach" | "unsubscribe" => ()
    | _ => frames.actions = frames.actions + 1
    });
    onFrame(socket, "framereceived", frame => switch (kind(frame)) {
    | "state" | "snapshot" => frames.states = frames.states + 1
    | "pong" => frames.pongs = frames.pongs + 1; frames.lastPong = Js.Date.now()
    | _ => ()
    });
  });
  frames;
};

type table = {page: P.page, context: P.browserContext, server: TestServer.t, frames: counts};
let deal = "button:text-is('Deal first hand'):enabled";
let call = ".action-buttons button:has-text('Call'):enabled";
let reconnect = "role=button[name='Reconnect']";
let disconnected = ".next-hand-status:has-text('Disconnected from the table')";
let idleMessage = ".next-hand-status:has-text('Disconnected after 10 minutes of inactivity')";
let hand = ".eyebrow:text-is('HAND 1')";

let scenario = (~transport="bridge", browser, server, label, test) =>
  using(P.newContext(browser), P.closeContext, context => {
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
    let* _ = wait(page, deal);
    let* () = test({page, context, server, frames});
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

let recover = ({page, frames, server, _}, ~focused=false, ()) => {
  let* _ = wait(page, disconnected);
  let* () = assertLost(page, ~focused, ());
  let actions = frames.actions;
  check(frames.sockets == 1 && actions > 0, "unexpected automatic recovery");
  Server.resume(server);
  let* () = sleep(300);
  let* () = P.click(page, reconnect);
  let* _ = wait(page, deal);
  let* () = sleep(500);
  check(frames.sockets == 2 && frames.actions == actions, "replayed action on reconnect");
  startHand(page);
};

let silent = (({page, frames, server, _}) as table) => {
  let* () = startHand(page);
  let* _ = wait(page, call);
  Server.pause(server);
  let* () = P.click(page, call);
  let* _ = wait(page, disconnected);
  let elapsed = Js.Date.now() -. frames.lastPong;
  Js.log2("silent from last pong (ms)", elapsed);
  check(frames.actions == 2 && frames.lastPong > 0. && elapsed >= 14900. && elapsed < 26000., "heartbeat window");
  recover(table, ());
};

let felted = (({page, server, _}) as table) => {
  let* () = startHand(page);
  Server.pause(server);
  let* () = P.evaluate(page, () => bust());
  let* _ = wait(page, ".felted-overlay button:focus");
  recover(table, ~focused=true, ());
};

let background = (({page, context, server, frames}) as table) => {
  let* cdp = session(context, page);
  let lifecycle = state => send(cdp, "Page.setWebLifecycleState", {"state": state});
  let* () = startHand(page);
  let* _ = wait(page, call);
  Server.pause(server);
  let* () = P.click(page, call);
  let* () = lifecycle("frozen");
  let* () = sleep(20500);
  let* () = lifecycle("active");
  check(frames.actions == 2, "missing in-flight action");
  recover(table, ());
};

let expiry = (~slow, {page, frames, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let* _ = wait(page, "#table-invite");
  let started = Js.Date.now();
  let* () = slow ? resolve() : P.evaluate(page, () => idle());
  let* _ = P.waitForSelectorWithTimeout(page, idleMessage, ~timeout=slow ? 625000 : 5000);
  let elapsed = Js.Date.now() -. started;
  let* code = P.evaluate(page, () => closeCode);
  check(code == 4001, "not player-idle close");
  if (slow) {
    Js.log3("seated idle elapsed ms / pongs", elapsed, frames.pongs);
    check(elapsed > 595000. && elapsed < 620000. && frames.pongs >= 115
      && Js.Date.now() -. frames.lastPong < 10000., "idle or heartbeat deadline");
  };
  assertLost(page, ());
};

let persisted = ({page, server, frames, _}) => {
  let* () = P.click(page, "button:text-is('Play with friends')");
  let invite = () => inputValue(P.locator(page, "#table-invite"));
  let* before = invite();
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
    check(first != second && first != "Face-down card", "expected two own cards");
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
  check(original == restored && frames.actions == 3, "hand changed or action replayed");
  resolve();
};

let run = browser => {
  let* () = using(Server.start(None), Server.stop, server => {
    let test = (name, run) => scenario(browser, server, name, run);
    let* () = test("SSR, hydration and confirmed chips", smoke);
    let* () = test("silent server with action in flight", silent);
    let* () = test("reconnect focus replaces empty-stack dialog", felted);
    let* () = test("frozen tab with action in flight", background);
    let* () = test("idle close event fixture", expiry(~slow=false));
    if (Js.Dict.get(TestServer.env, "POKER_BROWSER_SLOW") == Some("1")) {
      test("ten-minute player idle with transport heartbeat", expiry(~slow=true));
    } else {resolve()};
  });
  switch (Server.database()) {
  | None => resolve()
  | Some(_) as db => using(Server.start(db), Server.stop, server =>
      scenario(browser, server, "persisted host, explicit leave and solo hand", persisted))
  };
};

using(P.launch(P.chromium, P.makeLaunchOptions(~headless=true, ())), P.close, run)
|> catch(error => {
     Js.log(error);
     BrowserTestUtils.exitProcess(1);
     resolve();
   })
|> ignore;
