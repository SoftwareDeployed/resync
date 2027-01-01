open Js.Promise;

type socket;
type frame;
[@mel.send] external onSocket: (Playwright.page, string, socket => unit) => unit = "on";
[@mel.send] external onFrame: (socket, string, frame => unit) => unit = "on";
[@mel.get] external payload: frame => string = "payload";
[@mel.send] external url: Playwright.page => string = "url";
[@mel.send] external goBack: Playwright.page => t(Js.Nullable.t('a)) = "goBack";

let cleanup = (~browser, ~server) => {
  let closeBrowser =
    switch (browser) {
    | Some(activeBrowser) => activeBrowser->Playwright.close |> catch(_ => resolve())
    | None => resolve()
    };
  closeBrowser
  |> then_(_ =>
       switch (server) {
       | Some(activeServer) => EcommerceTestServer.stop(activeServer) |> catch(_ => resolve())
       | None => resolve()
       }
     );
};

let setInventoryQuantity = (page, ~baseUrl, ~itemId, ~quantity) => {
  let url = baseUrl ++ "/api/test/inventory/" ++ itemId ++ "/quantity/" ++ Int.to_string(quantity);
  page->Playwright.goto(url);
};

let updateQuantityViaFetch = (page, ~baseUrl, ~itemId, ~quantity) => {
  let url = baseUrl ++ "/api/test/inventory/" ++ itemId ++ "/quantity/" ++ Int.to_string(quantity);
  let jsCode =
    "fetch('" ++ url ++ "').then(function(r) { return r.text(); })";
  page->Playwright.evaluateString(jsCode);
};

let rec waitUntil = (~attempts=100, label, condition) =>
  if (condition()) {
    resolve();
  } else if (attempts == 0) {
    reject(Failure("Timed out waiting for " ++ label));
  } else {
    BrowserTestUtils.sleep(100)
    |> then_(_ => waitUntil(~attempts=attempts - 1, label, condition));
  };

let run = () => {
  let launchOptions = Playwright.makeLaunchOptions(~headless=true, ());
  let browserRef = ref(None);
  let serverRef: ref(option(TestServer.t)) = ref(None);
  let itemId = "b55351b1-1b78-4b6c-bd13-6859dc9ad411";
  /* Every page opens a connection of its own. How many there were, and the last
     one that has brought a snapshot. */
  let connections = ref(0);
  let served = ref(0);
  let orderUrl = ref("");
  let errors = ref("");

  /* What the page of an order shows after the first snapshot. That comes without
     the order, which has to stay there all the same. */
  let orderPage = (page, visit) => {
    let before = connections^;
    visit()
    |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Reservation confirmed"))
    |> then_(_ => waitUntil("a snapshot on the order page", () => served^ > before))
    |> then_(_ => BrowserTestUtils.sleep(500))
    |> then_(_ => BrowserTestUtils.textOrEmpty(page, "#root"));
  };

  EcommerceTestServer.start()
  |> then_(server => {
       serverRef := Some(server);
       Playwright.chromium->Playwright.launch(launchOptions);
     })
  |> then_(browser => {
       browserRef := Some(browser);
       let baseUrl =
         switch (serverRef.contents) {
         | Some(s) => s.baseUrl
         | None => "http://127.0.0.1:9888"
         };

       browser
       ->Playwright.newPage
       |> then_(page => {
            /* React raises one if a page differs from what the server has sent. */
            Playwright.onPageError(page, "pageerror", error =>
              errors := errors^ ++ error ++ "; "
            );
            onSocket(page, "websocket", socket => {
              incr(connections);
              let id = connections^;
              onFrame(socket, "framereceived", frame =>
                if (Js.String.includes(~search={|"snapshot"|}, payload(frame))) {
                  served := max(served^, id);
                }
              );
            });
            /* Reset item quantity to 1 for hermetic tests */
            setInventoryQuantity(page, ~baseUrl, ~itemId, ~quantity=1)
            |> then_(_ => page->Playwright.waitForSelector("text=updated"))
            |> then_(_ => {
                 Js.log("Reset inventory quantity to 1");
                 page->Playwright.goto(baseUrl ++ "/");
               })
            |> then_(_ => page->Playwright.waitForSelector("text=Cloud Hardware Rental"))
            |> then_(_ => BrowserTestUtils.textOrEmpty(page, "body"))
            |> then_(text =>
                 BrowserTestUtils.assertContains(~label="SSR heading visible", ~expected="Cloud Hardware Rental", text)
                 |> then_(_ => BrowserTestUtils.assertContains(~label="SSR cart visible", ~expected="Selected equipment", text))
                 |> then_(_ => BrowserTestUtils.assertNotContains(~label="No loading placeholder on initial load", ~unexpected="Loading", text))
               )
            /* The selected reservation unit controls the equipment's rate. */
            |> then_(_ => page->Playwright.evaluateString("document.querySelector('#support-chat-link').href"))
            |> then_(href =>
                 BrowserTestUtils.assertTrue(
                   ~label="Support links to the chat demo",
                   href == "http://127.0.0.1:8897/",
                   ~details=href,
                 )
               )
            /* The count appears when React has taken over the page. */
            |> then_(_ => page->Playwright.waitForSelector("text=Selected equipment (0)"))
            |> then_(_ => page->Playwright.check("#type_hour"))
            |> then_(_ => page->Playwright.waitForSelectorWithTimeout("#item-" ++ itemId ++ " >> text=$100.00", ~timeout=5000))
            |> then_(_ => BrowserTestUtils.textOrEmpty(page, "#item-" ++ itemId))
            |> then_(text =>
                 BrowserTestUtils.assertNotContains(
                   ~label="Hourly selection hides the monthly rate",
                   ~unexpected="$1,000.00",
                   text,
                 )
               )
            |> then_(_ => page->Playwright.check("#type_month"))
            |> then_(_ => page->Playwright.waitForSelectorWithTimeout("#item-" ++ itemId ++ " >> text=$1,000.00", ~timeout=5000))
            |> then_(_ => BrowserTestUtils.textOrEmpty(page, "#item-" ++ itemId))
            |> then_(text =>
                 BrowserTestUtils.assertNotContains(
                   ~label="Monthly selection hides the hourly rate",
                   ~unexpected="$100.00",
                   text,
                 )
               )
            |> then_(_ => page->Playwright.waitForSelector("text=Add to cart"))
            |> then_(_ => page->Playwright.click("text=Add to cart"))
            |> then_(_ => BrowserTestUtils.waitForIDBContent(page, ~dbName="ecommerce.cart", ~expectedText="inventory_id"))
            |> then_(_ => BrowserTestUtils.textOrEmpty(page, "body"))
            |> then_(text =>
                 BrowserTestUtils.assertNotContains(~label="Cart not empty after add", ~unexpected="Your cart is empty", text)
               )
            |> then_(_ => {
                 Js.log("Reloading page to verify IndexedDB cache persistence...");
                 page->Playwright.reload;
               })
            |> then_(_ => page->Playwright.waitForSelector("text=Cloud Hardware Rental"))
            |> then_(_ => BrowserTestUtils.waitForIDBContent(page, ~dbName="ecommerce.cart", ~expectedText="inventory_id"))
            |> then_(_ => BrowserTestUtils.textOrEmpty(page, "body"))
            |> then_(text =>
                 BrowserTestUtils.assertNotContains(~label="Cache persists: cart not empty after reload", ~unexpected="Your cart is empty", text)
                 |> then_(_ => BrowserTestUtils.assertNotContains(~label="No loading placeholder after reload", ~unexpected="Loading", text))
               )
            /* Empty cart scenario */
            |> then_(_ => {
                 Js.log("Testing empty cart behavior...");
                 page->Playwright.click("text=Selected equipment");
               })
            |> then_(_ => page->Playwright.waitForSelector("text=Remove"))
            |> then_(_ => page->Playwright.click("text=Remove"))
            |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Your cart is empty."))
            /* Quantity edge handling */
            |> then_(_ => {
                 Js.log("Testing quantity edge handling...");
                 page->Playwright.goto(baseUrl ++ "/");
               })
            |> then_(_ => page->Playwright.waitForSelector("text=Add to cart"))
            |> then_(_ => page->Playwright.click("text=Add to cart"))
            |> then_(_ => page->Playwright.click("text=Add to cart"))
            |> then_(_ => page->Playwright.click("text=Selected equipment"))
            |> then_(_ => page->Playwright.waitForSelector("text=Remove"))
            |> then_(_ => BrowserTestUtils.textOrEmpty(page, "body"))
            |> then_(text =>
                 BrowserTestUtils.assertContains(~label="Quantity capped at stock level", ~expected="Qty 1", text)
                 |> then_(_ => BrowserTestUtils.assertNotContains(~label="Quantity did not exceed stock", ~unexpected="Qty 2", text))
               )
            /* Realtime inventory update scenario */
            |> then_(_ => {
                 Js.log("Testing realtime inventory update...");
                 page->Playwright.goto(baseUrl ++ "/");
               })
            |> then_(_ => page->Playwright.waitForSelector("text=Add to cart"))
            |> then_(_ => page->Playwright.waitForSelector("#inventory-stock-" ++ itemId))
            |> then_(_ => BrowserTestUtils.textOrEmpty(page, "#inventory-stock-" ++ itemId))
            |> then_(stockBefore => {
                 BrowserTestUtils.assertContains(
                   ~label="Initial stock is 1 before realtime update",
                   ~expected="Stock: 1",
                   stockBefore,
                 )
                 |> then_(_ => {
                      Js.log("Updating inventory quantity to 2 via fetch...");
                      updateQuantityViaFetch(page, ~baseUrl, ~itemId, ~quantity=2);
                    })
                 |> then_(_ => BrowserTestUtils.sleep(500))
                 |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Stock: 2"))
                 |> then_(_ => {
                      Js.log("Updating inventory quantity back to 1 via fetch...");
                      updateQuantityViaFetch(page, ~baseUrl, ~itemId, ~quantity=1);
                    })
                  |> then_(_ => BrowserTestUtils.sleep(500))
                  |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Stock: 1"))
                })
             /* Search scenario */
             |> then_(_ => {
                  Js.log("Testing inventory search...");
                  page->Playwright.goto(baseUrl ++ "/");
                })
             |> then_(_ => page->Playwright.waitForSelector("#inventory-search"))
             |> then_(_ => page->Playwright.fill("#inventory-search", "zzz-no-such-item"))
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="0 matching"))
             |> then_(_ => page->Playwright.fill("#inventory-search", "Pop"))
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="1 matching"))
             |> then_(_ => page->Playwright.click("#inventory-search-clear"))
             |> then_(_ => BrowserTestUtils.sleep(200))
             |> then_(_ => BrowserTestUtils.textOrEmpty(page, "body"))
             |> then_(text =>
                  BrowserTestUtils.assertNotContains(
                    ~label="Search cleared shows items again",
                    ~unexpected="0 matching",
                    text,
                  )
                )
             /* Item detail page scenario */
             |> then_(_ => {
                  Js.log("Testing item detail page...");
                  page->Playwright.goto(baseUrl ++ "/item/" ++ itemId ++ "?start=2026-11-03&end=2026-11-05");
                })
             |> then_(_ => page->Playwright.waitForSelector("#item-detail-name"))
             |> then_(_ => BrowserTestUtils.textOrEmpty(page, "#item-detail-name"))
             |> then_(name =>
                  BrowserTestUtils.assertContains(~label="Item page shows item name", ~expected="Pop Item", name)
                )
             |> then_(_ => BrowserTestUtils.textOrEmpty(page, "body"))
             |> then_(text => {
                  BrowserTestUtils.assertContains(
                    ~label="Item page shows reservation window",
                    ~expected="Reserving for 2026-11-03",
                    text,
                  )
                  |> then_(_ =>
                       BrowserTestUtils.assertContains(
                         ~label="Item page shows live stock",
                         ~expected="Stock: 1",
                         text,
                       )
                     )
                })
             |> then_(_ => page->Playwright.click("#item-detail-add-to-cart"))
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Review your selected equipment"))
             /* Checkout scenario */
             |> then_(_ => {
                  Js.log("Testing checkout flow...");
                  page->Playwright.fill("#checkout-customer-name", "Ada Lovelace");
                })
             |> then_(_ => page->Playwright.fill("#checkout-customer-email", "ada@example.com"))
             |> then_(_ => orderPage(page, () => page->Playwright.click("#checkout-submit")))
             |> then_(text => {
                  orderUrl := url(page);
                  BrowserTestUtils.assertContains(~label="Order page shows customer", ~expected="Ada Lovelace", text)
                  |> then_(_ =>
                       BrowserTestUtils.assertContains(
                         ~label="Order page shows rental window",
                         ~expected="2026-11-03 to 2026-11-05",
                         text,
                       )
                     )
                  |> then_(_ =>
                       BrowserTestUtils.assertContains(
                         ~label="Order page shows quantity and unit",
                         ~expected={js|Qty 1 × Monthly|js},
                         text,
                       )
                     )
                  |> then_(_ =>
                       BrowserTestUtils.assertContains(~label="Order page shows total", ~expected="Total", text)
                     );
                })
             /* Stock decremented after checkout (give the cleared-cart
                IndexedDB write a moment to persist before reloading) */
             |> then_(_ => BrowserTestUtils.sleep(800))
             |> then_(_ => {
                  Js.log("Verifying stock decremented after checkout...");
                  page->Playwright.goto(baseUrl ++ "/");
                })
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Stock: 0"))
             /* Cart cleared after checkout (the landing header count resets) */
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Selected equipment (0)"))
             /* Sold-out equipment cannot be added from either surface. */
             |> then_(_ => page->Playwright.waitForSelectorWithTimeout("#item-" ++ itemId ++ " + button:disabled", ~timeout=5000))
             |> then_(_ => {
                  Js.log("Testing sold-out item detail...");
                  page->Playwright.goto(baseUrl ++ "/item/" ++ itemId);
                })
             |> then_(_ => page->Playwright.waitForSelectorWithTimeout("#item-detail-add-to-cart:disabled", ~timeout=5000))
             /* Restocking re-enables the existing detail page through realtime. */
             |> then_(_ => updateQuantityViaFetch(page, ~baseUrl, ~itemId, ~quantity=1))
             |> then_(_ => page->Playwright.waitForSelectorWithTimeout("#item-detail-add-to-cart:not(:disabled)", ~timeout=5000))
             |> then_(_ => page->Playwright.click("#item-detail-add-to-cart"))
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Selected equipment (1)"))
             |> then_(_ => page->Playwright.waitForSelector("text=Remove"))
             |> then_(_ => page->Playwright.click("text=Remove"))
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Your cart is empty."))
             /* Unknown order renders not-found */
             |> then_(_ => {
                  Js.log("Testing unknown order page...");
                  page->Playwright.goto(baseUrl ++ "/order/00000000-0000-0000-0000-000000000000");
                })
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Order not found"))
             /* An order page that is opened again, left and returned to */
             |> then_(_ => {
                  Js.log("Testing a return to the order page...");
                  orderPage(page, () => page->Playwright.goto(orderUrl^));
                })
             |> then_(text =>
                  BrowserTestUtils.assertContains(~label="Order page shows the order again", ~expected="Ada Lovelace", text)
                )
             |> then_(_ => page->Playwright.click("text=Back to all equipment"))
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Stock: 1"))
             |> then_(_ => page->Playwright.click("text=Add to cart"))
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Selected equipment (1)"))
             |> then_(_ => goBack(page))
             |> then_(_ => BrowserTestUtils.waitForBodyContains(page, ~expectedText="Reservation confirmed"))
             |> then_(_ => page->Playwright.click("text=Back to all equipment"))
             |> then_(_ => page->Playwright.waitForSelector("text=Selected equipment"))
             |> then_(_ => BrowserTestUtils.textOrEmpty(page, "#root"))
             |> then_(text =>
                  BrowserTestUtils.assertContains(
                    ~label="A new cart survives a return to the order page",
                    ~expected="Selected equipment (1)",
                    text,
                  )
                )
             |> then_(_ =>
                  BrowserTestUtils.assertTrue(
                    ~label="No page has raised an error",
                    errors^ == "",
                    ~details=errors^,
                  )
                )
           })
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
        Js.log("Ecommerce browser tests passed!");
        BrowserTestUtils.exitProcess(0);
       resolve();
     })
  |> catch(error => {
        Js.log2("Ecommerce browser tests failed:", error);
        BrowserTestUtils.exitProcess(1);
       resolve();
     })
  |> ignore;
