open Js.Promise;
open QueryRegistryTypes;

[@mel.get]
external signalValue: Tilia.Core.signal('a) => 'a = "value";

type providerProps('store) = Js.t({. value: 'store, children: React.element});
[@mel.get]
external elementProps: React.element => providerProps('store) = "props";
[@mel.get]
external propValue: providerProps('store) => 'store = "value";
[@mel.get]
external propChildren: providerProps('store) => React.element = "children";

let testProvider = (props: providerProps(string)): React.element =>
  propChildren(props);

/* Cleanup helper for browser and server resources */
let cleanup = (~browser, ~server) => {
  let closeBrowser =
    switch (browser) {
    | Some(activeBrowser) => activeBrowser->Playwright.close |> catch(_ => resolve())
    | None => resolve()
    };
  closeBrowser
  |> then_(_ =>
       switch (server) {
       | Some(activeServer) => StoreTestServer.stop(activeServer) |> catch(_ => resolve())
       | None => resolve()
       }
     );
};

/* Test 1: SSR render, add, toggle, IDB persistence, reload */
let testBasicFlow = (~page, ~baseUrl) => {
  page
  ->Playwright.goto(baseUrl ++ "/")
  |> then_(_ => BrowserTestUtils.bodyText(page))
  |> then_(text =>
       BrowserTestUtils.assertContains(~label="SSR-first render: seeded content visible immediately", ~expected="Learn ReasonML", text)
       |> then_(_ => BrowserTestUtils.assertContains(~label="SSR-first render: stats visible immediately", ~expected="0 of 3 completed", text))
       |> then_(_ => BrowserTestUtils.assertNotContains(~label="No loading placeholder on SSR-first render", ~unexpected="Loading", text))
     )
  |> then_(_ => page->Playwright.fill(".todo-input", "Store package browser test"))
  |> then_(_ => page->Playwright.click(".todo-button"))
  |> then_(_ => page->Playwright.waitForSelector("text=Store package browser test"))
  |> then_(_ => BrowserTestUtils.bodyText(page))
  |> then_(text =>
       BrowserTestUtils.assertContains(~label="Added todo persists in UI", ~expected="Store package browser test", text)
       |> then_(_ => BrowserTestUtils.assertContains(~label="Stats after add", ~expected="0 of 4 completed", text))
       |> then_(_ => BrowserTestUtils.assertNotContains(~label="No loading placeholder after add", ~unexpected="Loading", text))
     )
  |> then_(_ => page->Playwright.check(".todo-checkbox"))
  |> then_(_ => BrowserTestUtils.bodyText(page))
  |> then_(text =>
       BrowserTestUtils.assertContains(~label="Stats after toggle", ~expected="1 of 4 completed", text)
       |> then_(_ => BrowserTestUtils.assertNotContains(~label="No loading placeholder after toggle", ~unexpected="Loading", text))
     )
  |> then_(_ => BrowserTestUtils.waitForIDBContent(page, ~dbName="todo.simple", ~expectedText="Store package browser test"))
  |> then_(_ => {
       Js.log("Reloading page to verify cache reconciliation...");
       page->Playwright.reload;
     })
  |> then_(_ => BrowserTestUtils.bodyText(page))
  |> then_(text =>
       BrowserTestUtils.assertContains(~label="Cache reconciliation: added todo survives reload", ~expected="Store package browser test", text)
       |> then_(_ => BrowserTestUtils.assertContains(~label="Cache reconciliation: stats survive reload", ~expected="1 of 4 completed", text))
       |> then_(_ => BrowserTestUtils.assertNotContains(~label="No loading placeholder after reload", ~unexpected="Loading", text))
     );
};

/* Test 2: Hydration conflict — newer IDB state wins over SSR */
let testHydrationConflict = (~page) => {
  /* Seed IDB with a state that has timestamp 5000.0 (> SSR's 0.0) */
  BrowserTestUtils.seedConfirmedStateBeforeNavigation(
    page,
    ~dbName="todo.simple",
    ~scopeKey="default",
    ~timestamp=5000.0,
    ~jsonValue="{\"todos\":[{\"id\":\"idb-1\",\"text\":\"IDB wins over SSR\",\"completed\":true}],\"updated_at\":5000.0}",
  )
  |> then_(_ => page->Playwright.goto("http://127.0.0.1:8090/"))
  |> then_(_ => page->Playwright.waitForSelector(".todo-container"))
  |> then_(_ => BrowserTestUtils.textOrEmpty(page, ".todo-list"))
  |> then_(listText =>
       /* IDB state should win because timestamp 5000.0 > SSR's 0.0 */
    BrowserTestUtils.assertContains(~label="Hydration conflict: IDB state wins", ~expected="IDB wins over SSR", listText)
       /* SSR todos should NOT be present in the rendered list — this proves wholesale swap, not merge */
       |> then_(_ => BrowserTestUtils.assertNotContains(~label="Hydration conflict: SSR todos replaced", ~unexpected="Learn ReasonML", listText))
       |> then_(_ => BrowserTestUtils.assertNotContains(~label="Hydration conflict: SSR todos replaced", ~unexpected="Build an app", listText))
       |> then_(_ => BrowserTestUtils.assertNotContains(~label="Hydration conflict: SSR todos replaced", ~unexpected="Deploy to production", listText))
     )
  |> then_(_ => BrowserTestUtils.textOrEmpty(page, ".todo-stats"))
  |> then_(statsText =>
       BrowserTestUtils.assertContains(~label="Hydration conflict: IDB stats correct", ~expected="1 of 1 completed", statsText)
     );
};

/* Test 3: Cross-tab broadcast via BroadcastChannel */
let testCrossTabBroadcast = (~browser) => {
  browser
  ->Playwright.newContext
  |> then_(context =>
       /* Open first page */
       context
       ->Playwright.newPageInContext
       |> then_(pageA =>
            pageA
            ->Playwright.goto("http://127.0.0.1:8090/")
            |> then_(_ => pageA->Playwright.waitForSelector(".todo-container"))
            /* Open second page in same context (shared IDB + BroadcastChannel) */
            |> then_(_ => context->Playwright.newPageInContext)
            |> then_(pageB =>
                 pageB
                 ->Playwright.goto("http://127.0.0.1:8090/")
                 |> then_(_ => pageB->Playwright.waitForSelector(".todo-container"))
                 /* Modify state in page A */
                 |> then_(_ => pageA->Playwright.fill(".todo-input", "BroadcastChannel sync todo"))
                 |> then_(_ => pageA->Playwright.click(".todo-button"))
                 /* Wait for optimistic render on page A */
                 |> then_(_ => pageA->Playwright.waitForSelector("text=BroadcastChannel sync todo"))
                 /* Check durability independently of delivery to the peer. */
                 |> then_(_ => BrowserTestUtils.waitForIDBContent(pageA, ~dbName="todo.simple", ~expectedText="BroadcastChannel sync todo"))
                 /* Page B should receive the broadcast WITHOUT reload */
                 |> then_(_ => pageB->Playwright.waitForSelector("text=BroadcastChannel sync todo"))
                 |> then_(_ => BrowserTestUtils.bodyText(pageB))
                 |> then_(text =>
                      BrowserTestUtils.assertContains(~label="Cross-tab: page B received broadcast", ~expected="BroadcastChannel sync todo", text)
                      |> then_(_ => BrowserTestUtils.assertContains(~label="Cross-tab: page B stats correct", ~expected="0 of 4 completed", text))
                    )
                 /* Receiving a peer update must not suppress the next local edit. */
                 |> then_(_ => pageB->Playwright.fill(".todo-input", "Reply from tab B"))
                 |> then_(_ => pageB->Playwright.click(".todo-button"))
                 |> then_(_ => pageA->Playwright.waitForSelector("text=Reply from tab B"))
                 |> then_(_ => BrowserTestUtils.bodyText(pageA))
                 |> then_(text =>
                      BrowserTestUtils.assertContains(
                        ~label="Cross-tab: recipient publishes its next edit",
                        ~expected="0 of 5 completed",
                        text,
                      )
                    )
                 |> then_(_ => context->Playwright.closeContext)
               )
          )
     );
};

let testOptionalQueryHooksPreserveHookOrder = (~browser) => {
  let url =
    "file://"
    ++ Playwright.cwd()
    ++ "/packages/universal-reason-react/store/test-browser/generated/StoreHookOrderApp.html";

  browser
  ->Playwright.newPage
  |> then_(page => {
       let pageErrors = ref([||]);
       let appendError = message =>
         pageErrors := pageErrors.contents->Js.Array.concat(~other=[|message|]);
       Playwright.onPageError(page, "pageerror", appendError);
       Playwright.onConsole(page, "console", message => {
         if (Playwright.type_(message) == "error") {
           appendError(Playwright.text(message));
         };
       });

       page
       ->Playwright.goto(url)
       |> then_(_ => page->Playwright.waitForSelector("text=enabled"))
       |> then_(_ =>
            BrowserTestUtils.assertTrue(
              ~label="Optional query hooks preserve hook order when params toggle from None to Some",
              Array.length(pageErrors.contents) == 0,
              ~details=Array.length(pageErrors.contents) > 0 ? pageErrors.contents[0] : "page reported no completion",
            )
          )
     });
};

let rec waitForExactText = (~page, ~selector, ~expected, ~label, ~attemptsLeft) =>
  BrowserTestUtils.textOrEmpty(page, selector)
  |> then_(text =>
       if (text == expected) {
         BrowserTestUtils.assertTrue(
           ~label,
           true,
           ~details="expected text observed",
         );
       } else if (attemptsLeft <= 0) {
         BrowserTestUtils.assertTrue(
           ~label,
           false,
           ~details=
             "expected "
             ++ expected
             ++ " in "
             ++ selector
             ++ ", got "
             ++ text,
         );
       } else {
         BrowserTestUtils.sleep(20)
         |> then_(_ =>
              waitForExactText(
                ~page,
                ~selector,
                ~expected,
                ~label,
                ~attemptsLeft=attemptsLeft - 1,
              )
            );
       }
     );

/* Real browser store, with the peer controlled by Playwright. A private
   command is deliberately never acknowledged. Only the normal offline
   store should replay its seeded action after the next mount. */
module PolicyTest = {
  type socket;
  [@mel.send] external routeWebSocket: (Playwright.page, string, socket => unit) => Js.Promise.t(unit) = "routeWebSocket";
  [@mel.send] external onMessage: (socket, string => unit) => unit = "onMessage";
  [@mel.send] external send: (socket, string) => unit = "send";
  [@mel.send] external drop: socket => Js.Promise.t(unit) = "close";
  [@mel.send] external addScript: (Playwright.page, {. "path": string}) => Js.Promise.t(unit) = "addScriptTag";
  let (let*) = (promise, f) => then_(f, promise);

  let mount = (page, mode) => {
    let* _ = Playwright.goto(page, StoreTestServer.baseUrl ++ "/readyz" ++ mode);
    addScript(page, {"path": Playwright.cwd()
      ++ "/packages/universal-reason-react/store/test-browser/generated/StorePolicyApp.bundle.js"});
  };

  let ack = (socket, id) => {
    let reply = (channel, status) =>
      StoreJson.stringify(value => value, StoreJson.Object.make(dict => {
        StoreJson.Object.setString(dict, "type", "ack");
        StoreJson.Object.setString(dict, "channel", channel);
        StoreJson.Object.setString(dict, "actionId", String.lowercase_ascii(id));
        StoreJson.Object.setString(dict, "status", status);
      }));
    send(socket, {|{"type":"batch","messages":[|} ++ reply("wrong", "error")
      ++ "," ++ reply("todos", "ok") ++ "," ++ reply("todos", "error") ++ "]}");
  };

  /* Inspect document listeners through CDP without injecting script. */
  type cdp;
  [@mel.send] external context: Playwright.page => Playwright.browserContext = "context";
  [@mel.send] external session: (Playwright.browserContext, Playwright.page) => Js.Promise.t(cdp) = "newCDPSession";
  [@mel.send] external dispatchEvent: (Playwright.page, string, string) => Js.Promise.t(unit) = "dispatchEvent";
  type nodeResult;
  type listener;
  [@mel.get] external remote: nodeResult => Js.t({. objectId: string}) = "object";
  [@mel.get] external eventName: listener => string = "type";
  [@mel.send] external documentNode: (cdp, string) =>
    Js.Promise.t(Js.t({. root: Js.t({. nodeId: int})})) = "send";
  [@mel.send] external resolveNode: (cdp, string, {. "nodeId": int}) =>
    Js.Promise.t(nodeResult) = "send";
  [@mel.send] external listeners: (cdp, string, {. "objectId": string}) =>
    Js.Promise.t(Js.t({. listeners: array(listener)})) = "send";
  let visibilityListeners = client => {
    let* doc = documentNode(client, "DOM.getDocument");
    let* node = resolveNode(client, "DOM.resolveNode", {"nodeId": doc##root##nodeId});
    let* result = listeners(client, "DOMDebugger.getEventListeners", {"objectId": remote(node)##objectId});
    resolve(Array.length(result##listeners->Js.Array.filter(~f=l => eventName(l) == "visibilitychange")));
  };

  [@mel.send] external contains: (string, string) => bool = "includes";
  let owner = browser => {
    let baseUrl = "http://127.0.0.1:8096";
    let* cleanup = Owner_wire.start();
    let test = (mode, label) => {
      let* page = Playwright.newPage(browser);
      let leaked = ref(false);
      Playwright.onConsole(page, "console", message => {
        let line = Playwright.text(message);
        if (contains(line, "secret") || contains(line, "replacement")) {leaked := true};
      });
      let* _ = Playwright.goto(page, baseUrl ++ "/#" ++ mode);
      let* client = session(context(page), page);
      let* initial = visibilityListeners(client);
      let* () = addScript(page, {"path": Playwright.cwd()
        ++ "/packages/universal-reason-react/store/test-browser/generated/StorePolicyApp.bundle.js"});
      let* () = if (mode == "visibility") {
        let* _ = Playwright.waitForSelector(page, "body[data-ready]");
        let* active = visibilityListeners(client);
        let* () = BrowserTestUtils.assertTrue(~label="One visibility listener while active",
          active == initial + 1, ~details="Unexpected visibility listener count");
        /* Headless Chromium does not reliably change document visibility on
           freeze/thaw. Bubble a visibilitychange to the real document while
           it is visible; the listener and elapsed-time check are unmocked. */
        dispatchEvent(page, "body", "visibilitychange");
      } else {resolve()};
      let* _ = Playwright.waitForSelector(page, "body[data-policy-result]");
      let* result = BrowserTestUtils.bodyText(page);
      let* () = BrowserTestUtils.assertTrue(~label, result == "Owner checks passed", ~details=result);
      let* () = if (mode == "sessions") {
        BrowserTestUtils.assertTrue(~label="No snapshot credential in console output",
          !leaked^, ~details="Credential logged");
      } else {resolve()};
      let* remaining = visibilityListeners(client);
      BrowserTestUtils.assertTrue(~label=mode ++ ": visibility listener removed",
        remaining == initial, ~details="Visibility listener leaked");
    };
    test("owner", "Shared transport: real upgrades, recovery, wake, stalled handshake and release")
    |> then_(() => test("review", "Lease retirement, setManual, query isolation, late baselines and private endings"))
    |> then_(() => test("session-review", "Cold attach, reentrant endings, throwing observers, invalid cursors and terminal silence"))
    |> then_(() => test("sessions", "Private attach, credentials, safe positions, deadlines and terminal isolation"))
    |> then_(() => test("mixed", "Two mounted stores and queries: routing, replay, release orders and retirement"))
    |> then_(() => test("visibility", "A visible document checks elapsed heartbeat time"))
    |> catch(error => {cleanup(); BrowserTestUtils.rejectPromiseError(error)})
    |> then_(() => {cleanup(); resolve()});
  };

  let handoff = (browser, suffix) => {
    let* context = Playwright.newContext(browser);
    let* sender = Playwright.newPageInContext(context);
    let* peer = Playwright.newPageInContext(context);
    let original = ref(None);
    let writes = ref([||]);
    let route = (page, first) =>
      routeWebSocket(page, "**/_events", socket =>
        onMessage(socket, frame => {
          let json = StoreJson.parse(frame);
          let field = fieldName =>
            StoreJson.requiredField(~json, ~fieldName, ~decode=Melange_json.Primitives.string_of_json);
          if (field("type") == "mutation" && field("channel") == "todos") {
            let id = field("actionId");
            writes := (writes^)->Js.Array.concat(~other=[|id|]);
            if (first) {
              original := Some(socket);
              send(socket, {|{"type":"custom","channel":"todos","payload":"sent"}|});
            } else {
              ack(socket, id);
            };
          };
        })
      );
    let* () = route(sender, true);
    let* () = route(peer, false);
    let* () = mount(sender, "#sender" ++ suffix);
    let* _ = Playwright.waitForSelector(sender, "body[data-write-sent]");
    let* () = mount(peer, "#peer" ++ suffix);
    let* _ = Playwright.waitForSelector(peer, "body[data-policy-result]");
    let* peerId = BrowserTestUtils.bodyText(peer);
    let* () = drop(Option.get(original^));
    let* _ = Playwright.waitForSelector(sender, "body[data-policy-result]");
    let* senderId = BrowserTestUtils.bodyText(sender);
    let* () = Playwright.closeContext(context);
    BrowserTestUtils.assertTrue(
      ~label="A peer tab resumes one write; the origin settles on reconnect without another send" ++ suffix,
      UUID.isValidKey(senderId) && peerId == senderId && writes^ == [|senderId, senderId|],
      ~details="The tabs disagreed on the UUID or reopened a completed action",
    );
  };

  let run = browser => {
    let commands = ref([||]);
    let attempts = ref([||]);
    let replays = ref(0);
    let connections = ref(0);
    let* page = Playwright.newPage(browser);
    let* () = routeWebSocket(page, "**/_events", socket => {
      incr(connections);
      onMessage(socket, frame => {
        let json = StoreJson.parse(frame);
        let field = fieldName =>
          StoreJson.requiredField(~json, ~fieldName, ~decode=Melange_json.Primitives.string_of_json);
        switch (field("type")) {
        | "ping" => send(socket, {|{"type":"pong"}|})
        | "select" when field("subscription") == "private" =>
          send(socket, {|{"type":"snapshot","channel":"private","payload":"confirmed"}|})
        | "command" =>
          commands := (commands^)->Js.Array.concat(~other=[|field("action")|])
        | "mutation" when field("channel") == "todos" =>
          let id = field("actionId");
          /* Same event before and after a real reconnect. A later deliberate
             dispatch emits another event with identical content. */
          let chunk = eventId => send(socket,
            {|{"type":"custom","channel":"todos","eventId":"|} ++ eventId ++ {|","payload":"chunk"}|}
          );
          if (field("action") == "add todo") {
            chunk(RealtimeEventTest.id);
            incr(replays);
            ack(socket, id);
          } else {
            attempts := (attempts^)->Js.Array.concat(~other=[|id|]);
            switch (Array.length(attempts^)) {
            | 1 => drop(socket)->ignore
            | 2 => () /* Lose a reply after reconnect to exercise the retry timer. */
            | _ =>
              chunk(RealtimeEventTest.id);
              chunk(RealtimeEventTest.other);
              ack(socket, id);
            };
          };
        | _ => ()
        };
      });
    });
    let* () = mount(page, "");
    let* _ = Playwright.waitForSelectorWithTimeout(
      page, "body[data-policy-result]", ~timeout=25000,
    );
    let* outcome = BrowserTestUtils.bodyText(page);
    let* () = BrowserTestUtils.assertTrue(
      ~label="Mounted private sessions isolate storage, time out and dispose",
      outcome == "Policy checks passed",
      ~details=outcome,
    );
    let* () = BrowserTestUtils.assertTrue(
      ~label="Only durable writes retry; one UUID survives reconnect and timeout",
      commands^ == [|"timeout", "dispose"|] && replays^ == 1 && connections^ == 4
      && switch (attempts^) {
         | [|first, reconnect, retry, second|] =>
           UUID.isValidKey(first) && first == reconnect && first == retry
           && UUID.isValidKey(second) && second != first
         | _ => false
         },
      ~details="Unexpected private send, replay count or action identity",
    );
    let* () = handoff(browser, "");
    handoff(browser, "-pruned");
  };
};

let testUseMutationResultBrowserState = (~browser) => {
  let url =
    "file://"
    ++ Playwright.cwd()
    ++ "/packages/universal-reason-react/store/test-browser/generated/StoreMutationHookApp.html";

  browser
  ->Playwright.newPage
  |> then_(page =>
       page
       ->Playwright.goto(url)
       |> then_(_ => page->Playwright.waitForSelector("#mutation-hook-app"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#snapshot-order",
              ~expected="newer",
              ~label="IndexedDB ignores older confirmed snapshots",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ => page->Playwright.click("#mutation-rerender"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-stable",
              ~expected="yes",
              ~label="useMutationResult keeps mutate identity stable across rerender",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-fn-stable",
              ~expected="yes",
              ~label="useMutation keeps mutation function identity stable across rerender",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ => page->Playwright.click("#mutation-success"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-loading",
              ~expected="loading",
              ~label="useMutationResult exposes loading while mutation is pending",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-completed",
              ~expected="1",
              ~label="useMutationResult resolves successful mutation promise",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-loading",
              ~expected="idle",
              ~label="useMutationResult clears loading after mutation settles",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ => page->Playwright.click("#mutation-failure"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-error",
              ~expected="none",
              ~label="useMutationResult clears stale error before a new mutation",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-loading",
              ~expected="loading",
              ~label="useMutationResult tracks loading for rejected mutation",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-error",
              ~expected="boom",
              ~label="useMutationResult exposes rejected mutation error",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-loading",
              ~expected="idle",
              ~label="useMutationResult clears loading after rejected mutation settles",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-calls",
              ~expected="2",
              ~label="useMutationResult dispatches each mutation once",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ => page->Playwright.click("#mutation-fn-success"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-fn-completed",
              ~expected="1",
              ~label="useMutation function resolves successful mutation promise",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-fn-calls",
              ~expected="1",
              ~label="useMutation function dispatches mutation once",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#mutation-fn-last-param",
              ~expected="fn-ok",
              ~label="useMutation function forwards typed params",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-count",
              ~expected="0",
              ~label="store-scoped mutation fixture starts from empty local state",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-query-loading",
              ~expected="not-loading",
              ~label="store-scoped useQuery returns a skipped query result",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-query-store-count",
              ~expected="0",
              ~label="store-scoped useQueryStore returns the reactive store",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ => page->Playwright.click("#scoped-mutation-rerender"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-fn-stable",
              ~expected="yes",
              ~label="store-scoped useMutation keeps function identity stable",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-result-stable",
              ~expected="yes",
              ~label="store-scoped useMutationResult keeps mutate identity stable",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ => page->Playwright.click("#scoped-mutation-fn-success"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-fn-completed",
              ~expected="1",
              ~label="store-scoped useMutation resolves successful dispatch",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-count",
              ~expected="2",
              ~label="store-scoped useMutation dispatch updates local FRP state",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ => page->Playwright.click("#scoped-mutation-result-success"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-result-completed",
              ~expected="1",
              ~label="store-scoped useMutationResult resolves successful dispatch",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-count",
              ~expected="5",
              ~label="store-scoped useMutationResult dispatch updates local FRP state",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-query-store-count",
              ~expected="5",
              ~label="store-scoped useQueryStore stays reactive after mutations",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ => page->Playwright.click("#scoped-mutation-blocked"))
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-error",
              ~expected="blocked",
              ~label="store-scoped useMutationResult exposes guard-denied dispatch error",
              ~attemptsLeft=25,
            )
          )
       |> then_(_ =>
            waitForExactText(
              ~page,
              ~selector="#scoped-mutation-count",
              ~expected="5",
              ~label="store-scoped guard-denied dispatch does not mutate local state",
              ~attemptsLeft=25,
            )
          )
     );
};

let loadedSignalContains = (signal, expected) =>
  switch (signal->signalValue) {
  | Loaded(rows) =>
    Array.length(rows) == 1
    && switch (
         StoreJson.tryDecode(Melange_json.Primitives.string_of_json, rows[0])
       ) {
       | Some(value) => value == expected
       | None => false
       }
  | Loading
  | Error(_) => false
  };

let errorSignalContains = (signal, expected) =>
  switch (signal->signalValue) {
  | Error(message) => message == expected
  | Loading
  | Loaded(_) => false
  };

let testQueryCacheHydrateUpdatesExistingSignal = () => {
  let cache = QueryCache.make();
  let key = makeKey(~channel="hydrate-channel", ~paramsHash="first");
  let signal = QueryCache.getSignal(~t=cache, ~key);

  QueryCache.hydrate(
    ~t=cache,
    ~jsonStr="{\"" ++ key ++ "\":{\"_tag\":\"Loaded\",\"data\":[\"hydrated\"]}}",
  );

  BrowserTestUtils.assertTrue(
    ~label="QueryCache hydrate updates existing signal",
    loadedSignalContains(signal, "hydrated")
    && loadedSignalContains(QueryCache.getSignal(~t=cache, ~key), "hydrated"),
    ~details="hydration replaced the signal instead of updating it",
  );
};

let testQueryCacheHydrateUpdatesExistingSignalWithError = () => {
  let cache = QueryCache.make();
  let key = makeKey(~channel="hydrate-error-channel", ~paramsHash="first");
  let signal = QueryCache.getSignal(~t=cache, ~key);

  QueryCache.hydrate(
    ~t=cache,
    ~jsonStr="{\"" ++ key ++ "\":{\"_tag\":\"Error\",\"message\":\"query failed\"}}",
  );

  BrowserTestUtils.assertTrue(
    ~label="QueryCache hydrate updates existing signal with error",
    errorSignalContains(signal, "query failed")
    && errorSignalContains(QueryCache.getSignal(~t=cache, ~key), "query failed"),
    ~details="error hydration replaced the signal instead of updating it",
  );
};

let testNoQueryConfigDoesNotRegisterLoadedResultListener = () => {
  let cache = UseQuery.getQueryCache();
  let beforeCount = QueryCache.InternalForTests.loadedResultListenerCount(~t=cache);
  let listenerIdRef = ref(None);
  let confirmedStateRef = ref(0);
  let refreshCount = ref(0);
  let refreshOptimisticState = () => refreshCount := refreshCount.contents + 1;
  let queriesConfig: StoreOffline.Local.queriesConfig(int) = {
    applyQueryResult: (~state, ~channel as _, ~rows as _) => state + 1,
  };

  StoreOffline.Local.replaceLoadedQueryResultListener(
    ~listenerIdRef,
    ~queryCache=cache,
    ~queriesConfig=Some(queriesConfig),
    ~confirmedStateRef,
    ~refreshOptimisticState,
    (),
  );

  let registeredCount = QueryCache.InternalForTests.loadedResultListenerCount(~t=cache);
  StoreOffline.Local.replaceLoadedQueryResultListener(
    ~listenerIdRef,
    ~queryCache=cache,
    ~queriesConfig=None,
    ~confirmedStateRef,
    ~refreshOptimisticState,
    (),
  );

  BrowserTestUtils.assertTrue(
    ~label="No query config avoids loaded-result listeners",
    registeredCount == beforeCount + 1
    && QueryCache.InternalForTests.loadedResultListenerCount(~t=cache) == beforeCount
    && listenerIdRef.contents == None
    && refreshCount.contents == 0,
    ~details="no-query stores kept a global loaded-result listener",
  );
};

let testLoadedResultListenersAreCacheScoped = () => {
  let globalCache = UseQuery.getQueryCache();
  let isolatedCache = QueryCache.make();
  let key = makeKey(~channel="isolated-channel", ~paramsHash="first");
  let notifiedByIsolatedCache = ref(false);
  let notifiedByGlobalCache = ref(false);
  let listenerId =
    QueryCache.listenLoadedResults(~t=globalCache, loadedResult => {
      switch (loadedResult.QueryCache.channel) {
      | "isolated-channel" => notifiedByGlobalCache := true
      | _ => ()
      };
    });

  QueryCache.hydrate(
    ~t=isolatedCache,
    ~jsonStr="{\"" ++ key ++ "\":{\"_tag\":\"Loaded\",\"data\":[\"isolated\"]}}",
  );
  notifiedByIsolatedCache := notifiedByGlobalCache.contents;
  QueryCache.hydrate(
    ~t=globalCache,
    ~jsonStr="{\"" ++ key ++ "\":{\"_tag\":\"Loaded\",\"data\":[\"global\"]}}",
  );
  QueryCache.unlistenLoadedResults(~t=globalCache, listenerId);

  BrowserTestUtils.assertTrue(
    ~label="QueryCache loaded-result listeners are cache-scoped",
    !notifiedByIsolatedCache.contents && notifiedByGlobalCache.contents,
    ~details="an isolated QueryCache emitted loaded rows to the global cache listener",
  );
};

let testLoadedResultListenersPreserveQueryKey = () => {
  let cache = QueryCache.make();
  let firstKey = makeKey(~channel="same-channel", ~paramsHash="first");
  let secondKey = makeKey(~channel="same-channel", ~paramsHash="second");
  let firstSeen = ref(false);
  let secondSeen = ref(false);
  let sameChannelCount = ref(0);
  let listenerId =
    QueryCache.listenLoadedResults(~t=cache, loadedResult => {
      if (loadedResult.QueryCache.channel == "same-channel") {
        sameChannelCount := sameChannelCount.contents + 1;
      };
      if (loadedResult.QueryCache.key == firstKey) {
        firstSeen := true;
      };
      if (loadedResult.QueryCache.key == secondKey) {
        secondSeen := true;
      };
    });

  QueryCache.hydrate(
    ~t=cache,
    ~jsonStr=
      "{"
      ++ "\""
      ++ firstKey
      ++ "\":{\"_tag\":\"Loaded\",\"data\":[\"first\"]},"
      ++ "\""
      ++ secondKey
      ++ "\":{\"_tag\":\"Loaded\",\"data\":[\"second\"]}"
      ++ "}",
  );
  QueryCache.unlistenLoadedResults(~t=cache, listenerId);

  BrowserTestUtils.assertTrue(
    ~label="QueryCache loaded-result listeners preserve query keys",
    firstSeen.contents
    && secondSeen.contents
    && sameChannelCount.contents == 2,
    ~details="same-channel query results could not be distinguished by key",
  );
};

let testQueryCacheAllowsSameOriginTransport = () =>
  BrowserTestUtils.assertTrue(
    ~label="QueryCache allows same-origin transport",
    QueryCache.InternalForTests.shouldUseTransport(
      ~eventUrl="/_events",
      ~baseUrl="",
    )
    && QueryCache.InternalForTests.shouldUseTransport(
         ~eventUrl="/_events",
         ~baseUrl="http://127.0.0.1:8080",
       )
    && QueryCache.InternalForTests.shouldUseTransport(
         ~eventUrl="",
         ~baseUrl="http://127.0.0.1:8080",
       ) == false,
    ~details="same-origin query cache subscriptions required an unnecessary base URL",
  );

let testQueryCacheErrorsUncachedQueryWithoutTransport = () => {
  let cache = QueryCache.make();
  let key = makeKey(~channel="uncached-channel", ~paramsHash="first");
  let signal = QueryCache.getSignal(~t=cache, ~key);
  let (_signal, unsubscribe) =
    QueryCache.subscribe(
      ~t=cache,
      ~key,
      ~channel="uncached-channel",
      (),
    );
  unsubscribe();

  BrowserTestUtils.assertTrue(
    ~label="QueryCache errors uncached query without transport",
    errorSignalContains(
      signal,
      QueryCache.uninitializedTransportMessage,
    ),
    ~details="uncached query stayed loading forever without initialized transport",
  );
};

let testQueryCacheKeepsHydratedQueryWithoutTransport = () => {
  let cache = QueryCache.make();
  let key = makeKey(~channel="hydrated-without-transport", ~paramsHash="first");
  let signal = QueryCache.getSignal(~t=cache, ~key);
  QueryCache.hydrate(
    ~t=cache,
    ~jsonStr="{\"" ++ key ++ "\":{\"_tag\":\"Loaded\",\"data\":[\"hydrated\"]}}",
  );
  let (_signal, unsubscribe) =
    QueryCache.subscribe(
      ~t=cache,
      ~key,
      ~channel="hydrated-without-transport",
      (),
    );
  unsubscribe();

  BrowserTestUtils.assertTrue(
    ~label="QueryCache keeps hydrated query without transport",
    loadedSignalContains(signal, "hydrated"),
    ~details="missing transport overwrote SSR-hydrated query data",
  );
};

module Socket = RealtimeClient.Socket;

let testSessionHeartbeat = () => {
  let state = Socket.getOrCreateState(~eventUrl="/test-session", ~baseUrl="");
  let frames = ref(0);
  let disconnects = ref(0);
  let stream: Socket.stream = {
    onFrame: _ => incr(frames),
    onDisconnect: _ => incr(disconnects),
  };
  state.stream = Some(stream);
  state.connectionState.last_pong = 0.0;
  Socket.receiveFrame(state, {|{"type":"state"}|});
  let silent = state.connectionState.last_pong == 0.0;
  Socket.receiveFrame(state, {|{ "type" : "pong" }|});
  let alive = state.connectionState.last_pong > 0.0;
  Socket.finishStream(state, 1006);
  Socket.finishStream(state, 1006);
  BrowserTestUtils.assertTrue(
    ~label="Session heartbeat separates game frames from pongs and disconnects once",
    silent && alive && frames^ == 1 && disconnects^ == 1
    && !Socket.heartbeatExpired(15000.0, 0.0)
    && Socket.heartbeatExpired(20000.0, 0.0)
    && Socket.InternalForTests.activeStateCount() == 0,
    ~details="Invalid heartbeat timeout, frame routing, or cleanup",
  );
};

module Mux = RealtimeClientMultiplexed.Multiplexed;

let testSharedOwner = () => {
  let make = () => Mux.make(~eventUrl="/demo/_events", ~baseUrl="https://test.invalid");
  let owner = make();
  let independent = make();
  /* Hold the probe open without starting network I/O. Exercise the public
     subscriptions, real decoder, owner teardown and late-close guards. */
  owner.owner.isConnecting = true;
  independent.owner.isConnecting = true;
  Mux.setManual(owner);
  let updates = ref(0);
  let snapshots = ref(0);
  let acks = ref(0);
  let closes = ref(0);
  let subscribe = (mux, channel) => Mux.subscribe(
    ~channel,
    ~onClose=() => incr(closes),
    ~onPatch=(~payload as _, ~timestamp as _) => incr(updates),
    ~onSnapshot=_ => incr(snapshots),
    ~onAck=(_, _, _) => incr(acks),
    mux,
  );
  let table = subscribe(owner, "seat:table");
  let query = subscribe(owner, "history");
  let _ = subscribe(independent, "history");
  Socket.receiveFrame(owner.owner, "malformed");
  Socket.receiveFrame(owner.owner, {|{"type":"batch","messages":[
    {"type":"snapshot","channel":"table","payload":{}},
    {"type":"patch","channel":"history","payload":{}},
    {"type":"ack","channel":"table","actionId":"1","status":"ok"}
  ]}|});
  Mux.unsubscribe(owner, table);
  Mux.unsubscribe(owner, table);
  let peerSurvived = !owner.owner.isClosing && Hashtbl.length(owner.handles) == 1;
  Socket.receiveFrame(owner.owner, {|{"type":"snapshot","channel":"table","payload":{}}|});
  Socket.receiveFrame(owner.owner, {|{"type":"patch","channel":"history","payload":{}}|});
  Socket.disconnected(owner.owner, 4001);
  Socket.disconnected(owner.owner, 1006);
  let isolated = !independent.owner.isClosing && owner.owner.closeCode == 4001
    && owner.owner.reconnectTimeoutId == None && owner.owner.probe.canceled;
  Mux.unsubscribe(owner, query);
  Mux.dispose(owner);
  Mux.dispose(independent);
  BrowserTestUtils.assertTrue(
    ~label="Scoped subscriptions survive peer release and disconnect once",
    snapshots^ == 1 && updates^ == 2 && acks^ == 0 && closes^ == 1
    && peerSurvived && isolated && independent.owner.probe.canceled,
    ~details="Channel fanout, isolation, or manual close policy regressed",
  );
};

let testRealtimeClientKeepsStatesPerUrl = () => {
  RealtimeClient.Socket.InternalForTests.resetStates();
  RealtimeClient.Socket.InternalForTests.touchState(
    ~eventUrl="/_events",
    ~baseUrl="http://one.test",
  );
  RealtimeClient.Socket.InternalForTests.touchState(
    ~eventUrl="/_events",
    ~baseUrl="http://two.test",
  );
  RealtimeClient.Socket.InternalForTests.touchState(
    ~eventUrl="/_events",
    ~baseUrl="http://one.test",
  );
  let count = RealtimeClient.Socket.InternalForTests.activeStateCount();
  RealtimeClient.Socket.InternalForTests.resetStates();

  BrowserTestUtils.assertTrue(
    ~label="RealtimeClient keeps websocket states per URL",
    count == 2 && RealtimeClient.Socket.InternalForTests.activeStateCount() == 0,
    ~details="different event/base URLs reused one global websocket state",
  );
};

let testHydratedProvidersPreserveOuterToInnerOrder = () => {
  let result =
    StoreBuilder.Bootstrap.withHydratedProviders(
      ~stores=[|
        ("outer", () => "outer", testProvider),
        ("inner", () => "inner", testProvider),
      |],
      ~children=React.null,
    );
  let outerProps = elementProps(result.element);
  let innerProps = elementProps(propChildren(outerProps));

  BrowserTestUtils.assertTrue(
    ~label="Bootstrap.withHydratedProviders preserves provider order",
    propValue(outerProps) == "outer" && propValue(innerProps) == "inner",
    ~details="withHydratedProviders wrapped the last provider as the outermost provider",
  );
};

let testWhenIdleWaitsForPendingActionSettlement = () => {
  let lifecycle = StoreRuntimeLifecycle.make(~storeName="browser-lifecycle", ());
  let _ = StoreRuntimeLifecycle.trackBoot(lifecycle, resolve());
  StoreRuntimeLifecycle.markActionPending(lifecycle, "pending-action");

  let resolved = ref(false);
  let idlePromise =
    StoreRuntimeLifecycle.whenIdle(~timeout=1000, lifecycle)
    |> then_(_ => {
         resolved := true;
         resolve();
       });

  BrowserTestUtils.sleep(20)
  |> then_(_ =>
       BrowserTestUtils.assertTrue(
         ~label="StoreRuntimeLifecycle.whenIdle waits for pending actions",
         !resolved.contents,
         ~details="whenIdle resolved before the pending action settled",
       )
     )
  |> then_(_ => {
       StoreRuntimeLifecycle.markActionSettled(lifecycle, "pending-action");
       idlePromise;
     })
  |> then_(_ =>
       BrowserTestUtils.assertTrue(
         ~label="StoreRuntimeLifecycle.whenIdle resolves after pending actions settle",
         resolved.contents,
         ~details="whenIdle did not resolve after the pending action settled",
       )
     );
};

/* Exercise the actual synced runtime without a socket. No IndexedDB exists
   in the test runner, so writes reject, including the terminal ledger write. */
module ProbeSchema = {
  open Melange_json.Primitives;

  type state = string;
  type action = string;
  type store = string;
  type subscription = string;
  type patch = unit;
  type stream_event = unit;
  type streaming_state = unit;

  let storeName = "ack-probe";
  let stateElementId = "ack-probe";
  let emptyState = "initial";
  let reduce = (~state, ~action as _) => state;
  let makeStore = (~state, ~derive as _=?, ()) => state;
  let scopeKeyOfState = state => state;
  let timestampOfState = _ => 0.;
  let setTimestamp = (~state, ~timestamp as _) => state;
  let state_of_json = string_of_json;
  let state_to_json = string_to_json;
  let action_of_json = string_of_json;
  let action_to_json = string_to_json;
  let subscriptionOfState = _ => None;
  let encodeSubscription = channel => channel;
  let eventUrl = "/events";
  let baseUrl = "";
  let decodePatch = _ => None;
  let updateOfPatch = (_, state) => state;
  let streams = None;
  let emptyStreamingState = ();
  let onActionError = _ => ();
  let onActionAck = None;
  let onCustom = None;
  let onMedia = None;
  let onError = None;
  let onOpen = None;
  let onMultiplexedHandle = None;
  let validate = None;
  let queries = None;
  let cache = `IndexedDB;
};

module AckProbe = StoreOffline.Synced.Make(ProbeSchema);
let onPrivateConfirmation: ref(string => unit) = ref(_ => ());
module PrivateProbe = StoreOffline.Synced.MakeWithPolicy({
  include ProbeSchema;
  let cache = `None;
  let policy = StoreOffline.Synced.PrivateOnline({
    onConfirmed: state => onPrivateConfirmation^(state),
    onDisconnect: _ => (),
  });
  let scopeKeyOfState = state => state == "other-seat" ? "other" : "seat";
  let subscriptionOfState = _ => Some("seat:table");
  let decodePatch = _ => Some(());
  let updateOfPatch = (_, state) => state ++ ":patched";
  let reduce = (~state as _, ~action as _) => failwith("Optimistic private action");
  let action_to_json = action =>
    action == "invalid" ? failwith("cannot encode") : ProbeSchema.action_to_json(action);
});

/* A typed stand-in for just the browser socket. Exercise the actual
   dispatcher, frame writer, acknowledgement handling and close path. */
[@mel.obj]
external testWire: (~readyState: int, ~send: (string => unit), ~close: (unit => unit), unit) => WebSocket.t = "";

[@mel.get] external aborted: Socket.signal => bool = "aborted";

let testReopenedBatch = () => {
  let mux = Mux.make(~eventUrl="/_events", ~baseUrl="https://test.invalid");
  mux.owner.isConnecting = true;
  let subscribe = onSnapshot => Mux.subscribe(
    ~channel="table", ~onSnapshot, ~onAck=(_, _, _) => (),
    ~onPatch=(~payload as _, ~timestamp as _) => (), mux,
  );
  let release = ref(() => ());
  let seen = ref(0);
  let first = subscribe(_ => {
    release^();
    subscribe(_ => incr(seen))->ignore;
  });
  release := () => Mux.unsubscribe(mux, first);
  mux.owner.probe.delay = 8000;
  let frame = {|{"type":"snapshot","channel":"table","payload":{}}|};
  Socket.receiveFrame(mux.owner, {|{"type":"batch","messages":[|} ++ frame ++ "," ++ frame ++ "]}");
  Socket.receiveFrame(mux.owner, frame);
  let probe = mux.owner.probe;
  let signal = Socket.signal(probe.controller);
  let reopening = !aborted(signal) && probe.delay == 8000;
  Mux.dispose(mux);
  BrowserTestUtils.assertTrue(
    ~label="Reopening discards the old batch and disposal aborts the replacement probe",
    seen^ == 1 && reopening && aborted(signal),
    ~details="Stale delivery, reset backoff or a leaked readiness request",
  );
};

let testAckRouting = () => {
  let mux = Mux.make(~eventUrl="/_events", ~baseUrl="https://test.invalid");
  mux.owner.isConnecting = true;
  let received = ref([||]);
  let subscribe = channel => Mux.subscribe(
    ~channel,
    ~onPatch=(~payload as _, ~timestamp as _) => (),
    ~onSnapshot=_ => (),
    ~onAck=(id, status, _) =>
      received := (received^)->Js.Array.concat(~other=[|(channel, id, status)|]),
    mux,
  );
  let first = subscribe("store:table");
  let _ = subscribe("query:table");
  let _ = subscribe("history");
  let writes = ref([||]);
  let send = frame => writes := (writes^)->Js.Array.concat(~other=[|frame|]);
  mux.owner.websocket = Some(testWire(~readyState=1, ~send, ~close=() => (), ()));
  let id = "019ebb8d-9185-74d6-a7b7-ed347907b650";
  let action = ProbeSchema.action_to_json("change");
  let sent = Mux.sendMutation(~subscription=first, ~actionId=id, ~action, mux);
  let reply = (key, channel, status) =>
    {|{"type":"ack","channel":"|} ++ channel ++ {|","actionId":"|} ++ key
    ++ {|","status":"|} ++ status ++ {|"}|};
  let receive = Socket.receiveFrame(mux.owner);
  receive(reply(id, "history", "error"));
  receive(reply(id, "TABLE", "error"));
  receive(reply(UUID.make(), "table", "ok"));
  receive(reply(id, "table", "later"));
  let ignored = Array.length(received^) == 0;
  receive({|{"type":"batch","messages":[|} ++ reply(String.uppercase_ascii(id), "table", "ok")
    ++ "," ++ reply(id, "table", "error") ++ "]}");
  let next = UUID.make();
  let _ = Mux.sendMutation(~subscription=first, ~actionId=next, ~action, mux);
  Mux.unsubscribe(mux, first);
  receive(reply(next, "table", "ok"));
  let uuidChannel = "store:" ++ String.uppercase_ascii(id);
  let uuidOrigin = subscribe(uuidChannel);
  let key = UUID.make();
  let _ = Mux.sendMutation(~subscription=uuidOrigin, ~actionId=key, ~action, mux);
  receive(reply(key, id, "ok"));
  let channel = StoreJson.field(StoreJson.parse((writes^)[0]), "channel");
  Mux.dispose(mux);
  BrowserTestUtils.assertTrue(
    ~label="Acks match the sending subscription and UUID exactly once",
    sent && ignored && channel == Some(ProbeSchema.action_to_json("table"))
    && received^ == [|("store:table", id, "ok"), (uuidChannel, key, "ok")|],
    ~details="Unknown, duplicate, wrong-channel or released writes reached a sibling",
  );
};

let testActionIds = () => {
  let mux = Mux.make(~eventUrl="/_events", ~baseUrl="https://test.invalid");
  let action = ProbeSchema.action_to_json("change");
  let id = UUID.make();
  let bad = id ++ ":1";
  let rejects = f =>
    try {
      f()->ignore;
      false;
    } {
    | Invalid_argument(_) => true
    };
  let rejected =
    rejects(() => Mux.sendAction(~actionId=bad, ~action, mux))
    && rejects(() =>
         RealtimeClient.commandFrameString(
           ~channel="table", ~actionId=bad, ~sequence=1, ~action,
         )
       )
    && Array.length(mux.pending) == 0;
  let queued = !Mux.sendAction(~actionId=id, ~action, mux)
    && Array.length(mux.pending) == 1 && fst(mux.pending[0]) == id;
  Mux.dispose(mux);
  BrowserTestUtils.assertTrue(
    ~label="Only UUID action IDs reach the transport queue",
    rejected && queued,
    ~details="A malformed action ID was accepted or the original UUID was lost",
  );
};

let testPrivateOnline = () => {
  module P = PrivateProbe;
  let confirmed = ref("initial");
  P.sourceRef := Some({
    get: () => confirmed^,
    set: next => confirmed := next,
    update: f => confirmed := f(confirmed^),
    revision: () => 0,
  });
  let mux = Mux.make(~eventUrl="/_events", ~baseUrl="https://test.invalid");
  Mux.setManual(mux);
  mux.owner.isConnecting = true;
  let origin = Mux.subscribeChecked(
    ~channel="seat:table",
    ~onClose=P.stopCommands,
    ~onPatch=P.handlePatch,
    ~onSnapshot=P.handleSnapshot,
    ~onSnapshotConfirmed=P.notifyConfirmed,
    ~onAck=(id, status, error) => P.handleAck(~shouldApplySideEffects=() => true, id, status, error),
    mux,
  );
  P.Controller.setConnectionHandle(Some((mux, origin)));
  let writes = ref(0);
  let keys = ref([||]);
  let send = frame => {
    let json = StoreJson.tryParse(frame)->Option.get;
    let field = fieldName =>
      StoreJson.requiredField(~json, ~fieldName, ~decode=Melange_json.Primitives.string_of_json);
    if (field("type") == "command" && field("channel") == "table") {
      incr(writes);
      let sequence = StoreJson.requiredField(
        ~json, ~fieldName="sequence", ~decode=Melange_json.Primitives.int_of_json,
      );
      let key = field("actionId");
      if (sequence == writes^ && UUID.isValidKey(key)) {
        keys := (keys^)->Js.Array.concat(~other=[|key|]);
      };
    };
  };
  mux.owner.websocket = Some(testWire(~readyState=1, ~send, ~close=() => (), ()));
  let rejected = promise => promise |> then_(_ => resolve(false)) |> catch(_ => resolve(true));
  let dispatch = () => P.dispatchForMutation("bet");
  let snapshot = (revision, value) =>
    Socket.receiveFrame(mux.owner, {|{"type":"snapshot","channel":"table","revision":|}
      ++ string_of_int(revision) ++ {|,"payload":"|} ++ value ++ {|"}|});
  let patch = n =>
    Socket.receiveFrame(mux.owner, RealtimeEventTest.frame(
      ~channel="table", ~revision=n, "patch", Some(UUID.make()),
    ));
  let premature = rejected(dispatch());
  let noEarlyWrite = writes^ == 0;
  snapshot(1, "90");
  patch(3.);
  snapshot(3, "other-seat");
  patch(4.);
  let blocked = rejected(dispatch());
  let protected = confirmed^ == "90" && writes^ == 0 && Mux.needsSnapshot(origin)
    && !mux.owner.isClosing;
  let immediate = ref(None);
  onPrivateConfirmation := state =>
    if (state == "100" && confirmed^ == state) {immediate := Some(dispatch())};
  snapshot(4, "100");
  onPrivateConfirmation := _ => ();
  let firstRejected = rejected(Option.get(immediate^));
  let id = P.lifecycle.pendingActionIdsRef.contents[0];
  let codecError = P.dispatchForMutation("invalid")
    |> then_(_ => resolve("accepted"))
    |> catch(error => resolve(switch (Js.Exn.anyToExnInternal(error)) {
         | Failure(message) => message
         | _ => "unexpected exception"
       }));
  Socket.receiveFrame(mux.owner, {|{"type":"ack","channel":"other","status":"ok","actionId":"|} ++ id ++ {|"}|});
  let stillPending = P.status().pendingActions == 1 && confirmed^ == "100" && writes^ == 1;
  Socket.receiveFrame(mux.owner, {|{"type":"ack","channel":"table","status":"ok","actionId":"|} ++ id ++ {|"}|});
  let lost = rejected(dispatch());
  /* The wire probe only records keys for consecutive sequence numbers. */
  let continued = stillPending && writes^ == 2 && Array.length(keys^) == 2;
  /* Commit arrived but its acknowledgement did not. */
  snapshot(5, "80");
  Mux.disconnect(mux);
  let offline = rejected(dispatch());
  let queued = Mux.sendAction(~actionId=UUID.make(), ~action=ProbeSchema.action_to_json("bet"), mux);
  mux.owner.onConnected();
  let safe = !queued && Array.length(mux.pending) == 0 && writes^ == 2
    && Hashtbl.length(mux.owner.pendingAcks) == 0
    && Array.length(keys^) == 2 && (keys^)[0] == id && (keys^)[1] != id
    && confirmed^ == "80" && P.serializeSnapshot("80") == "null"
    && Hashtbl.length(P.pendingActions) == 0 && Hashtbl.length(P.commands) == 0
    && P.Controller.getBroadcastChannel() == None && P.status().pendingPersistence == 0
    && P.status().pendingActions == 0 && Hashtbl.length(P.mutationWaiters) == 0;
  P.dispose();
  codecError
  |> then_(message => firstRejected |> then_(failed =>
       BrowserTestUtils.assertTrue(
         ~label="Private codec errors preserve pending commands and the next command sequence",
         message == Printexc.to_string(Failure("cannot encode")) && !failed && continued,
         ~details=message ++ ", command writes=" ++ string_of_int(writes^),
       )
     ))
  |> then_(_ => Js.Promise.all([|premature, blocked, lost, offline|]))
  |> then_(results =>
       BrowserTestUtils.assertTrue(
         ~label="Recovery permits synchronous onConfirmed commands without replaying lost acks",
         noEarlyWrite && protected && stillPending && safe && results == [|true, true, true, true|],
         ~details="Premature write, optimistic replay, cross-channel ack or an unsettled mutation",
       )
     );
};

let testSettlementDisposal = () => {
  module P = PrivateProbe;
  let id = UUID.make();
  let generation = P.scopeGenerationRef^;
  let events = ref(0);
  let listener = P.Events.listen(_ => incr(events));
  Hashtbl.replace(P.commands, id, "bet");
  StoreRuntimeLifecycle.markActionPending(P.lifecycle, id);
  let current = () => P.isCurrentScopeGeneration(generation);
  let status = StoreRuntimeLifecycle.subscribeStatus(P.lifecycle, _ =>
    if (current()) {P.dispose()}
  );
  P.handleAck(~shouldApplySideEffects=current, id, "ok", None);
  StoreRuntimeLifecycle.unsubscribeStatus(P.lifecycle, status);
  P.Events.unlisten(listener);
  BrowserTestUtils.assertTrue(
    ~label="Disposal from a settlement listener suppresses stale command events",
    !current() && events^ == 0 && Hashtbl.length(P.commands) == 0,
    ~details="A command effect escaped its session",
  );
};

let testOfflineActionCodec = () => {
  let failures = ref([||]);
  module P = StoreOffline.Synced.Make({
    include ProbeSchema;
    let cache = `None;
    let reduce = (~state as _, ~action) => action;
    let action_to_json = action =>
      action == "invalid" ? failwith("cannot encode") : ProbeSchema.action_to_json(action);
    let onActionError = message => failures := (failures^)->Js.Array.concat(~other=[|message|]);
  });
  let state = ref("initial");
  P.sourceRef := Some({
    get: () => state^, set: next => state := next, update: _ => (), revision: () => 0,
  });
  let rejected = ref(false);
  let _ = P.dispatchForMutation("invalid") |> catch(error => {
    rejected := switch (Js.Exn.anyToExnInternal(error)) {
    | Failure(message) => message == Printexc.to_string(Failure("cannot encode"))
    | _ => false
    };
    resolve();
  });
  /* Check on the next microtask rather than waiting on a potentially stuck mutation. */
  resolve() |> then_(() => {
    let pending = P.status().pendingActions;
    let unchanged = state^ == "initial" && pending == 0 && Hashtbl.length(P.pendingActions) == 0
      && Hashtbl.length(P.mutationWaiters) == 0;
    /* A plain dispatch has no promise, so the error callback is its only signal. */
    P.dispatch("invalid");
    let codecError = Printexc.to_string(Failure("cannot encode"));
    let notified = failures^ == [|codecError, codecError|] && state^ == "initial"
      && P.status().pendingActions == 0;
    let details = "state=" ++ state^ ++ ", pending=" ++ string_of_int(pending)
      ++ ", error callbacks=" ++ string_of_int(Array.length(failures^));
    P.dispatch("valid");
    let queued = state^ == "valid" && P.status().pendingActions == 1;
    P.dispose();
    BrowserTestUtils.assertTrue(
      ~label="Offline dispatch rejects codec errors before optimistic updates and queues valid actions",
      rejected^ && unchanged && notified && queued,
      ~details,
    );
  });
};

let testLateLedgerWrite = () => {
  module P = StoreOffline.Synced.Make({
    include ProbeSchema;
    let cache = `None;
  });
  let mount = () => P.sourceRef := Some({
    get: () => "initial", set: _ => (), update: _ => (), revision: () => 0,
  });
  mount();
  let pending = P.dispatchForMutation("change");
  P.dispose();
  mount();
  pending |> then_(() => resolve(false)) |> catch(_ => resolve(true))
  |> then_(rejected => {
       let empty = Hashtbl.length(P.pendingActions) == 0;
       P.dispose();
       BrowserTestUtils.assertTrue(
         ~label="A late ledger write cannot recreate a pending action after remount",
         rejected && empty,
         ~details="The previous mount restored a detached mutation",
       );
     });
};

let testAckSettlement = () => {
  let state = ref("initial");
  AckProbe.sourceRef := Some({
    get: () => state.contents,
    set: next => state := next,
    update: f => state := f(state.contents),
    revision: () => 0,
  });
  let dispatch = () => AckProbe.dispatchForMutation("change");
  let ack = status => {
    let id = AckProbe.lifecycle.pendingActionIdsRef.contents[0];
    AckProbe.handleAck(~shouldApplySideEffects=() => false, id, status, Some("denied"));
  };
  let first = dispatch();
  ack("ok");
  first
  |> then_(() => {
       let second = dispatch();
       ack("error");
       second |> then_(() => resolve(false)) |> catch(_ => resolve(true));
     })
  |> then_(rejected => {
       let third = dispatch();
       AckProbe.detachOtherScopes("another");
       third |> then_(() => resolve(false)) |> catch(_ => resolve(rejected));
     })
  |> then_(settled =>
       BrowserTestUtils.assertTrue(
         ~label="Synced mutations settle independently of storage and scope callbacks",
         settled && Hashtbl.length(AckProbe.mutationWaiters) == 0
         && StoreRuntimeLifecycle.status(AckProbe.lifecycle).pendingActions == 0,
         ~details="failed to settle or clean up mutation promises",
       )
     );
};

let testBootFailure = () => {
  let lifecycle = StoreRuntimeLifecycle.make(~storeName="boot-errors", ());
  let observesFailure = promise =>
    promise
    |> then_(_ => resolve(false))
    |> catch(error =>
         resolve(
           switch (Js.Exn.anyToExnInternal(error)) {
           | Failure(message) => message == "boot failed"
           | _ => false
           },
         )
       );
  let early = observesFailure(StoreRuntimeLifecycle.whenReady(lifecycle));
  StoreRuntimeLifecycle.trackBoot(lifecycle, reject(Failure("boot failed")))
  |> observesFailure
  |> then_(boot => early |> then_(before => resolve(boot && before)))
  |> then_(both =>
       observesFailure(StoreRuntimeLifecycle.whenIdle(lifecycle))
       |> then_(after =>
            BrowserTestUtils.assertTrue(
              ~label="Boot failure reaches early and late waiters",
              both && after && !StoreRuntimeLifecycle.status(lifecycle).ready
              && Array.length(lifecycle.statusListenersRef.contents) == 0,
              ~details="boot failure was lost or left a subscription",
            )
          )
     );
};

let testPersistenceFailure = () => {
  let lifecycle = StoreRuntimeLifecycle.make(~storeName="persistence-errors", ());
  let failed = StoreRuntimeLifecycle.trackPersistenceOp(lifecycle, () =>
    raise(Failure("quota exceeded"))
  );
  failed
  |> then_(_ => resolve(false))
  |> catch(error =>
       resolve(
         switch (Js.Exn.anyToExnInternal(error)) {
         | Failure(message) => message == "quota exceeded"
         | _ => false
         },
       )
     )
  |> then_(preserved =>
       StoreRuntimeLifecycle.trackPersistenceOp(lifecycle, () => resolve(preserved))
     )
  |> then_(preserved =>
       BrowserTestUtils.assertTrue(
         ~label="Persistence errors preserve their cause and release the queue",
         preserved && StoreRuntimeLifecycle.status(lifecycle).pendingPersistence == 0,
         ~details="lost the original failure or stalled the queue",
       )
     );
};

let testPersistenceOpsRunInOrder = () => {
  let lifecycle = StoreRuntimeLifecycle.make(~storeName="browser-persistence", ());
  let _ = StoreRuntimeLifecycle.trackBoot(lifecycle, resolve());
  let startedRef = ref([||]);
  let appendStarted = label =>
    startedRef := startedRef.contents->Js.Array.concat(~other=[|label|]);
  let firstResolveRef: ref(option(unit => unit)) = ref(None);

  let _first =
    StoreRuntimeLifecycle.trackPersistenceOp(lifecycle, () => {
      appendStarted("first");
      Js.Promise.make((~resolve, ~reject as _) => {
        let resolveFirst = () => {
          let unitValue = ();
          resolve(. unitValue);
        };
        firstResolveRef := Some(resolveFirst);
      });
    });
  let secondResolved = ref(false);
  let second =
    StoreRuntimeLifecycle.trackPersistenceOp(lifecycle, () => {
      appendStarted("second");
      resolve();
    })
    |> then_(_ => {
         secondResolved := true;
         resolve();
       });

  BrowserTestUtils.sleep(20)
  |> then_(_ => {
       let status = StoreRuntimeLifecycle.status(lifecycle);
       BrowserTestUtils.assertTrue(
         ~label="StoreRuntimeLifecycle queues persistence operations",
         Array.length(startedRef.contents) == 1
         && startedRef.contents[0] == "first"
         && status.pendingPersistence == 2
         && !secondResolved.contents,
         ~details="second persistence operation started before the first resolved",
       );
     })
  |> then_(_ => {
       switch (firstResolveRef.contents) {
       | Some(resolveFirst) => resolveFirst()
       | None => ()
       };
       second;
     })
  |> then_(_ =>
       BrowserTestUtils.assertTrue(
         ~label="StoreRuntimeLifecycle drains queued persistence operations",
         Array.length(startedRef.contents) == 2
         && startedRef.contents[0] == "first"
         && startedRef.contents[1] == "second"
         && StoreRuntimeLifecycle.status(lifecycle).idle,
         ~details="queued persistence operations did not drain in order",
       )
     );
};

let testPrunableAckedActionIdsHandleMalformedUuid = () => {
  let records: array(StoreActionLedger.t) = [|
    {
      id: "legacy-action-id",
      scopeKey: "default",
      action: StoreJson.parse("\"noop\""),
      status: "acked",
      enqueuedAt: 1000.0,
      retryCount: 0,
      error: None,
    },
  |];
  let result =
    StoreRuntimeHelpers.getPrunableAckedActionIds(
      ~confirmedTimestamp=2000.0,
      ~records,
    );

  BrowserTestUtils.assertTrue(
    ~label="StoreRuntimeHelpers prunes malformed acked action ids without throwing",
    Array.length(result) == 1 && result[0] == "legacy-action-id",
    ~details="malformed UUIDv7 action ids broke the browser action-ledger pruning path",
  );
};

let testPrunableAckedActionIdsHandleCurrentUuidTimestamp = () => {
  let actionId = "019ebb8d-9185-74d6-a7b7-ed347907b650";
  let records: array(StoreActionLedger.t) = [|
    {
      id: actionId,
      scopeKey: "default",
      action: StoreJson.parse("\"noop\""),
      status: "acked",
      enqueuedAt: 1781263077765.0,
      retryCount: 0,
      error: None,
    },
  |];
  let before =
    StoreRuntimeHelpers.getPrunableAckedActionIds(
      ~confirmedTimestamp=1781263077000.0,
      ~records,
    );
  let after =
    StoreRuntimeHelpers.getPrunableAckedActionIds(
      ~confirmedTimestamp=1781263078000.0,
      ~records,
    );

  BrowserTestUtils.assertTrue(
    ~label="StoreRuntimeHelpers parses current UUIDv7 timestamps for pruning",
    Array.length(before) == 0
    && Array.length(after) == 1
    && after[0] == actionId,
    ~details="current UUIDv7 timestamps collapsed to zero in the browser pruning path",
  );
};

let run = () => {
  let launchOptions = Playwright.makeLaunchOptions(~headless=true, ());
  let browserRef = ref(None);
  let serverRef = ref(None);

  testQueryCacheHydrateUpdatesExistingSignal()
  |> then_(_ => testQueryCacheHydrateUpdatesExistingSignalWithError())
  |> then_(_ => testNoQueryConfigDoesNotRegisterLoadedResultListener())
  |> then_(_ => testLoadedResultListenersAreCacheScoped())
  |> then_(_ => testLoadedResultListenersPreserveQueryKey())
  |> then_(_ => testQueryCacheAllowsSameOriginTransport())
  |> then_(_ => testQueryCacheErrorsUncachedQueryWithoutTransport())
  |> then_(_ => testQueryCacheKeepsHydratedQueryWithoutTransport())
  |> then_(_ => testRealtimeClientKeepsStatesPerUrl())
  |> then_(_ => testSessionHeartbeat())
  |> then_(_ => testSharedOwner())
  |> then_(_ => testHydratedProvidersPreserveOuterToInnerOrder())
  |> then_(_ => testWhenIdleWaitsForPendingActionSettlement())
  |> then_(_ => testPersistenceOpsRunInOrder())
  |> then_(_ => testPersistenceFailure())
  |> then_(_ => testOfflineActionCodec())
  |> then_(_ => testLateLedgerWrite())
  |> then_(_ => testAckSettlement())
  |> then_(_ => testActionIds())
  |> then_(_ => testReopenedBatch())
  |> then_(_ => testAckRouting())
  |> then_(_ => RealtimeEventTest.delivery())
  |> then_(_ => RealtimeEventTest.revisions(testWire))
  |> then_(_ => RealtimeEventTest.eviction())
  |> then_(_ => testPrivateOnline())
  |> then_(_ => testSettlementDisposal())
  |> then_(_ => testBootFailure())
  |> then_(_ => testPrunableAckedActionIdsHandleMalformedUuid())
  |> then_(_ => testPrunableAckedActionIdsHandleCurrentUuidTimestamp())
  |> then_(_ => StoreTestServer.start())
  |> then_(server => {
       serverRef := Some(server);
       Playwright.chromium->Playwright.launch(launchOptions);
     })
  |> then_(browser => {
       browserRef := Some(browser);
       browser
       ->Playwright.newPage
       |> then_(page =>
            testBasicFlow(~page, ~baseUrl="http://127.0.0.1:8090")
            |> then_(_ => {
                 Js.log("Basic flow test passed. Starting hydration conflict test...");
                 resolve();
               })
            |> then_(_ => browser->Playwright.newPage)
            |> then_(page2 =>
                 testHydrationConflict(~page=page2)
               )
            |> then_(_ => {
                 Js.log("Hydration conflict test passed. Starting cross-tab broadcast test...");
                 resolve();
               })
            |> then_(_ => testCrossTabBroadcast(~browser))
            |> then_(_ => testOptionalQueryHooksPreserveHookOrder(~browser))
            |> then_(_ => testUseMutationResultBrowserState(~browser))
            |> then_(_ => PolicyTest.run(browser))
            |> then_(_ => PolicyTest.owner(browser))
            |> then_(_ => browser->Playwright.close)
          )
     })
  |> then_(result =>
       cleanup(~browser=browserRef.contents, ~server=serverRef.contents)
       |> then_(_ => resolve(result))
     )
  |> catch(error =>
       cleanup(~browser=browserRef.contents, ~server=serverRef.contents)
       |> then_(_ => BrowserTestUtils.rejectPromiseError(error))
     );
};

let () =
  run()
  |> then_(_ => {
        Js.log("Store browser tests passed!");
        BrowserTestUtils.exitProcess(0);
       resolve();
      })
  |> catch(error => {
        Js.log2("Store browser tests failed:", error);
        BrowserTestUtils.exitProcess(1);
       resolve();
      })
  |> ignore;
