/* What a page is rendered from. Only the page of an order has one. */
type pageState = {
  store: Store.t,
  order: option(Model.Order.t),
};

module StorefrontLayoutView = {
  [@react.component]
  let make = (~children) => {
    let main_store = Store.Context.useStore();

    switch (main_store.config.premise) {
    | Some(_) =>
      <>
        children
        <SupportChatLink />
      </>
    | None => <NotFound />
    };
  };
};

module StorefrontLayout = {
  let make = (~children, ~params as _, ~searchParams as _, ()) => <StorefrontLayoutView> children </StorefrontLayoutView>;
};

module LandingPage = {
  let make = (~params as _, ~searchParams as _, ()) => <Landing />;
};

module ItemPage = {
  let make = (~params as _, ~searchParams as _, ()) => <ItemPage />;
};

module OrderPage = {
  let make = (~params as _, ~searchParams as _, ()) => <OrderPage />;
};

module CartLayout = {
  let make = (~children, ~params as _, ~searchParams as _, ()) => <Container> children </Container>;
};

module CartPage = {
  let make = (~params as _, ~searchParams, ()) => {
    <Card>
      <Cart showContents=true />
      <p className="m-2 text-sm text-slate-600">
        "Review your selected equipment before booking."->React.string
      </p>
      <CheckoutForm searchParams />
      <UniversalRouter.RouteLink
        id="home"
        searchParams
        className="m-2 inline-block text-sm text-slate-700 underline underline-offset-4 hover:text-slate-900">
        "Continue browsing equipment"->React.string
      </UniversalRouter.RouteLink>
    </Card>;
  };
};

module NotFoundPage = {
  let make = (~pathname as _, ()) => <NotFound />;
};

let itemIdLabel = params =>
  switch (UniversalRouter.Params.find("id", params)) {
  | Some(id) => "Item " ++ id
  | None => "Item"
  };

let itemNameFromState = (~params, ~state: pageState) =>
  switch (UniversalRouter.Params.find("id", params)) {
  | None => itemIdLabel(params)
  | Some(id) =>
    switch (Store.findItem(state.store.config, id)) {
    | Some(item) => item.name
    | None => "Item " ++ id
    }
  };

let itemTitle = (~itemLabel) => itemLabel ++ " - Cloud Hardware Rental";

let itemHeadTags = (~itemLabel) => [
  UniversalRouter.propertyTag(
    ~property="og:title",
    ~content=itemTitle(~itemLabel),
    (),
  ),
  UniversalRouter.metaTag(
    ~name="description",
    ~content=itemLabel ++ " includes pricing and availability details before booking.",
    (),
  ),
];

let resolveItemTitle = (~pathname as _, ~params, ~searchParams as _) =>
  itemTitle(~itemLabel=itemIdLabel(params));

let resolveItemHeadTags = (~pathname as _, ~params, ~searchParams as _) =>
  itemHeadTags(~itemLabel=itemIdLabel(params));

let resolveItemTitleWithState = (~pathname as _, ~params, ~searchParams as _, ~state: pageState) =>
  itemTitle(~itemLabel=itemNameFromState(~params, ~state));

let resolveItemHeadTagsWithState = (~pathname as _, ~params, ~searchParams as _, ~state: pageState) =>
  itemHeadTags(~itemLabel=itemNameFromState(~params, ~state));

module App = UniversalRouter.Make({
  type state = pageState;

  let router =
    UniversalRouter.create(
      ~document=
        UniversalRouter.document(
          ~title="Cloud Hardware Rental",
          ~stylesheets=[|"/style.css"|],
          ~scripts=[|"/app.js"|],
          ~headTags=[
            UniversalRouter.metaTag(
              ~name="description",
              ~content="Reserve cloud hardware with flexible dates and live availability.",
              (),
            ),
            UniversalRouter.metaTag(~name="robots", ~content="index,follow", ()),
          ],
          (),
        ),
      ~notFound=(module NotFoundPage),
      RouteTree.routes(
        ~home=(~id, ~path, ~middleware) => UniversalRouter.route(
          ~id, ~path, ~middleware,
          ~layout=(module StorefrontLayout),
          ~title="Cloud Hardware Rental",
          ~headTags=[
            UniversalRouter.metaTag(
              ~name="description",
              ~content="Browse rentable cloud hardware and compare reservation pricing.",
              (),
            ),
            UniversalRouter.propertyTag(
              ~property="og:title",
              ~content="Cloud Hardware Rental",
              (),
            ),
          ],
          ~page=(module LandingPage),
          [], (),
        ),
        ~item=(~id, ~path, ~middleware) => UniversalRouter.route(
          ~id, ~path, ~middleware,
          ~layout=(module StorefrontLayout),
          ~title="Item",
          ~resolveTitle=resolveItemTitle,
          ~resolveTitleWithState=resolveItemTitleWithState,
          ~headTags=[
            UniversalRouter.metaTag(
              ~name="description",
              ~content="Inspect hardware details, availability, and pricing before booking.",
              (),
            ),
          ],
          ~resolveHeadTags=resolveItemHeadTags,
          ~resolveHeadTagsWithState=resolveItemHeadTagsWithState,
          ~page=(module ItemPage),
          [], (),
        ),
        ~cart=(~id, ~path, ~middleware) => UniversalRouter.route(
          ~id, ~path, ~middleware,
          ~layout=(module CartLayout),
          ~title="Cart",
          ~headTags=[
            UniversalRouter.metaTag(
              ~name="description",
              ~content="Review your selected equipment before booking your reservation.",
              (),
            ),
          ],
          ~page=(module CartPage),
          [], (),
        ),
        ~order=(~id, ~path, ~middleware) => UniversalRouter.route(
          ~id, ~path, ~middleware,
          ~layout=(module CartLayout),
          ~title="Order Confirmation",
          ~headTags=[
            UniversalRouter.metaTag(
              ~name="description",
              ~content="Your reservation is confirmed.",
              (),
            ),
            UniversalRouter.metaTag(~name="robots", ~content="noindex", ()),
          ],
          ~page=(module OrderPage),
          [], (),
        ),
        (),
      ),
    );
});

let homePath = (~basePath="/", ()) =>
  UniversalRouter.routeHref(~router=App.router, ~basePath, ~id="home", ())
  |> Option.value(~default=basePath);

let itemPath = (~basePath="/", ~id, ()) =>
  UniversalRouter.routeHref(
    ~router=App.router,
    ~basePath,
    ~id="item",
    ~params=UniversalRouter.Params.ofList([("id", id)]),
    (),
  )
  |> Option.value(~default=basePath);

let cartPath = (~basePath="/", ()) =>
  UniversalRouter.routeHref(~router=App.router, ~basePath, ~id="cart", ())
  |> Option.value(~default="/cart");

let orderPath = (~basePath="/", ~id, ()) =>
  UniversalRouter.routeHref(
    ~router=App.router,
    ~basePath,
    ~id="order",
    ~params=UniversalRouter.Params.ofList([("id", id)]),
    (),
  )
  |> Option.value(~default=basePath);
