/* Who may see which chat. A page from [Playwright.newPage] has cookies of its
   own, so it is the browser of another person. Tabs of one browser share a
   context. */
module P = Js.Promise;
let (let*) = (promise, f) => P.then_(f, promise);

[@mel.send] external url: Playwright.page => string = "url";
[@mel.send] external waitForLoadState: (Playwright.page, string) => P.t(unit) = "waitForLoadState";
[@mel.send] external inputValue: (Playwright.page, string) => P.t(string) = "inputValue";
[@mel.send] external goBack: Playwright.page => P.t(Js.Nullable.t('a)) = "goBack";
[@mel.send] external goForward: Playwright.page => P.t(Js.Nullable.t('a)) = "goForward";

/* Where a tab is in its history, and how many entries that has. */
module History = {
  type entry;
  [@mel.scope "navigation"] external current: entry = "currentEntry";
  [@mel.scope "navigation"] external entries: unit => array(entry) = "entries";
  [@mel.get] external index: entry => int = "index";
  let place = page =>
    Playwright.evaluate(page, () => (index(current), Array.length(entries())));
};
[@mel.send]
external getAttribute: (Playwright.page, string, string) => P.t(Js.Nullable.t(string)) =
  "getAttribute";

/* What somebody without a chat does. */
let startChat = (page, ~baseUrl) => {
  let* _ = Playwright.goto(page, baseUrl ++ "/");
  let* () = Playwright.click(page, "#start-chatting");
  let* _ = Playwright.waitForSelector(page, "#thread-list");
  waitForLoadState(page, "load");
};

/* Sends a message in a chat that was just opened. Opening it empties the input,
   which can hit a fast writer, so this writes until the message is there. */
let rec write = (~attempts=5, page, words) => {
  let* () = Playwright.fill(page, "#prompt-input", words);
  let* () = Playwright.click(page, "#send-button");
  let* sent =
    Playwright.waitForSelectorWithTimeout(
      page, "#message-list:has-text(\"" ++ words ++ "\")", ~timeout=2000,
    )
    |> P.then_(_ => P.resolve(true))
    |> P.catch(_ => P.resolve(false));
  if (sent) {
    P.resolve();
  } else if (attempts == 1) {
    P.reject(Failure("The message is not in the chat: " ++ words));
  } else {
    write(~attempts=attempts - 1, page, words);
  };
};

/* Tabs that share their cookies. */
let inOneBrowser = (browser, scenario) => {
  let* context = Playwright.newContext(browser);
  let* result = scenario(context);
  let* () = Playwright.closeContext(context);
  P.resolve(result);
};

type cookie = {
  name: string,
  value: string,
  httpOnly: bool,
};
[@mel.send] external cookies: Playwright.browserContext => P.t(array(cookie)) = "cookies";

/* Requests with the cookies of a browser, but without a page. */
module Api = {
  type t;
  type answer;
  [@mel.get] external of_context: Playwright.browserContext => t = "request";
  [@mel.send]
  external send:
    (t, string, {. "method": string, "maxRedirects": int, "headers": Js.Dict.t(string)}) => P.t(answer) =
    "fetch";
  [@mel.send] external status: answer => int = "status";

  let ask = (~verb="GET", ~headers=[], context, address) => {
    let* answer =
      send(
        of_context(context), address,
        {"method": verb, "maxRedirects": 0, "headers": Js.Dict.fromList(headers)},
      );
    P.resolve(status(answer));
  };
};

[@mel.module "node:child_process"]
external execFile: (string, array(string), {. "encoding": string, "stdio": string}) => string =
  "execFileSync";

/* The rows of a query, or why PostgreSQL refused it. */
let sql = query =>
  switch (
    execFile(
      "psql",
      [|LlmChatTestServer.dbUrl, "-XqAt", "-v", "ON_ERROR_STOP=1", "-c", query|],
      {"encoding": "utf8", "stdio": "pipe"},
    )
  ) {
  | rows => Ok(Js.String.trim(rows))
  | exception (Js.Exn.Error(error)) =>
    Error(Option.value(Js.Exn.message(error), ~default="unknown"))
  };
let rows = query =>
  switch (sql(query)) {
  | Ok(rows) => rows
  | Error(reason) => failwith(reason)
  };
let chats = () => int_of_string(rows("SELECT count(*) FROM threads"));
let guests = () => int_of_string(rows("SELECT count(*) FROM resync_guest"));
let ownerOf = id => rows("SELECT owner_key FROM threads WHERE id = '" ++ id ++ "'");

let check = (~details="", label, condition) =>
  BrowserTestUtils.assertTrue(~label, condition, ~details);
let includes = (text, words) => Js.String.includes(~search=words, text);
let times = (text, words) => Array.length(Js.String.split(~sep=words, text)) - 1;
let shows = (page, selector, words) => {
  let* _ = Playwright.waitForSelector(page, selector ++ ":has-text(\"" ++ words ++ "\")");
  P.resolve();
};
let idOf = page => Js.String.slice(~start=(-36), url(page));
/* The chat at the top of the list. */
let topOfList = page => {
  let* id = getAttribute(page, ".thread-item", "id");
  P.resolve(Js.String.slice(~start=(-36), Option.get(Js.Nullable.toOption(id))));
};

/* Speaks to the realtime endpoint as whoever has the cookies. */
module Wire = {
  type t;
  [@mel.new] external connect: (string, {. "headers": Js.Dict.t(string)}) => t = "WebSocket";
  [@mel.send] external on: (t, string, {. "data": string} => unit) => unit = "addEventListener";
  [@mel.send] external send: (t, string) => unit = "send";
  [@mel.send] external close: t => unit = "close";

  let frame = fields => Option.get(Js.Json.stringifyAny(fields));
  let select = channel =>
    frame({"type": "select", "subscription": "thread:" ++ channel, "updatedAt": 0});
  let mutation = (kind, payload) =>
    frame({
      "type": "mutation",
      "actionId": UUID.make(),
      "action": {"kind": kind, "payload": payload},
    });

  /* What the server sent by a moment after it had answered every frame. */
  let talk = (~baseUrl, context, frames) => {
    let* all = cookies(context);
    let cookie =
      Js.Array.join(~sep="; ", Js.Array.map(~f=(c: cookie) => c.name ++ "=" ++ c.value, all));
    let headers = Js.Dict.fromList([("Origin", baseUrl)]);
    if (cookie != "") {
      Js.Dict.set(headers, "Cookie", cookie);
    };
    let address = Js.String.replace(~search="http", ~replacement="ws", baseUrl) ++ "/_events";
    let heard = ref("");
    let* socket =
      P.make((~resolve, ~reject) => {
        let socket = connect(address, {"headers": headers});
        on(socket, "error", _ => reject(. Failure("the socket did not open")));
        on(socket, "open", _ => {
          Js.Array.forEach(~f=text => send(socket, text), frames);
          send(socket, frame({"type": "ping"}));
        });
        on(socket, "message", event => {
          heard := heard^ ++ event##data;
          if (includes(event##data, "\"pong\"")) {
            resolve(. socket);
          };
        });
      });
    let* () = BrowserTestUtils.sleep(300);
    close(socket);
    P.resolve(heard^);
  };
};

/* Stands between a page and the realtime endpoint. */
module Line = {
  type t;
  [@mel.send]
  external intercept: (Playwright.page, Js.Re.t, t => unit) => P.t(unit) = "routeWebSocket";
  [@mel.send] external connectToServer: t => t = "connectToServer";
  [@mel.send] external onMessage: (t, string => unit) => unit = "onMessage";
  [@mel.send] external send: (t, string) => unit = "send";
  [@mel.send] external close: t => P.t(unit) = "close";

  type control = {
    mutable up: bool,
    /* The frames that the page has sent. */
    mutable said: list(string),
    /* Frames of the page with these words go no further. */
    mutable holds: option(string),
    mutable held: int,
    mutable line: option(t),
    /* The frames that the server has sent over this line. */
    mutable heard: ref(list(string)),
    /* Gets what the server says in place of the page, one message at a time. */
    mutable receives: option((t, string) => unit),
  };

  /* The server can put several messages into one frame. */
  let messages = text => {
    let batch =
      Option.bind(Js.Json.decodeObject(Js.Json.parseExn(text)), fields =>
        Option.bind(Js.Dict.get(fields, "messages"), Js.Json.decodeArray)
      );
    switch (batch) {
    | Some(messages) => messages->Js.Array.map(~f=message => Js.Json.stringify(message))
    | None => [|text|]
    };
  };
  let tap = page => {
    let control = {
      up: true,
      said: [],
      holds: None,
      held: 0,
      line: None,
      heard: ref([]),
      receives: None,
    };
    let* () =
      intercept(page, Js.Re.fromString("/_events$"), line =>
        if (control.up) {
          let server = connectToServer(line);
          /* Its own frames only. A line that is closing may still get some. */
          let heard = ref([]);
          control.line = Some(line);
          control.heard = heard;
          onMessage(line, text => {
            control.said = [text, ...control.said];
            switch (control.holds) {
            | Some(words) when includes(text, words) => control.held = control.held + 1
            | _ => send(server, text)
            };
          });
          onMessage(server, text => {
            heard := [text, ...heard^];
            switch (control.receives) {
            | None => send(line, text)
            | Some(receive) =>
              messages(text)->Js.Array.forEach(~f=message => receive(line, message))
            };
          });
        } else {
          ignore(close(line));
        }
      );
    P.resolve(control);
  };
  let cut = control => {
    control.up = false;
    switch (control.line) {
    | Some(line) => close(line)
    | None => P.resolve()
    };
  };
};

/* What the page has sent with all of these words. */
let sent = (line: Line.control, words) =>
  List.filter(text => List.for_all(includes(text), words), line.said);

/* Whether the server has answered one of them. An answer names its action. */
let isAnswered = (line: Line.control, words) => {
  let actionId = text =>
    Option.bind(Js.Json.decodeObject(Js.Json.parseExn(text)), fields =>
      Option.bind(Js.Dict.get(fields, "actionId"), Js.Json.decodeString)
    );
  sent(line, words)
  |> List.filter_map(actionId)
  |> List.exists(id => List.exists(text => includes(text, id), line.heard^));
};

/* Keeps back what the server says, until it is delivered. */
let delay = (line: Line.control, isLate) => {
  let late = ref([||]);
  line.receives =
    Some(
      (socket, message) => {
        let deliver = () => Line.send(socket, message);
        if (isLate(message)) {
          late := (late^)->Js.Array.concat(~other=[|deliver|]);
        } else {
          deliver();
        };
      },
    );
  late;
};
let deliver = (line: Line.control, late) => {
  line.receives = None;
  (late^)->Js.Array.forEach(~f=deliver => deliver());
};

/* Storage that is slow. While this holds the store of the page's actions, the
   page cannot save what becomes of one. */
module SlowStorage = {
  type window;
  external window: window = "window";
  [@mel.set] external setHeld: (window, bool) => unit = "actionsHeld";
  [@mel.get] external isHeld: window => bool = "actionsHeld";
  /* Runs in the page, so the callback can use bindings, but nothing else from
     this file. */
  [@mel.send]
  external runInPage: (Playwright.page, unit => P.t(unit)) => P.t(unit) = "evaluate";

  let hold = page =>
    runInPage(page, () =>
      P.make((~resolve, ~reject as _) => {
        let opening = IndexedDB.openRaw("llm-chat", 2);
        IndexedDB.setOnsuccess(
          opening,
          () => {
            let actions =
              IndexedDB.resultAsDatabase(opening)
              ->IndexedDB.transaction([|"actions"|], "readwrite")
              ->IndexedDB.objectStore("actions");
            setHeld(window, true);
            /* A transaction ends when it has nothing left to do. */
            let rec wait = () => {
              let request = IndexedDB.getRaw(actions, "none");
              IndexedDB.setOnsuccess(request, () =>
                if (isHeld(window)) {
                  let held = ();
                  resolve(. held);
                  wait();
                }
              );
            };
            wait();
          },
        );
      })
    );
  let release = page => Playwright.evaluate(page, () => setHeld(window, false));
};

/* Waits as long as Playwright does, 30 seconds. */
let rec eventually = (~attempts=300, label, condition) =>
  if (condition() || attempts == 0) {
    check(label, condition());
  } else {
    let* () = BrowserTestUtils.sleep(100);
    eventually(~attempts=attempts - 1, label, condition);
  };

let secret = "a secret of one browser";

/* A guest whose chat has a message and its answer. */
let withSecret = (browser, ~baseUrl) => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let* () = startChat(page, ~baseUrl);
  let* () = Playwright.fill(page, "#prompt-input", secret);
  let* () = Playwright.click(page, "#send-button");
  let* () = shows(page, "#message-list", "Mock assistant saw " ++ secret ++ " while streaming");
  P.resolve((context, page, idOf(page)));
};

let lookingAround = (~browser, ~baseUrl) => {
  let (chatsBefore, guestsBefore) = (chats(), guests());
  let untouched = () => chats() == chatsBefore && guests() == guestsBefore;
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let* _ = Playwright.goto(page, baseUrl ++ "/");
  let* () = shows(page, "#start-page", "Start chatting");
  let* brought = cookies(context);
  let* () = check("A visit makes no chat, no guest and no cookie", brought == [||] && untouched());
  let* bare = Api.ask(~verb="POST", context, baseUrl ++ "/start");
  let* foreign =
    Api.ask(~verb="POST", ~headers=[("Origin", "http://other.example")], context, baseUrl ++ "/start");
  let* () = check("Another site cannot start a chat", bare == 400 && foreign == 400 && untouched());
  let* () = startChat(page, ~baseUrl);
  let* brought = cookies(context);
  check(
    "The button makes one chat and one guest",
    switch (brought) {
    | [|{name: "llm-chat.session.guest", httpOnly: true, _}|] =>
      chats() == chatsBefore + 1 && guests() == guestsBefore + 1
    | _ => false
    },
  );
};

let separateBrowsers = (~browser, ~baseUrl) => {
  let* (first, _, id) = withSecret(browser, ~baseUrl);
  let* second = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(second);
  let* () = startChat(page, ~baseUrl);
  let* stranger = Playwright.newContext(browser);

  let address = baseUrl ++ "/" ++ id;
  let* own = Api.ask(first, address);
  let* others = Api.ask(second, address);
  let* nobodys = Api.ask(stranger, address);
  let* () = check("A chat opens for its own guest only", own == 200 && others == 404 && nobodys == 404);
  let* pretender = Api.ask(~headers=[("X-Resync-Visitor", ownerOf(id))], stranger, address);
  let* () = check("No header makes a stranger that guest", pretender == 404);
  let share = who =>
    Api.ask(~verb="POST", ~headers=[("Origin", baseUrl)], who, baseUrl ++ "/share/" ++ id);
  let* others = share(second);
  let* nobodys = share(stranger);
  let* () = check("Nobody else can share it", others == 404 && nobodys == 401);

  let channel = owner => Js.String.slice(~start=0, ~end_=26, owner) ++ "_" ++ id;
  let listen = Wire.select(channel(ownerOf(id)));
  let write = () => Wire.mutation("send_prompt", {"thread_id": id, "prompt": "an intruder"});
  let* heard = Wire.talk(~baseUrl, first, [|listen|]);
  let* () = check("The guest's own socket gets the chat", includes(heard, secret), ~details=heard);
  let* heard =
    Wire.talk(~baseUrl, second, [|listen, write(), Wire.mutation("delete_thread", {"thread_id": id})|]);
  let* () =
    check(
      "Another guest's can neither read, write nor delete it",
      !includes(heard, "snapshot") && times(heard, "\"status\":\"error\"") == 2,
      ~details=heard,
    );
  let* heard = Wire.talk(~baseUrl, second, [|Wire.select(channel(ownerOf(idOf(page))))|]);
  let* () =
    check(
      "and gets nothing of it under a channel name of its own",
      includes(heard, "snapshot") && !includes(heard, secret),
      ~details=heard,
    );
  let started = chats();
  let create = Wire.mutation("create_new_thread", {"id": UUID.make(), "title": "x"});
  let* heard = Wire.talk(~baseUrl, stranger, [|listen, Wire.select(id), write(), create|]);
  let* () =
    check(
      "A stranger's can neither read nor write",
      !includes(heard, "snapshot") && times(heard, "Start a chat first") == 2 && chats() == started,
      ~details=heard,
    );
  check(
    "The chat is as it was",
    rows("SELECT count(*) FROM messages WHERE thread_id = '" ++ id ++ "'") == "2"
    && rows("SELECT count(*) FROM messages WHERE content = 'an intruder'") == "0",
  );
};

/* Requests of a page that wait until they are let through. */
module Request = {
  type t;
  [@mel.send] external hold: (Playwright.page, string, t => unit) => P.t(unit) = "route";
  [@mel.send] external continue: t => P.t(unit) = "continue";
};

let sharing = (~browser, ~baseUrl) => {
  let* (context, page, id) = withSecret(browser, ~baseUrl);
  let owner = ownerOf(id);
  let* () = Playwright.click(page, ".share-snapshot button");
  let asked = ref(None);
  let* () = Request.hold(page, "**/share/*", request => asked := Some(request));
  let* () = Playwright.click(page, ".share-snapshot button:has-text(\"Create link\")");
  let* () = shows(page, ".share-snapshot", {js|Creating link…|js});
  let* () =
    eventually("The page says that the link is being created", () => Option.is_some(asked^));
  let* () = Request.continue(Option.get(asked^));
  let field = "input[aria-label=\"Snapshot link\"]";
  let* _ = Playwright.waitForSelector(page, field);
  let* link = inputValue(page, field);

  let known = guests();
  let* stranger = Playwright.newContext(browser);
  let* reader = Playwright.newPageInContext(stranger);
  let* _ = Playwright.goto(reader, link);
  let* () = shows(reader, "#snapshot-messages", secret);
  let* brought = cookies(stranger);
  let* () = check("A shared chat opens for a stranger, who stays one", brought == [||] && guests() == known);
  let foreign = (who, address) =>
    Api.ask(~verb="POST", ~headers=[("Origin", "http://other.example")], who, address);
  let* shared = foreign(context, baseUrl ++ "/share/" ++ id);
  let* forked = foreign(stranger, link ++ "/fork");
  let* () =
    check("Another site can neither share nor fork it", shared == 400 && forked == 400 && guests() == known);
  let* gone =
    Api.ask(
      ~verb="POST", ~headers=[("Origin", baseUrl)], stranger,
      baseUrl ++ "/shared/" ++ String.make(43, 'a') ++ "/fork",
    );
  let* () = check("A link that is gone makes nobody a guest", gone == 404 && guests() == known);
  let* () = Playwright.click(reader, "button:has-text(\"Fork conversation\")");
  let* _ = Playwright.waitForSelector(reader, "#thread-list");
  let* () = shows(reader, "#message-list", secret);
  let copy = idOf(reader);
  let* () =
    check("Forking it makes a guest with a chat of their own",
      copy != id && ownerOf(copy) != owner && guests() == known + 1);

  /* The last chat of a browser. The socket closes with it. */
  let* () = Playwright.click(page, "#delete-thread-" ++ id);
  let* () = shows(page, "#start-page", "Start chatting");
  let* () = eventually("Deleting the last chat reaches the server", () => ownerOf(id) == "");
  let* _ = Playwright.goto(page, baseUrl ++ "/");
  let* () = shows(page, "#start-page", "Start chatting");
  let* () = check("and leads back to the start page", true);
  let* gone = Api.ask(stranger, link);
  let* kept = Api.ask(stranger, baseUrl ++ "/" ++ copy);
  check("Then the link is gone, and the fork stays", gone == 404 && kept == 200);
};

/* The chat that a page shows, once it has come over this line. */
let opened = (page, line: Line.control) => {
  let id = idOf(page);
  let snapshot = Js.Re.fromString("\"snapshot\",\"channel\":\"[0-9a-f_]*" ++ id);
  let* () =
    eventually("The page has its chat from the server", () =>
      List.exists(text => Js.Re.test(~str=text, snapshot), line.heard^)
    );
  P.resolve(id);
};
let listed = (page, id) => {
  let* found = Playwright.locator(page, "#thread-item-" ++ id)->Playwright.allTextContents;
  P.resolve(Array.length(found) == 1);
};

let isOpen = (page, label, id) => {
  let* _ = Playwright.waitForSelector(page, "#thread-item-" ++ id ++ ".thread-item--active");
  eventually(label, () => idOf(page) == id);
};
let newChat = page => {
  let before = idOf(page);
  let* () = Playwright.click(page, "#new-thread-button");
  let* () = eventually("Another chat starts", () => idOf(page) != before);
  P.resolve(idOf(page));
};

/* What becomes of a page whose only chat goes. */
let lastChat = (~browser, ~baseUrl) => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let* line = Line.tap(page);
  let start = () => {
    let* () = startChat(page, ~baseUrl);
    opened(page, line);
  };
  let before = baseUrl ++ "/readyz";
  let* _ = Playwright.goto(page, before);

  let* id = start();
  line.holds = Some("delete_thread");
  let* () = Playwright.click(page, "#delete-thread-" ++ id);
  let* () = eventually("The deletion is held back", () => line.held > 0);
  let* there = listed(page, id);
  let* () =
    check("A deletion that the server has not got leaves the chat there",
      there && idOf(page) == id && ownerOf(id) != "");
  line.holds = None;
  let* () = shows(page, "#start-page", "Start chatting");
  let* () = check("It is sent again, and then the start page comes", ownerOf(id) == "");
  let* _ = goBack(page);
  let* _ = goBack(page);
  let* () = check("Going back leads past a chat that is gone", url(page) == before, ~details=url(page));

  let* id = start();
  let* () = Line.cut(line);
  let* () = shows(page, "#connection-banner", {js|Connection lost — reconnecting…|js});
  let* () = check("The page says that it has lost the connection", true);
  let _ = rows("DELETE FROM threads WHERE id = '" ++ id ++ "'");
  let* there = listed(page, id);
  let* () = check("A page without a connection does not see its chat go", there);
  line.up = true;
  let* () = shows(page, "#start-page", "Start chatting");
  let* () =
    check("A tab that finds its chat gone when it reconnects shows the start page", true);

  /* Now with an earlier chat in the history of the tab, which is gone as well. */
  let* _ = Playwright.goto(page, before);
  let* first = start();
  let* second = newChat(page);
  let* _ = opened(page, line);
  let* () =
    eventually("The second chat is saved", () =>
      isAnswered(line, ["create_new_thread", second])
    );
  let* () = Line.cut(line);
  let _ = rows("DELETE FROM threads WHERE id IN ('" ++ first ++ "', '" ++ second ++ "')");
  line.up = true;
  let* () = shows(page, "#start-page", "Start chatting");
  let rec goBackTo = (~steps, address) =>
    if (url(page) == address || steps == 0) {
      P.resolve();
    } else {
      let* _ = goBack(page);
      let* () =
        eventually("Going back leads to no chat that is gone", () =>
          url(page) == address || url(page) == baseUrl ++ "/"
        );
      goBackTo(~steps=steps - 1, address);
    };
  let* () = goBackTo(~steps=6, before);
  check("and past all of them", url(page) == before, ~details=url(page));
};

/* What a guest does without a connection, or just before they open another
   chat, reaches the server from there. */
let unsent = (~browser, ~baseUrl) => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let* line = Line.tap(page);
  let openChat = id => {
    let* () = Playwright.click(page, "#thread-item-" ++ id);
    eventually("An earlier chat is open", () => idOf(page) == id);
  };
  let remove = id => {
    let held = line.held;
    line.holds = Some("delete_thread");
    let* () = Playwright.click(page, "#delete-thread-" ++ id);
    eventually("Its deletion is held back", () => line.held > held);
  };
  let left = id => {
    let* _ =
      Playwright.waitForSelectorWithOptions(page, "#thread-item-" ++ id, {"state": "detached"});
    P.resolve();
  };
  let* () = startChat(page, ~baseUrl);
  let* first = opened(page, line);

  let* () = Line.cut(line);
  let* written = newChat(page);
  let words = "written without a connection";
  let* () = write(page, words);
  let* () =
    shows(page, "#connection-banner:has-text(\"message(s) queued\")", {js|You're offline —|js});
  let* () = check("The page says that messages wait for a connection", true);
  let* () = openChat(first);
  let* () = check("The server knows nothing of it yet", ownerOf(written) == "");
  line.up = true;
  let said =
    "SELECT string_agg(content, ' | ' ORDER BY created_at) FROM messages WHERE thread_id = '"
    ++ written
    ++ "'";
  let* () =
    eventually("What was written without a connection is sent from another chat", () =>
      rows(said) == words ++ " | Mock assistant saw " ++ words ++ " while streaming"
    );
  let* there = listed(page, written);
  let* () = check("and the new chat is in the list", there && idOf(page) == first);

  let* third = newChat(page);
  let* _ = opened(page, line);
  let* () = remove(first);
  let* () = openChat(written);
  line.holds = None;
  let* () =
    eventually("A deletion is sent from the chat that is opened next", () => ownerOf(first) == "");
  let* () = left(first);

  let* () = Playwright.click(page, "#delete-thread-" ++ third);
  let* () = eventually("One chat is left", () => ownerOf(third) == "");
  let* () = remove(written);
  let* fresh = newChat(page);
  line.holds = None;
  let* () =
    eventually("The only chat can be replaced before the server has deleted it", () =>
      ownerOf(written) == "" && ownerOf(fresh) != ""
    );
  left(written);
};

/* A chat can go while its page has no connection, for example when it expires
   in a tab that sleeps. The page leaves it then, and gives back what was written
   there. */
let goneWhileAway = (~browser, ~baseUrl) => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let* line = Line.tap(page);
  let savedChat = () => {
    let* _ = newChat(page);
    let* id = opened(page, line);
    let* () =
      eventually("The new chat is saved", () => isAnswered(line, ["create_new_thread", id]));
    P.resolve(id);
  };
  let losesChat = (~meanwhile=() => P.resolve(), id) => {
    let* () = Line.cut(line);
    let* () = meanwhile();
    let _ = rows("DELETE FROM threads WHERE id = '" ++ id ++ "'");
    line.up = true;
    P.resolve();
  };
  let isOpen = isOpen(page);
  let givesBack = words => {
    let* () = shows(page, "#unsent-messages", words);
    let* () = Playwright.click(page, "#unsent-messages button");
    let* _ =
      Playwright.waitForSelectorWithOptions(page, "#unsent-messages", {"state": "detached"});
    P.resolve();
  };
  let* () = startChat(page, ~baseUrl);
  let* first = opened(page, line);

  let* gone = savedChat();
  let* () = losesChat(gone);
  let* () = isOpen("A tab that finds its chat gone opens the latest one", first);

  let words = "for a chat that is gone";
  let* gone = savedChat();
  let* () = losesChat(~meanwhile=() => write(page, words), gone);
  let* () = givesBack(words);
  let* () = isOpen("A message that could not be sent is given back", first);

  let words = "not finished yet";
  let* gone = savedChat();
  let* () = losesChat(~meanwhile=() => Playwright.fill(page, "#prompt-input", words), gone);
  let* () = givesBack(words);
  let* () = isOpen("and so is one that was still being written", first);

  /* Another error does not say whether the chat is there. */
  let refusal = "No active thread";
  let* gone = savedChat();
  let refusals = ref(0);
  line.receives =
    Some(
      (socket, message) => {
        let isRefused = includes(message, refusal);
        if (isRefused) {
          incr(refusals);
        };
        Line.send(
          socket,
          isRefused && refusals^ == 1
            ? Js.String.replace(~search=refusal, ~replacement="Mutation failed", message)
            : message,
        );
      },
    );
  let* () = losesChat(gone);
  let* () = isOpen("After an answer that does not say it, the page asks again", first);
  line.receives = None;
  let* () = check("and leaves only then", refusals^ == 2, ~details=string_of_int(refusals^));

  let* latest = savedChat();
  let* gone = savedChat();
  let held = line.held;
  line.holds = Some("select_thread");
  let* () = losesChat(gone);
  let* () = eventually("The page asks for its chat", () => line.held > held);
  let* () = Playwright.click(page, "#thread-item-" ++ first);
  let* () = isOpen("Another chat is opened meanwhile", first);
  line.holds = None;
  let* () =
    eventually("The answer comes after that", () =>
      List.exists(text => includes(text, refusal), line.heard^)
    );
  let words = "written where it was opened";
  let* () = write(page, words);
  let* () = shows(page, "#message-list", "Mock assistant saw " ++ words ++ " while streaming");
  let* () =
    check("and whoever has opened it stays there",
      rows("SELECT thread_id FROM messages WHERE role = 'user' AND content = '" ++ words ++ "'")
      == first
      && ownerOf(latest) != "");

  /* The answers are there, but the browser has not saved them yet. */
  let* gone = savedChat();
  let late = delay(line, message => includes(message, refusal));
  let* () = losesChat(gone);
  let* () = eventually("The answer about the chat is on its way", () => Array.length(late^) > 0);
  let words = "for a chat that is being left";
  let* () = write(page, words);
  let* () =
    eventually("and so is the one about a message in it", () =>
      isAnswered(line, ["send_prompt", words])
    );
  let* () = SlowStorage.hold(page);
  deliver(line, late);
  let* () = Playwright.evaluate(page, () => ());
  let* () = Playwright.click(page, "#thread-item-" ++ latest);
  let* () = isOpen("Another chat is opened before they are saved", latest);
  let* () = SlowStorage.release(page);
  let* () = givesBack(words);
  let* () = isOpen("The message is given back, and that chat stays open", latest);

  /* A new chat is missing from the list as well, until the server tells of it. */
  let isPatch = (message, kind) =>
    Js.Array.every(~f=includes(message), [|"\"patch\"", "\"threads\"", kind|]);
  let asks = id => List.length(sent(line, ["select_thread", id]));
  /* A new chat that the server does not tell of. The page keeps its own version in
     the list until something else in there changes. Then the chat is missing. */
  let untoldChat = (~known, label) => {
    let* id = savedChat();
    let _ = rows("UPDATE threads SET title = 'Changed' WHERE id = '" ++ known ++ "'");
    let* () = eventually(label, () => isAnswered(line, ["select_thread", id]));
    P.resolve(id);
  };
  let unlisted = id => {
    let* _ =
      Playwright.waitForSelectorWithOptions(page, "#thread-item-" ++ id, {"state": "detached"});
    P.resolve();
  };
  /* While one is missing, the page asks for it again and again. That has to end
     when another chat is opened, because asking for a chat opens it. The other one
     comes with a list that has both. */
  let _never = delay(line, isPatch(_, "\"INSERT\""));
  let leavesMissing = (label, id, leave) => {
    let* there = listed(page, id);
    let* () = check("It is missing from the list", !there);
    let* () = leave();
    let* () = isOpen(label, latest);
    /* Until now the page may have asked. After the n-th time it would ask again in
       2^n seconds. */
    let before = asks(id);
    let* () = BrowserTestUtils.sleep(1000 * (1 lsl before) + 1000);
    let* () = check("and that one stays open", asks(id) == before && idOf(page) == latest);
    let* _ = Playwright.waitForSelector(page, "#thread-item-" ++ id);
    P.resolve();
  };
  let* passing = untoldChat(~known=latest, "The page asks for a new chat");
  let* () =
    leavesMissing("Going back from it opens the chat before", passing, () => {
      let* _ = goBack(page);
      P.resolve();
    });
  let* _ = goForward(page);
  let* () = isOpen("It is listed by now, and going forward opens it", passing);

  let* other = untoldChat(~known=latest, "The page asks for another new chat");
  let* () =
    leavesMissing("Another chat is opened before it asks again", other, () =>
      Playwright.click(page, "#thread-item-" ++ latest)
    );
  let* _ = goBack(page);
  let* () = isOpen("The new chat has kept its place in the history", other);

  /* Here the new chat is the only one that is left. */
  let late = delay(line, isPatch(_, "\"INSERT\""));
  let* fresh =
    untoldChat(~known=latest, "The page asks for a chat that is missing from the list");
  let _ =
    rows(
      "DELETE FROM threads WHERE id IN ('"
      ++ String.concat("', '", [first, latest, passing, other])
      ++ "')",
    );
  let* () = unlisted(first);
  let* () = unlisted(latest);
  let* () = unlisted(passing);
  let* () = unlisted(other);
  deliver(line, late);
  let* () = isOpen("A new chat is not taken for one that is gone", fresh);
  let before = asks(fresh);
  let* () = BrowserTestUtils.sleep(3000);
  let* () = check("and the page asks for it no more", asks(fresh) == before);

  let _never =
    delay(line, message => isPatch(message, "") && !includes(message, fresh));
  let* gone = untoldChat(~known=fresh, "The page asks for the next one too");
  let _ = rows("DELETE FROM threads WHERE id = '" ++ gone ++ "'");
  let* () = isOpen("It goes on asking, and leaves a chat that goes before it was listed", fresh);

  /* Now the last chat that is left goes, and it was never listed either. */
  let _never = delay(line, isPatch(_, "\"INSERT\""));
  let* last = untoldChat(~known=fresh, "The page asks for the last new chat");
  let _ = rows("DELETE FROM threads WHERE id = '" ++ fresh ++ "'");
  let* () = unlisted(fresh);
  let* (before, _) = History.place(page);
  let _ = rows("DELETE FROM threads WHERE id = '" ++ last ++ "'");
  let* () = shows(page, "#start-page", "Start chatting");
  let* (after, _) = History.place(page);
  let* () =
    check("The start page takes its place in the history", after == before,
      ~details=string_of_int(after - before));
  line.receives = None;
  P.resolve();
};

/* Somebody goes back and forward between chats. */
let goingBack = (~browser, ~baseUrl) => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let* line = Line.tap(page);
  let openChat = id => Playwright.click(page, "#thread-item-" ++ id);
  let savedChat = () => {
    let* id = newChat(page);
    let* _ = opened(page, line);
    let* () =
      eventually("The new chat is saved", () => isAnswered(line, ["create_new_thread", id]));
    P.resolve(id);
  };
  let* () = startChat(page, ~baseUrl);
  let* first = opened(page, line);
  let* (start, length) = History.place(page);
  /* Which chat is open, how many steps after the first one that is in the history,
     and how many steps there are. An entry too many shows in the next step at the
     latest. */
  let isAt = (label, id, step, steps) => {
    let* () = isOpen(page, label, id);
    let* (index, entries) = History.place(page);
    let words = (step, steps) => string_of_int(step) ++ " of " ++ string_of_int(steps);
    let found = words(index - start, entries - length);
    check("That is step " ++ words(step, steps), found == words(step, steps), ~details=found);
  };
  let* second = savedChat();
  let* () = isAt("A new chat adds an entry to the history", second, 1, 1);
  let* () = openChat(first);
  let* () = isAt("and so does one that is opened from the list", first, 2, 2);
  let* () = openChat(first);
  let* () = isAt("but not the one that is open already", first, 2, 2);

  let* _ = goBack(page);
  let* () = isAt("Going back opens the chat before", second, 1, 2);
  let* _ = goForward(page);
  let* () = isAt("Going forward opens the next one", first, 2, 2);
  let* _ = goBack(page);
  let* () = isAt("and going back again the other one", second, 1, 2);
  let words = "written after going back";
  let* () = write(page, words);
  let* () =
    eventually("A message goes to the chat that is open then", () =>
      rows(
        "SELECT DISTINCT thread_id FROM messages WHERE role = 'user' AND content = '"
        ++ words
        ++ "'",
      )
      == second
    );
  let* _ = goBack(page);
  let* () = isAt("The first entry is there as well", first, 0, 2);
  let* () = openChat(second);
  let* () = isAt("and another chat can be opened from it", second, 1, 1);

  let* () = Playwright.click(page, "#delete-thread-" ++ second);
  let* () = isAt("A chat that is deleted leaves its entry to the next one", first, 1, 1);
  let* third = savedChat();
  let* () = isAt("A new chat comes after that", third, 2, 2);
  let* () = Playwright.click(page, "#delete-thread-" ++ first);
  let* _ =
    Playwright.waitForSelectorWithOptions(page, "#thread-item-" ++ first, {"state": "detached"});
  let asks = () => List.length(sent(line, ["select_thread", first]));
  let before = asks();
  let* _ = goBack(page);
  let* () =
    isAt("Going back to a chat that is gone leaves the open one there", third, 1, 2);
  let* () = BrowserTestUtils.sleep(500);
  let* () = isAt("and it stays there", third, 1, 2);
  check("The page does not ask for the one that is gone", asks() == before);
};

let signingOut = (~browser, ~baseUrl) => {
  let* (context, page, id) = withSecret(browser, ~baseUrl);
  let* left =
    Api.ask(~verb="POST", ~headers=[("Origin", baseUrl)], context, baseUrl ++ "/auth/sign-out");
  let* gone = Api.ask(context, baseUrl ++ "/" ++ id);
  let* _ = Playwright.goto(page, baseUrl ++ "/");
  let* () = shows(page, "#start-page", "Start chatting");
  check("After a sign-out this browser has no chats", left == 200 && gone == 404);
};

/* What a pooled connection is left with after it has served somebody. */
let withoutOwner = () => {
  let refused = insert =>
    switch (sql("SET resync.chat_owner = ''; INSERT INTO " ++ insert)) {
    | Error(reason) => includes(reason, "owner_key_check")
    | Ok(_) => false
    };
  check(
    "The database refuses a row without an owner",
    refused("threads (title) VALUES ('x')")
    && refused("messages (thread_id, role) VALUES (gen_random_uuid(), 'user')")
    && refused("active_thread_views (thread_id) VALUES (gen_random_uuid())")
    && refused("chat_snapshots VALUES ('x', DEFAULT, gen_random_uuid(), now(), '[]')"),
  );
};

let run = (~browser, ~baseUrl) => {
  let* () = lookingAround(~browser, ~baseUrl);
  let* () = separateBrowsers(~browser, ~baseUrl);
  let* () = sharing(~browser, ~baseUrl);
  let* () = lastChat(~browser, ~baseUrl);
  let* () = unsent(~browser, ~baseUrl);
  let* () = goneWhileAway(~browser, ~baseUrl);
  let* () = goingBack(~browser, ~baseUrl);
  let* () = signingOut(~browser, ~baseUrl);
  withoutOwner();
};
