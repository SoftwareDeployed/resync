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
/* Another server, with everything under a mount path. */
let mount = "/demos/app";
let mounted_port = "8096";
let mounted_site = "http://app.localhost:" ++ mounted_port ++ mount;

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
let push = (~site=site, channel, body) => {
  let* response = post(site ++ "/push/" ++ channel, {"method": "POST", "body": body});
  if (TestServer.responseOk(response)) {
    P.resolve();
  } else {
    P.reject(Failure("the server did not take a message for " ++ channel));
  };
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
/* Waits until one of the page's lines has a note for the [times]th time. */
let rec noted = (page, id, words, ~times, attempts) => {
  let* text = read(page, id);
  if (count(text, "[" ++ words ++ "]") >= times) {
    P.resolve();
  } else if (attempts == 0) {
    P.reject(Failure("no new [" ++ words ++ "]: " ++ text));
  } else {
    let* () = BrowserTestUtils.sleep(100);
    noted(page, id, words, ~times, attempts - 1);
  };
};
let opened = (~channel="news", page, ~times, attempts) =>
  noted(page, "inbox", channel ++ " open", ~times, attempts);
/* Asks the server who is signed in, and waits until the page has the answer. */
let refresh = (page, who) => {
  let* text = read(page, "who");
  let* () = Playwright.click(page, "#refresh");
  noted(page, "who", who, ~times=count(text, "[" ++ who ++ "]") + 1, 100);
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

/* Keeps what the server answers from a page until the test lets it go. */
type route;
type answer;
[@mel.send] external intercept: (Playwright.page, string, route => P.t(unit)) => P.t(unit) = "route";
[@mel.send] external forward: route => P.t(answer) = "fetch";
[@mel.send] external fulfill: (route, {. "response": answer}) => P.t(unit) = "fulfill";
type held = {
  answered: P.t(unit),
  let_go: unit => unit,
};
let hold = (page, path) => {
  let signal = () => {
    let send = ref(() => ());
    let promise =
      P.make((~resolve, ~reject as _) =>
        send := (() => {let value = (); resolve(. value)})
      );
    (promise, () => send^());
  };
  let (answered, note) = signal();
  let (free, let_go) = signal();
  let* () =
    intercept(page, "**" ++ path, route => {
      let* answer = forward(route);
      note();
      let* () = free;
      fulfill(route, {"response": answer});
    });
  P.resolve({answered, let_go});
};

/* Two tabs of one user, who signs out in the first and then in again. The
   second still names her, but its sockets opened while nobody was signed in. */
let same_user_again = browser => {
  let* context = Playwright.newContext(browser);
  let* first = visit(context, site ++ "/");
  let* () = opened(first, ~times=1, 100);
  let* () = Playwright.click(first, "#refresh");
  let* () = expect(first, "who", "nobody", ~label="a refresh finds nobody, as the page thought");
  let* () = BrowserTestUtils.sleep(2000);
  let* text = read(first, "inbox");
  let* () = check("and leaves alone what the page opened while it loaded",
    count(text, "[news open]") == 1, ~details=text);
  let* () = Playwright.click(first, "#ada");
  let* () = opened(~channel="inbox-ada", first, ~times=1, 100);
  let* second = visit(context, site ++ "/");
  let* () = opened(second, ~times=1, 100);
  let* () = Playwright.click(second, "#refresh");
  let* () = opened(~channel="inbox-ada", second, ~times=2, 100);
  let* () = Playwright.click(first, "#out");
  let* () = opened(second, ~times=3, 100);
  /* This one was never lost, and is nobody's all the same. */
  let* () = Playwright.click(second, "#later");
  let* () = opened(~channel="later news", second, ~times=1, 100);
  let* () = Playwright.click(first, "#ada");
  let* () = opened(~channel="inbox-ada", first, ~times=2, 100);
  let* text = read(second, "inbox");
  let* () = check("signed out and in again elsewhere, a tab's sockets are nobody's",
    count(text, "[inbox-ada open]") == 2, ~details=text);
  let* () = Playwright.click(second, "#refresh");
  let* () = opened(~channel="inbox-ada", second, ~times=3, 100);
  let* () = check("a refresh makes them hers", true);
  let* () = opened(~channel="later inbox-ada", second, ~times=1, 100);
  let* () = check("also one that opened while nobody was signed in", true);
  let* () = refresh(second, "ada");
  let* () = BrowserTestUtils.sleep(2000);
  let* text = read(second, "inbox");
  let* () = check("and the next one leaves them alone",
    count(text, "[news open]") == 4 && count(text, "[later news open]") == 2, ~details=text);
  /* She signs out when the server has already answered the second tab, and the
     tab has yet to read it. */
  let* asked = hold(second, "/auth/session");
  let* signing_out = hold(first, "/auth/sign-out");
  let* text = read(first, "inbox");
  let news = count(text, "[news open]");
  let* () = Playwright.click(second, "#refresh");
  let* () = asked.answered;
  let* () = Playwright.click(first, "#out");
  let* () = signing_out.answered;
  /* Every socket of the two tabs has to be lost before an answer arrives. */
  let* () = opened(second, ~times=5, 100);
  let* () = opened(~channel="later news", second, ~times=3, 100);
  let* () = opened(first, ~times=news + 1, 100);
  asked.let_go();
  signing_out.let_go();
  let* () = opened(first, ~times=news + 2, 100);
  let* () = refresh(first, "nobody");
  let* () = BrowserTestUtils.sleep(2000);
  let* text = read(first, "inbox");
  let* () = check("a refresh after her own sign-out leaves the sockets alone",
    count(text, "[news open]") == news + 2, ~details=text);
  let* () = Playwright.click(first, "#ada");
  let* () = opened(~channel="inbox-ada", first, ~times=3, 100);
  let* () = Playwright.click(second, "#refresh");
  let* () = opened(~channel="inbox-ada", second, ~times=4, 100);
  let* () = check("an answer from before a loss does not settle it", true);
  Playwright.closeContext(context);
};

type response;
[@mel.send] external body: response => P.t(string) = "text";
/* What the server sent for a page, before any script ran. */
let load = (page, url) => {
  let* response = Playwright.goto(page, url);
  switch (Js.Nullable.toOption(response)) {
  | Some(response) => body(response)
  | None => P.reject(Failure("no answer from " ++ url))
  };
};
let shows = (page, id, words, ~label) => {
  let* _ =
    Playwright.waitForSelector(page, "#" ++ id ++ ":text(\"" ++ words ++ "\")")
    |> P.catch(_ => {
         let* shown = read(page, id);
         P.reject(Failure(label ++ ": #" ++ id ++ " shows " ++ shown));
       });
  check(label, true);
};

/* Sends a message until the page shows it. The server hands it only to those
   who are subscribed, and a page that has just loaded may not be yet. */
let rec push_until_shown = (~attempts=100, page, channel, words, ~label) => {
  let* () = push(channel, words);
  let* () = BrowserTestUtils.sleep(50);
  let* notes = read(page, "notes");
  if (notes == words) {
    check(label, true);
  } else if (attempts == 0) {
    P.reject(Failure(label ++ ": #notes shows " ++ notes));
  } else {
    push_until_shown(~attempts=attempts - 1, page, channel, words, ~label);
  };
};

/* The server renders AuthPage and the browser takes it over. Nothing here
   loads the page again but [load]. */
let one_page_on_both_sides = (~site, browser) => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  /* React reports it here when its first render differs from the server's. */
  let complaints = ref([||]);
  let complain = text => complaints := (complaints^)->Js.Array.concat(~other=[|text|]);
  Playwright.onPageError(page, "pageerror", complain);
  Playwright.onConsole(page, "console", message =>
    switch (Playwright.type_(message)) {
    | "error"
    | "warning" => complain(Playwright.text(message))
    | _ => ()
    }
  );
  let url = site ++ "/page";

  let* html = load(page, url);
  let* () = check("the server renders the page for a stranger", has(html, ">nobody<"), ~details=html);
  let* () = Playwright.click(page, "#guest");
  let* () = shows(page, "name", "guest-", ~label="who continues as a guest, without a new page");
  let* guest = read(page, "name");
  let* () = shows(page, "notes", "notes of " ++ guest, ~label="the store connects again as the guest");
  let* () = push(~site, "notes", "something new");
  let* () = shows(page, "notes", "something new", ~label="and goes on receiving");

  let* html = load(page, url);
  let* () = check("the server renders the next page for the guest", has(html, ">" ++ guest ++ "<"), ~details=html);
  let* () = Playwright.click(page, "#ada");
  let* () = shows(page, "name", "ada the member", ~label="the guest signs in, without a new page");
  let* () = shows(page, "notes", "notes of ada", ~label="the store connects again as the user");

  let* html = load(page, url);
  let* () = check("the server renders the next page for the user", has(html, ">ada the member<"), ~details=html);
  let* () = Playwright.click(page, "#out");
  let* () = shows(page, "name", "nobody", ~label="the user signs out");
  let* () = BrowserTestUtils.sleep(1500);
  let* () = push(~site, "notes", "not for strangers");
  let* () = BrowserTestUtils.sleep(500);
  let* notes = read(page, "notes");
  let* () = check("the store receives nothing more", notes == "notes of ada", ~details=notes);

  /* The store keeps its last state in the browser, with the user in it. */
  let* html = load(page, url);
  let* () = check("the server renders for a stranger again", has(html, ">nobody<"), ~details=html);
  let* () = shows(page, "notes", "notes of ada", ~label="the store brings back what the browser kept");
  let* name = read(page, "name");
  let* () = check("which does not sign anybody in", name == "nobody", ~details=name);
  let* () = check("React took over every page as it was", complaints^ == [||],
    ~details=Js.Array.join(~sep=" | ", complaints^));
  Playwright.closeContext(context);
};

/* The store of a personal page belongs to whoever the page was loaded for.
   After a sign-in or a sign-out a new page brings the next one. */
let personal_page = browser => {
  let* context = Playwright.newContext(browser);
  let* page = Playwright.newPageInContext(context);
  let url = site ++ "/page?personal=1";
  let* _ = load(page, url);
  let* () = Playwright.click(page, "#ada");
  let* () = shows(page, "name", "ada the member", ~label="ada signs in on a personal page");
  let* html = load(page, url);
  let* () = check("the next page has her notes", has(html, ">notes of ada<"), ~details=html);
  let* () = push_until_shown(page, "personal", "for ada alone", ~label="which stay up to date");
  let* () = Playwright.click(page, "#out");
  let* () = shows(page, "name", "nobody", ~label="she signs out");
  let* _ = load(page, url);
  let* () = BrowserTestUtils.sleep(1000);
  let* notes = read(page, "notes");
  let* () = check("a stranger finds nothing of hers in the browser", notes == "none", ~details=notes);
  Playwright.closeContext(context);
};

/* Ready once its own routes answer, which may be under a mount path. */
let start = (~mount="", port) =>
  TestServer.buildAndStart(
    ~buildArgs=[|
      "build", "--build-dir", "_build_browser_tests",
      "packages/universal-reason-react/auth/test-browser/auth_browser_server.exe",
    |],
    ~spawnArgs=
      (mount == "" ? [||] : [|"RESYNC_BASE_PATH=" ++ mount|])
      ->Js.Array.concat(
        ~other=[|
          "AUTH_TEST_ASSETS=./packages/universal-reason-react/auth/test-browser/generated",
          "SERVER_INTERFACE=127.0.0.1",
          "SERVER_PORT=" ++ port,
          "./_build_browser_tests/default/packages/universal-reason-react/auth/test-browser/auth_browser_server.exe",
        |],
      ),
    ~baseUrl="http://127.0.0.1:" ++ port ++ mount ++ "/readyz",
    ~timeoutLabel="auth browser test server",
    (),
  );

let scenarios = browser => {
  let* () = run(browser);
  let* () = same_user_again(browser);
  let* () = one_page_on_both_sides(~site, browser);
  Js.log("The same page under a mount path:");
  let* () = one_page_on_both_sides(~site=mounted_site, browser);
  personal_page(browser);
};

let () = {
  let servers = ref([||]);
  let start = (~mount=?, port) => {
    let* server = start(~mount?, port);
    servers := (servers^)->Js.Array.concat(~other=[|server|]);
    P.resolve();
  };
  let test = () => {
    let* () = start(port);
    let* () = start(~mount, mounted_port);
    let* browser = Playwright.launch(Playwright.chromium, Playwright.makeLaunchOptions(~headless=true, ()));
    let* () = scenarios(browser);
    Playwright.close(browser);
  };
  ignore({
    let* code =
      test()
      |> P.then_(() => {
           Js.log("Auth browser tests passed!");
           P.resolve(0);
         })
      |> P.catch(error => {
           Js.log2("[FAIL]", error);
           P.resolve(1);
         });
    let* _ = P.all(Js.Array.map(~f=TestServer.stop, servers^));
    BrowserTestUtils.exitProcess(code);
    P.resolve();
  });
};
