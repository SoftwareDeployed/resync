/* Sessions in Chromium: the cookie, the realtime sockets that go with it and
   the pages that may use them. app.localhost and evil.app.localhost are one
   site to a browser and two origins. */
module P = Js.Promise;
let (let*) = (promise, fn) => P.then_(fn, promise);

let port = "8097";
let site = "http://app.localhost:" ++ port;
let sibling = "http://evil.app.localhost:" ++ port;
let events = "ws://app.localhost:" ++ port ++ "/_events";
/* The server takes 0.6 s to open this one. */
let late_events = "ws://app.localhost:" ++ port ++ "/late/_events";

type cookie = {
  name: string,
  value: string,
  httpOnly: bool,
  sameSite: string,
  path: string,
};
[@mel.send] external cookies: Playwright.browserContext => P.t(array(cookie)) = "cookies";
[@mel.send] external clearCookies: Playwright.browserContext => P.t(unit) = "clearCookies";
[@mel.send] external addCookies: (Playwright.browserContext, array({. "name": string, "value": string, "url": string})) => P.t(unit) = "addCookies";
external post: (string, {. "method": string, "body": string}) => P.t('response) = "fetch";

let check = (~details="", label, condition) =>
  BrowserTestUtils.assertTrue(~label, condition, ~details);
let read = (page, id) => BrowserTestUtils.textOrEmpty(page, "#" ++ id);
let has = (text, words) => BrowserTestUtils.includes(text, words);
/* Waits for a note, such as [ada], in one of the page's three lines. */
let expect = (page, id, words, ~label) => {
  let* _ =
    Playwright.waitForSelector(page, "#" ++ id ++ ":has-text(\"[" ++ words ++ "]\")")
    |> P.catch(_ => {
         let* shown = read(page, id);
         P.reject(Failure(label ++ ": #" ++ id ++ " shows " ++ shown));
       });
  check(label, true);
};
let push = (channel, body) => {
  let* _ = post(site ++ "/push/" ++ channel, {"method": "POST", "body": body});
  P.resolve();
};
let visit = (context, url) => {
  let* page = Playwright.newPageInContext(context);
  let* _ = Playwright.goto(page, url);
  P.resolve(page);
};
/* What a page got by the time everyone's news [words] reached it. */
let inbox_after_news = (page, words) => {
  let* () = push("news", words);
  let* () = expect(page, "inbox", "news got " ++ words, ~label="news: " ++ words);
  read(page, "inbox");
};
let count = (text, words) => Array.length(Js.String.split(~sep=words, text)) - 1;
let rec opened = (~channel="news", page, ~times, attempts) => {
  let* text = read(page, "inbox");
  if (count(text, "[" ++ channel ++ " open]") >= times) {
    P.resolve();
  } else if (attempts == 0) {
    P.reject(Failure("no new connection: " ++ text));
  } else {
    let* () = BrowserTestUtils.sleep(100);
    opened(~channel, page, ~times, attempts - 1);
  };
};

let run = browser => {
  let* context = Playwright.newContext(browser);
  let* page = visit(context, site ++ "/");
  let* () = opened(page, ~times=1, 100);
  let* before = cookies(context);
  let* () = check("a visitor gets no cookie", before == [||]);
  let* () = push("inbox-ada", "too early");
  let* text = inbox_after_news(page, "one");
  let* () = check("nor anybody's inbox", !has(text, "inbox-ada"), ~details=text);

  let* () = Playwright.click(page, "#ada");
  let* () = expect(page, "who", "ada", ~label="ada signs in");
  let* () = expect(page, "inbox", "inbox-ada open", ~label="the page connects again and her inbox opens");
  let* () = push("inbox-ada", "hello");
  let* () = expect(page, "inbox", "inbox-ada got hello", ~label="and receives");
  let* jar = cookies(context);
  let* () = check("one session cookie", Array.length(jar) == 1 && jar[0].name == "resync.session");
  let* () = check("HttpOnly, SameSite=Lax, for the whole site",
    jar[0].httpOnly && jar[0].sameSite == "Lax" && jar[0].path == "/");
  let* () = expect(page, "who", "slow answered", ~label="a request from before the sign-in is answered");
  let* () = Playwright.click(page, "#refresh");
  let* () = opened(page, ~times=2, 100);
  let* after = cookies(context);
  let* () = check("and leaves the new session alone", after == jar);

  let* tab = visit(context, site ++ "/");
  let* () = expect(tab, "inbox", "inbox-ada open", ~label="a second tab is ada's too");
  let* late = visit(context, site ++ "/?socket=" ++ late_events);
  let* () = Playwright.click(page, "#out");
  let* () = expect(page, "who", "nobody", ~label="ada signs out in the first");
  let* () = expect(late, "socket", "closed 4401", ~label="a socket that was still opening closes");
  let* () = push("inbox-ada", "after sign-out");
  let* () = opened(tab, ~times=2, 100);
  let* () = opened(page, ~times=3, 100);
  let* () = push("inbox-ada", "after reconnecting");
  let* first = inbox_after_news(page, "two");
  let* second = inbox_after_news(tab, "three");
  let* () = check("neither tab receives her messages any more",
    !has(first, "after") && !has(second, "after"), ~details=first ++ " / " ++ second);
  let* gone = cookies(context);
  let* () = check("the cookie is gone", gone == [||]);
  let copy = {"name": jar[0].name, "value": jar[0].value, "url": site};
  let* () = addCookies(context, [|copy|]);
  let* () = Playwright.click(tab, "#refresh");
  let* () = expect(tab, "who", "nobody", ~label="and a copy of it is worth nothing");
  let* () = clearCookies(context);

  let* () = Playwright.click(page, "#bob");
  let* () = expect(page, "who", "bob", ~label="bob signs in on the same page");
  let* () = expect(page, "inbox", "inbox-bob open", ~label="and gets his own inbox");
  let* () = push("inbox-ada", "for ada only");
  let* text = inbox_after_news(page, "four");
  let* () = check("not hers", !has(text, "for ada only"), ~details=text);

  let* own = visit(context, site ++ "/?socket=" ++ events);
  let* () = expect(own, "socket", "open", ~label="a page of this site opens a socket");
  let* evil = visit(context, sibling ++ "/?socket=" ++ events);
  let* () = expect(evil, "socket", "refused", ~label="a page of a sibling subdomain does not");
  let* stranger = Playwright.newContext(browser);
  let* other = visit(stranger, sibling ++ "/?socket=" ++ events);
  let* () = expect(other, "socket", "open", ~label="it was refused for the session it carried");
  let* () = Playwright.closeContext(stranger);
  Playwright.closeContext(context);
};

/* Two tabs of one user, who signs out in the first and then in again. The
   second still names her, but its sockets opened while nobody was signed in. */
let same_user_again = browser => {
  let* context = Playwright.newContext(browser);
  let* first = visit(context, site ++ "/");
  let* () = opened(first, ~times=1, 100);
  let* () = Playwright.click(first, "#ada");
  let* () = opened(~channel="inbox-ada", first, ~times=1, 100);
  let* second = visit(context, site ++ "/");
  let* () = opened(second, ~times=1, 100);
  let* () = Playwright.click(second, "#refresh");
  let* () = opened(~channel="inbox-ada", second, ~times=2, 100);
  let* () = Playwright.click(first, "#out");
  let* () = opened(second, ~times=3, 100);
  let* () = Playwright.click(first, "#ada");
  let* () = opened(~channel="inbox-ada", first, ~times=2, 100);
  let* text = read(second, "inbox");
  let* () = check("signed out and in again elsewhere, a tab's sockets are nobody's",
    count(text, "[inbox-ada open]") == 2, ~details=text);
  let* () = Playwright.click(second, "#refresh");
  let* () = opened(~channel="inbox-ada", second, ~times=3, 100);
  let* () = check("a refresh makes them hers", true);
  let* () = Playwright.click(second, "#refresh");
  let* () = BrowserTestUtils.sleep(2000);
  let* text = read(second, "inbox");
  let* () = check("and the next one leaves them alone", count(text, "[news open]") == 4, ~details=text);
  Playwright.closeContext(context);
};

let start = () =>
  TestServer.buildAndStart(
    ~buildArgs=[|
      "build", "--build-dir", "_build_browser_tests",
      "packages/universal-reason-react/auth/test-browser/auth_browser_server.exe",
    |],
    ~spawnArgs=[|
      "AUTH_TEST_ASSETS=./packages/universal-reason-react/auth/test-browser/generated",
      "SERVER_INTERFACE=127.0.0.1",
      "SERVER_PORT=" ++ port,
      "./_build_browser_tests/default/packages/universal-reason-react/auth/test-browser/auth_browser_server.exe",
    |],
    ~baseUrl="http://127.0.0.1:" ++ port,
    ~timeoutLabel="auth browser test server",
    (),
  );

let () = {
  let finish = (server, code) => {
    let* () = TestServer.stop(server);
    BrowserTestUtils.exitProcess(code);
    P.resolve();
  };
  ignore({
    let* server = start();
    let* browser = Playwright.launch(Playwright.chromium, Playwright.makeLaunchOptions(~headless=true, ()));
    let* code =
      run(browser)
      |> P.then_(() => same_user_again(browser))
      |> P.then_(() => P.resolve(0))
      |> P.catch(error => {
           Js.log2("[FAIL]", error);
           P.resolve(1);
         });
    let* () = Playwright.close(browser);
    if (code == 0) {Js.log("Auth browser tests passed!")};
    finish(server, code);
  });
};
