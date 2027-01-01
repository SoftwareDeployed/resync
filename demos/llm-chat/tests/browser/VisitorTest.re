/* Who may see which chat. A page from [Playwright.newPage] has cookies of its
   own, so it is the browser of another person. Tabs of one browser share a
   context. */
module P = Js.Promise;
let (let*) = (promise, f) => P.then_(f, promise);

[@mel.send] external url: Playwright.page => string = "url";
[@mel.send] external waitForLoadState: (Playwright.page, string) => P.t(unit) = "waitForLoadState";
[@mel.send] external inputValue: (Playwright.page, string) => P.t(string) = "inputValue";
[@mel.send] external goBack: Playwright.page => P.t(Js.Nullable.t('a)) = "goBack";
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
    /* Frames of the page with these words go no further. */
    mutable holds: option(string),
    mutable held: int,
    mutable line: option(t),
    /* The frames that the server has sent over this line. */
    mutable heard: ref(list(string)),
  };
  let tap = page => {
    let control = {up: true, holds: None, held: 0, line: None, heard: ref([])};
    let* () =
      intercept(page, Js.Re.fromString("/_events$"), line =>
        if (control.up) {
          let server = connectToServer(line);
          /* Its own frames only. A line that is closing may still get some. */
          let heard = ref([]);
          control.line = Some(line);
          control.heard = heard;
          onMessage(line, text =>
            switch (control.holds) {
            | Some(words) when includes(text, words) => control.held = control.held + 1
            | _ => send(server, text)
            }
          );
          onMessage(server, text => {
            heard := [text, ...heard^];
            send(line, text);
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

let sharing = (~browser, ~baseUrl) => {
  let* (context, page, id) = withSecret(browser, ~baseUrl);
  let owner = ownerOf(id);
  let* () = Playwright.click(page, ".share-snapshot button");
  let* () = Playwright.click(page, ".share-snapshot button:has-text(\"Create link\")");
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
  let _ = rows("DELETE FROM threads WHERE id = '" ++ id ++ "'");
  let* there = listed(page, id);
  let* () = check("A page without a connection does not see its chat go", there);
  line.up = true;
  let* () = shows(page, "#start-page", "Start chatting");
  check("A tab that finds its chat gone when it reconnects shows the start page", true);
};

/* What a guest does without a connection, or just before they open another
   chat, reaches the server from there. */
let unsent = (~browser, ~baseUrl) => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let* line = Line.tap(page);
  let newChat = () => {
    let before = idOf(page);
    let* () = Playwright.click(page, "#new-thread-button");
    let* () = eventually("Another chat starts", () => idOf(page) != before);
    P.resolve(idOf(page));
  };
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
  let* written = newChat();
  let words = "written without a connection";
  let* () = write(page, words);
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

  let* third = newChat();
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
  let* fresh = newChat();
  line.holds = None;
  let* () =
    eventually("The only chat can be replaced before the server has deleted it", () =>
      ownerOf(written) == "" && ownerOf(fresh) != ""
    );
  left(written);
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
  let* () = signingOut(~browser, ~baseUrl);
  withoutOwner();
};
