/* What a page shows of an answer if it has missed a part of it. The server sends
   each part once, but it saves the answer so far with every part. */
open VisitorTest;

/* The stand-in for the model lets the test decide what it says to this, and when. */
let question = "paced answer";
let failure = "Mock failure";
type model = {
  say: string => unit,
  finish: unit => unit,
  fail: unit => unit,
};
let model: ref(option(model)) = ref(None);

let ask = (page, line: Line.control) => {
  model := None;
  let words = question ++ " " ++ UUID.make();
  let* () = write(page, words);
  let* () =
    eventually("The question reaches the model, and the page knows that", () =>
      Option.is_some(model^) && isAnswered(line, ["send_prompt", words])
    );
  P.resolve(Option.get(model^));
};

let hears = (frames, words) => List.exists(text => includes(text, words), frames);
let hasGot = (line: Line.control, words) => hears(line.heard^, words ++ "\"");

/* The saved message of an answer comes after its words. */
let isSaved = message =>
  includes(message, "\"patch\"") && includes(message, "\"assistant\"");

/* Another connection to the same chat. It hears what the page misses. */
type witness = {
  socket: Wire.t,
  mutable frames: list(string),
};
let listen = (~baseUrl, context, line: Line.control, id) => {
  let* all = cookies(context);
  let cookie =
    Js.Array.join(~sep="; ", Js.Array.map(~f=(c: cookie) => c.name ++ "=" ++ c.value, all));
  let address = Js.String.replace(~search="http", ~replacement="ws", baseUrl) ++ "/_events";
  let headers = Js.Dict.fromList([("Origin", baseUrl), ("Cookie", cookie)]);
  let other = {socket: Wire.connect(address, {"headers": headers}), frames: []};
  Wire.on(other.socket, "message", event => {
    other.frames = [event##data, ...other.frames];
  });
  Wire.on(other.socket, "open", _ =>
    Wire.send(other.socket, List.hd(sent(line, ["\"select\"", id])))
  );
  let* () =
    eventually("Another connection has the chat as well", () =>
      hears(other.frames, "\"snapshot\"")
    );
  P.resolve(other);
};

/* Asks over that connection, as another tab would. */
let askThere = (other, id) => {
  model := None;
  let payload = {
    "thread_id": id,
    "message_id": UUID.make(),
    "assistant_message_id": UUID.make(),
    "prompt": question ++ " " ++ UUID.make(),
  };
  Wire.send(other.socket, Wire.mutation("send_prompt", payload));
  let* () =
    eventually("A question from another tab reaches the model", () =>
      Option.is_some(model^)
    );
  P.resolve(Option.get(model^));
};

/* The answers on the page are exactly these. */
let rec reads = (~attempts=50, page, label, answers) => {
  let* found =
    Playwright.locator(page, ".message--assistant")->Playwright.allTextContents;
  let texts = found->Js.Array.map(~f=text => Js.String.trim(text));
  if (texts == answers || attempts == 0) {
    check(label, texts == answers, ~details=Js.Array.join(~sep=" | ", texts));
  } else {
    let* () = BrowserTestUtils.sleep(100);
    reads(~attempts=attempts - 1, page, label, answers);
  };
};

/* Send is disabled while the page knows of an answer that is being written. */
let sendIs = (page, state, label) => {
  let* found =
    Playwright.waitForSelectorWithTimeout(page, "#send-button" ++ state, ~timeout=5000)
    |> P.then_(_ => P.resolve(true))
    |> P.catch(_ => P.resolve(false));
  check(label, found);
};
let canSend = (page, label) => sendIs(page, ":not([disabled])", label);
let isBusy = (page, label) => sendIs(page, "[disabled]", label);

let freshChat = (page, line) => {
  let* _ = newChat(page);
  let* id = opened(page, line);
  let* () =
    eventually("The new chat is saved", () => isAnswered(line, ["create_new_thread", id]));
  P.resolve(id);
};

/* Three ways to miss a part of what the server sends. */
let loseConnection = (page, line: Line.control, meanwhile) => {
  let* () = Line.cut(line);
  let* () = meanwhile();
  line.heard = ref([]);
  line.up = true;
  let* _ = opened(page, line);
  P.resolve();
};
let visitAnother = (page, line, meanwhile) => {
  let id = idOf(page);
  let* _ = freshChat(page, line);
  let* () = meanwhile();
  let* () = Playwright.click(page, "#thread-item-" ++ id);
  let* () = isOpen(page, "The chat with the answer is open again", id);
  let* _ = opened(page, line);
  P.resolve();
};
let reload = (page, line: Line.control, meanwhile) => {
  let* () = meanwhile();
  line.heard = ref([]);
  let* _ = Playwright.reload(page);
  let* _ = opened(page, line);
  P.resolve();
};

let missing = (page, line, ~listen, label, away) => {
  let* id = freshChat(page, line);
  let* other = listen(id);
  let* {say, finish, _} = ask(page, line);
  say("one");
  let* () = eventually("An answer begins", () => hasGot(line, "one"));
  let* () = isBusy(page, "Meanwhile nothing else can be sent");
  let* () =
    away(page, line, () => {
      say(" two");
      eventually("It goes on without the page", () => hears(other.frames, "one two\""));
    });
  let late = delay(line, isSaved);
  say(" three");
  let* () = eventually("and then with it", () => Array.length(late^) > 0);
  let* () = isBusy(page, label ++ ", the page knows that the answer goes on");
  let* () = reads(page, label ++ ", it shows what is saved", [|"one two"|]);
  deliver(line, late);
  let* () =
    reads(page, label ++ ", an answer that goes on is there once", [|"one two three"|]);
  finish();
  let* () = canSend(page, label ++ ", the page sees it end");
  Wire.close(other.socket);

  let* id = freshChat(page, line);
  let* other = listen(id);
  let* {say, finish, _} = ask(page, line);
  say("one");
  let* () = eventually("Another answer begins", () => hasGot(line, "one"));
  let* () = isBusy(page, "Nothing else can be sent here either");
  let* () =
    away(page, line, () => {
      say(" two");
      finish();
      eventually("It ends without the page", () => hears(other.frames, "stream_complete"));
    });
  let* () = reads(page, label ++ ", an answer that has ended is complete", [|"one two"|]);
  let* () = canSend(page, label ++ ", the next question can be sent");
  Wire.close(other.socket);
  P.resolve();
};

/* The page must not take the words of an answer back when the answer ends or the
   connection is lost before its saved message has come. */
let ahead = (page, line: Line.control) => {
  let start = () => {
    let* _ = freshChat(page, line);
    let* {say, finish, _} = ask(page, line);
    let late = delay(line, isSaved);
    say("one");
    let* () = reads(page, "The words of an answer come first", [|"one"|]);
    let* () = eventually("and its saved message later", () => Array.length(late^) > 0);
    P.resolve((finish, late));
  };
  let* (finish, late) = start();
  finish();
  let* () = canSend(page, "The answer ends before that");
  let* () = reads(page, "and the page still shows it", [|"one"|]);
  deliver(line, late);

  let* (finish, _) = start();
  let* () = Line.cut(line);
  let* () = canSend(page, "The connection is lost before that");
  let* () = reads(page, "and the page still shows the answer", [|"one"|]);
  line.receives = None;
  line.heard = ref([]);
  line.up = true;
  let* _ = opened(page, line);
  finish();
  reads(page, "as it does with the next connection", [|"one"|]);
};

/* The server also drops events for a page that is too slow to take them. */
let gap = (page, line: Line.control) => {
  let* _ = freshChat(page, line);
  let* {say, finish, _} = ask(page, line);
  say("one");
  let* () = eventually("One more answer begins", () => hasGot(line, "one"));
  let lost = delay(line, message => includes(message, "token_received"));
  say(" two");
  let* () =
    eventually("An event gets lost", () =>
      Array.length(lost^) == 1 && hasGot(line, "one two")
    );
  line.receives = None;
  say(" three");
  let* () = eventually("The next one arrives", () => hasGot(line, "one two three"));
  let* () =
    reads(page, "The page fills a gap from the saved answer", [|"one two three"|]);
  finish();
  canSend(page, "and sees the answer end");
};

/* An error stays until the next answer, whatever the page misses of that. */
let failed = (page, line: Line.control, ~listen) => {
  let error = "Error: " ++ failure;
  let start = () => {
    let* id = freshChat(page, line);
    let* {say, fail, _} = ask(page, line);
    say("one");
    let* () = reads(page, "An answer can begin and then fail", [|"one"|]);
    fail();
    let* () = reads(page, "The page says so", [|"one", error|]);
    P.resolve(id);
  };

  let* _ = start();
  let lost = delay(line, message => includes(message, "stream_started"));
  let* {say, finish, _} = ask(page, line);
  say("two");
  let* () =
    eventually("The next answer comes without its start", () =>
      Array.length(lost^) == 1 && hasGot(line, "two")
    );
  line.receives = None;
  let* () = reads(page, "Then the error is gone", [|"one", "two"|]);
  finish();
  let* () = canSend(page, "and this answer ends as usual");

  let* _ = start();
  let lost =
    delay(line, message =>
      includes(message, "stream_started") || includes(message, "token_received")
    );
  let* {say, finish, _} = ask(page, line);
  say("two");
  let* () =
    eventually("Another one comes only as a saved message", () =>
      Array.length(lost^) == 2 && hasGot(line, "two")
    );
  finish();
  let* () =
    eventually("and the page hears of its end", () =>
      hears(line.heard^, "stream_complete")
    );
  line.receives = None;
  let* () = reads(page, "Then the error is gone as well", [|"one", "two"|]);

  let* id = start();
  let* other = listen(id);
  let* () = Line.cut(line);
  let* () = shows(page, "#connection-banner", {js|Connection lost — reconnecting…|js});
  let* () = reads(page, "An error stays without a connection", [|"one", error|]);
  let* {say, finish, _} = askThere(other, id);
  say("two");
  finish();
  let* () =
    eventually("Another tab gets the next answer", () =>
      hears(other.frames, "stream_complete")
    );
  line.heard = ref([]);
  line.up = true;
  let* _ = opened(page, line);
  let* () = reads(page, "It is gone once the page has that answer", [|"one", "two"|]);
  Wire.close(other.socket);
  P.resolve();
};

let run = (~browser, ~baseUrl) => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let* line = Line.tap(page);
  let listen = listen(~baseUrl, context, line);
  let* () = startChat(page, ~baseUrl);
  let* _ = opened(page, line);
  let* () = missing(page, line, ~listen, "After a lost connection", loseConnection);
  let* () = missing(page, line, ~listen, "After a visit to another chat", visitAnother);
  let* () = missing(page, line, ~listen, "After a reload", reload);
  let* () = ahead(page, line);
  let* () = gap(page, line);
  let* () = failed(page, line, ~listen);
  Playwright.closeContext(context);
};
