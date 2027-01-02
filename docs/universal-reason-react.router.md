# universal-reason-react/router

> ⚠️ **API Stability**: APIs are **not stable** and are **subject to change**.


Shared nested routing for Dream and Reason React applications.

## Overview

The Universal Router allows you to define your routes once and use them in both server-side rendering (Dream) and client-side navigation. This eliminates route duplication and ensures consistency between SSR and client routing.

## Features

- **Single Route Definition**: Define routes once, use everywhere
- **Nested Layouts**: Support for layout composition and nesting
- **Type-Safe Routing**: Compile-time route matching and parameter validation
- **SSR Integration**: Seamless server-side rendering with Dream
- **Client Navigation**: Smooth client-side transitions without page reloads
- **State-Aware Metadata**: Resolve document title and meta tags from app state

## Quick Start

### Basic Route Setup

```reason
// Routes.re
open UniversalRouter;

module App = UniversalRouter.Make({
  type state = Store.t;

  let router =
    create(
      ~document=document(~title="My App", ()),
      ~notFound=(module NotFoundPage),
      [
        index(~id="home", ~page=(module HomePage), ()),
        route(
          ~id="about",
          ~path="about",
          ~page=(module AboutPage),
          [],
          (),
        ),
      ],
    );
});
```

`Routes.App` is the app with its router. Render it in the browser as
`<Routes.App state=store />`, and make the server from it as shown
[below](#server-entry-module). `state` is what the pages are rendered from. An app
without any says `type state = unit`.

Apply `UniversalRouter.Make` at the top level of a module. Inside a component it
would make a new component with every render, and React would mount the page
again.

The next examples show only the `router` that goes in there.

### Nested Layouts

```reason
let router =
  UniversalRouter.create(
    ~document=UniversalRouter.document(~title="Dashboard", ()),
    ~notFound=(module NotFoundPage),
    [
      UniversalRouter.group(
        ~path="",
        ~layout=(module RootLayout),
        [
          // Public routes
          UniversalRouter.index(~id="home", ~page=(module HomePage), ()),
          
          // Protected routes with auth layout
          UniversalRouter.group(
            ~path="dashboard",
            ~layout=(module AuthLayout),
            [
              UniversalRouter.index(~id="dashboard", ~page=(module DashboardPage), ()),
              UniversalRouter.route(
                ~id="profile",
                ~path="profile",
                ~page=(module ProfilePage),
                [],
                (),
              ),
              UniversalRouter.route(
                ~id="settings",
                ~path="settings",
                ~page=(module SettingsPage),
                [],
                (),
              ),
            ],
            (),
          ),
        ],
        (),
      ),
    ],
  );
```

### Route Parameters

```reason
let router =
  UniversalRouter.create(
    ~document=UniversalRouter.document(~title="Store", ()),
    ~notFound=(module NotFoundPage),
    [
      // Single parameter
      UniversalRouter.route(
        ~id="product",
        ~path="product/:id",
        ~page=(module ProductPage),
        [],
        (),
      ),
      
      // Multiple parameters
      UniversalRouter.route(
        ~id="category",
        ~path="category/:categoryId/product/:productId",
        ~page=(module CategoryProductPage),
        [],
        (),
      ),
    ],
  );
```

### State-Aware Document Metadata

Resolve page titles and meta tags dynamically from your application state:

```reason
// Routes.re
open UniversalRouter;

// Static title (simple string)
let resolveItemTitle = (~pathname as _, ~params, ~searchParams as _) => {
  let itemId = params |> Params.find("id") |> Belt.Option.getWithDefault("Unknown");
  "Item " ++ itemId ++ " - My Store";
};

// Dynamic title from app state
let resolveItemTitleWithState = (~pathname as _, ~params, ~searchParams as _, ~state: Store.t) => {
  let itemId = params |> Params.find("id") |> Belt.Option.getWithDefault("");
  
  // Look up item name from the store
  switch (Js.Array.find(~f=(item: Item.t) => item.id == itemId, state.config.inventory)) {
  | Some(item) => item.name ++ " - My Store"
  | None => "Item Not Found - My Store"
  };
};

// Static head tags
let resolveItemHeadTags = (~pathname as _, ~params, ~searchParams as _) => {
  let itemId = params |> Params.find("id") |> Belt.Option.getWithDefault("");
  [
    metaTag(~name="description", ~content="View item details", ()),
    propertyTag(~property="og:title", ~content="Item Details", ()),
  ];
};

// Dynamic head tags from app state
let resolveItemHeadTagsWithState = (~pathname as _, ~params, ~searchParams as _, ~state: Store.t) => {
  let itemId = params |> Params.find("id") |> Belt.Option.getWithDefault("");
  
  switch (Js.Array.find(~f=(item: Item.t) => item.id == itemId, state.config.inventory)) {
  | Some(item) => [
      metaTag(~name="description", ~content=item.description, ()),
      propertyTag(~property="og:title", ~content=item.name, ()),
      propertyTag(~property="og:image", ~content=item.imageUrl, ()),
    ]
  | None => [
      metaTag(~name="description", ~content="Item not found", ()),
    ]
  };
};

let router =
  UniversalRouter.create(
    ~document=UniversalRouter.document(~title="My Store", ()),
    ~notFound=(module NotFoundPage),
    [
      // Route with static metadata
      UniversalRouter.route(
        ~id="item",
        ~path="item/:id",
        ~page=(module ItemPage),
        ~resolveTitle=resolveItemTitle,
        ~resolveHeadTags=resolveItemHeadTags,
        [],
        (),
      ),
      
      // Route with state-aware metadata
      UniversalRouter.route(
        ~id="item",
        ~path="item/:id",
        ~page=(module ItemPage),
        ~resolveTitleWithState=resolveItemTitleWithState,
        ~resolveHeadTagsWithState=resolveItemHeadTagsWithState,
        [],
        (),
      ),
    ],
  );
```

**Note:** State-aware metadata needs the `state`, on the server and in the browser:

```reason
// Server-side rendering
module Page = UniversalRouterDream.Make(Routes.App);

let render = (~context, ~serverState: Store.t, ()) =>
  Page.document(~context, ~state=serverState, ());

// Client-side hydration
let store = Store.hydrateStore();

ReactDOM.hydrateRoot(root, <Routes.App state=store />);
```

### Server-Side Integration

### Dream Handler

```reason
// server.ml
let () =
  Dream.run
  @@ Dream.logger
  @@ Dream.router([
    Dream.get "/**" (
      UniversalRouterDream.handler(~app=EntryServer.app)
    ),
  ]);
```

This mount runs no page middleware. `handler` by itself does not serve a page that declares `~middleware`, or that sits under a group that does. Compile such a router with `UniversalRouterDream.routes` and pass the middleware by name: it serves the page Dream selected and tries no other base path.

`UniversalRouterDream.mount` runs the middleware too, but calls a page function you supply. If that function is `handler`, it still tries each prefix of the path as a base path, longest first. An index page would then be served for `/private` at base path `/private`, ahead of the page at `/private`, unless `getServerState` rejects base paths the app does not serve.

### Server Entry Module

```reason
// EntryServer.re

// Example: Route-based data fetching
let fetchDataForRoute = (basePath: string, request: Dream.request) => {
  switch (basePath) {
  | "/" =>
    // Home page - fetch featured items
    let* featuredItems =
      Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
        RealtimeSchema.Queries.GetFeaturedItems.collect(
          (module Db),
          RealtimeSchema.Queries.GetFeaturedItems.caqti_type,
          (),
        )
      );
    Lwt.return({items: featuredItems, user: None})
    
  | "/products" =>
    // Products page - fetch all products
    let* products =
      Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
        RealtimeSchema.Queries.GetAllProducts.collect(
          (module Db),
          RealtimeSchema.Queries.GetAllProducts.caqti_type,
          (),
        )
      );
    Lwt.return({items: products, user: None})
    
  | "/products/:id" =>
    // Product detail - fetch single product
    let productId = extractParam(basePath, "id");
    let* product =
      Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
        RealtimeSchema.Queries.GetProductById.find_opt(
          (module Db),
          RealtimeSchema.Queries.GetProductById.caqti_type,
          productId,
        )
      );
    Lwt.return({items: Option.to_list(product), user: None})
    
  | "/dashboard" =>
    // Dashboard - fetch user-specific data
    let* user = authenticate(request);
    switch (user) {
    | Some(userId) =>
      let* userData =
        Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
          RealtimeSchema.Queries.GetUserData.find_opt(
            (module Db),
            RealtimeSchema.Queries.GetUserData.caqti_type,
            userId,
          )
        );
      let* orders =
        Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
          RealtimeSchema.Queries.GetUserOrders.collect(
            (module Db),
            RealtimeSchema.Queries.GetUserOrders.caqti_type,
            userId,
          )
        );
      Lwt.return({user: userData, orders: orders})
    | None =>
      Lwt.return({user: None, orders: []})
    }
    
  | _ =>
    // Default - return empty state
    Lwt.return({items: [], user: None})
  };
};

let getServerState = (context: UniversalRouterDream.serverContext(Store.t)) => {
  let {UniversalRouterDream.basePath, UniversalRouterDream.request} = context;
  
  // Fetch data based on the current route
  let* data = fetchDataForRoute(basePath, request);
  
  // Create store from data
  let store = Store.createStore(data);
  Lwt.return(UniversalRouterDream.State(store));
};

module Page = UniversalRouterDream.Make(Routes.App);

let render = (~context, ~serverState: Store.t, ()) =>
  <Store.Context.Provider value=serverState>
    {Page.document(
       ~context,
       ~state=serverState,
       ~serializedState=Store.serializeState(serverState.config),
       (),
     )}
  </Store.Context.Provider>;

let app = Page.app(~getServerState, ~render, ());
```

## Client-Side Integration

### Hydration Entry Point

```reason
// Index.re
let root = ReactDOM.querySelector("#root") |. Belt.Option.getExn;
let store = Store.hydrateStore();

ReactDOM.hydrateRoot(
  root,
  <Store.Context.Provider value=store>
    <Routes.App state=store />
  </Store.Context.Provider>,
);
```

### Navigation

```reason
// Inside a component
let pathname = UniversalRouter.usePathname();
let searchParams = UniversalRouter.useSearchParams();
let router = UniversalRouter.useRouter();

// Read search params reactively
let q = UniversalRouter.SearchParams.get("q", searchParams);

// Navigate with a pathname string
router.push("/about");

// Push updated search params
let handleClick = () => {
  let nextSearchParams =
    searchParams
    |> (params => UniversalRouter.SearchParams.set(params, "q", "hello"));
  router.push(pathname ++ UniversalRouter.SearchParams.toSearch(nextSearchParams));
};
```

### Link Components

```reason
// Basic link
<UniversalRouter.Link href="/about">About</UniversalRouter.Link>

// Typed route link
<UniversalRouter.RouteLink id="product" params=UniversalRouter.Params.ofList([("id", "123")])>
  Products
</UniversalRouter.RouteLink>

// Pathname-aware nav link
<UniversalRouter.NavLink href="/products" activeClassName="nav-link active">
  Products
</UniversalRouter.NavLink>
```

## API Reference

### Route Creation

#### `UniversalRouter.create`

```reason
let create: (
  ~document: document,
  ~notFound: module(Page),
  list(routeConfig),
) => router;
```

Creates a router instance with the given configuration.

**Parameters:**
- `~document`: Document configuration for SSR
- `~notFound`: 404 page module
- `list(routeConfig)`: List of route configurations

#### `UniversalRouter.Make`

```reason
module type APP = {
  type state;
  let router: UniversalRouter.t(state);
};

module Make: (App: APP) => {
  type state = App.state;
  let router: UniversalRouter.t(state);

  [@react.component]
  let make: (
    ~state: state=?,
    ~basePath: string=?,
    ~serverPathname: string=?,
    ~serverSearch: string=?,
  ) => React.element;
};
```

The component of one app, which names its router here and nowhere else.
`<UniversalRouter router …>` is the same for a router that you pass yourself, for
example in a test that has several.

#### `UniversalRouterDream.Make`

```reason
module Make: (App: UniversalRouter.APP) => {
  let app: (
    ~getServerState: serverContext(App.state) => Lwt.t(serverStateResult(App.state)),
    ~render: (~context: serverContext(App.state), ~serverState: App.state, unit) => React.element,
    ~withRenderContext: (resolvedServerState(App.state), unit => Lwt.t(unit)) => Lwt.t(unit)=?,
    unit,
  ) => app(App.state);

  let document: (
    ~context: serverContext(App.state),
    ~state: App.state,
    ~serializedState: string=?,
    ~serializedQueries: string=?,
    ~afterMain: React.element=?,
    unit,
  ) => React.element;
};
```

The server side of the same app. `document` renders the whole document for a
request, with the page in it. `~afterMain` comes after what the router's own
document has there, for example data that only one page needs.

#### `UniversalRouter.index`

```reason
let index: (
  ~id: string,
  ~page: module(Page),
  unit,
) => routeConfig;
```

Creates an index route (e.g., `/`).

#### `UniversalRouter.route`

```reason
let route: (
  ~id: string,
  ~path: string,
  ~page: module(Page),
  ~resolveTitle: titleResolver=?,
  ~resolveTitleWithState: titleResolverWithState('state)=?,
  ~resolveHeadTags: headTagsResolver=?,
  ~resolveHeadTagsWithState: headTagsResolverWithState('state)=?,
  list(routeConfig),
  unit,
) => routeConfig;
```

Creates a route with the given path pattern.

**Path patterns:**
- Static: `"about"` → `/about`
- Parameter: `"product/:id"` → `/product/123`
- Multiple: `"category/:cat/product/:id"` → `/category/food/product/456`

**Metadata Options:**
- `~resolveTitle`: Function to resolve page title from pathname/params/searchParams
- `~resolveTitleWithState`: Function to resolve title with access to app state
- `~resolveHeadTags`: Function to resolve meta tags from pathname/params/searchParams  
- `~resolveHeadTagsWithState`: Function to resolve meta tags with access to app state

**Resolver Types:**
```reason
type titleResolver = (
  ~pathname: string,
  ~params: Params.t,
  ~searchParams: SearchParams.t,
) => string;

type titleResolverWithState('state) = (
  ~pathname: string,
  ~params: Params.t,
  ~searchParams: SearchParams.t,
  ~state: 'state,
) => string;

type headTagsResolver = (
  ~pathname: string,
  ~params: Params.t,
  ~searchParams: SearchParams.t,
) => list(headTag);

type headTagsResolverWithState('state) = (
  ~pathname: string,
  ~params: Params.t,
  ~searchParams: SearchParams.t,
  ~state: 'state,
) => list(headTag);
```

#### `UniversalRouter.group`

```reason
let group: (
  ~path: string,
  ~layout: module(Layout),
  list(routeConfig),
  unit,
) => routeConfig;
```

Groups routes under a common path prefix and layout.

### Server Context

The `serverContext` type is parameterized by your application state type:

```reason
type serverContext('state) = {
  request: Dream.request,
  basePath: string,
  pathname: string,
  search: string,
  searchParams: UniversalRouter.SearchParams.t,
  params: UniversalRouter.Params.t,
  matchResult: UniversalRouter.matchResult('state),
};
```

Because `serverContext` is a concrete record, handlers can destructure needed fields directly.

## Best Practices

### Route Organization

Keep routes organized by feature:

```
src/
  Routes/
    Public.re       # Public routes (home, about, contact)
    Dashboard.re    # Dashboard routes with auth
    Admin.re        # Admin routes
  Routes.re         # Main router combining all routes
```

### Type-Safe Route IDs

Use a variant for route IDs to prevent typos:

```reason
type routeId =
  | Home
  | About
  | Product(string);

let routeIdToString = (id: routeId) =>
  switch (id) {
  | Home => "home"
  | About => "about"
  | Product(_) => "product"
  };
```

### Lazy Loading

For large applications, consider lazy loading routes:

```reason
// HomePageLazy.re
let%lazy_component make = () => {
  let%module HomePage = dynamic_import("./HomePage.re");
  <HomePage />;
};
```

### SEO and Meta Tags

Customize the document for each route:

```reason
// Page.re
let document = UniversalRouter.document(
  ~title="Product Details | My Store",
  ~meta=[|
    {"name": "description", "content": "View product details"},
    {"property": "og:title", "content": "Product Name"},
  |],
  (),
);
```

## Examples

### E-commerce Routes

See the [ecommerce demo](../demos/ecommerce/ui/src/Routes.re) for a complete example including:
- Product listing with filters
- Product detail pages
- Shopping cart
- Checkout flow
- User authentication

### Blog Routes

```reason
let router =
  UniversalRouter.create(
    ~document=UniversalRouter.document(~title="Blog", ()),
    ~notFound=(module NotFoundPage),
    [
      UniversalRouter.group(
        ~path="blog",
        ~layout=(module BlogLayout),
        [
          UniversalRouter.index(~id="blog-home", ~page=(module BlogHomePage), ()),
          UniversalRouter.route(
            ~id="blog-post",
            ~path=":slug",
            ~page=(module BlogPostPage),
            [],
            (),
          ),
          UniversalRouter.route(
            ~id="blog-category",
            ~path="category/:category",
            ~page=(module BlogCategoryPage),
            [],
            (),
          ),
        ],
        (),
      ),
    ],
  );
```

## Migration Guide

### From React Router

Key differences:
1. Routes defined in Reason/OCaml, not JSX
2. Layouts are explicit route groups
3. Server-side rendering is first-class
4. Type-safe by default

## Troubleshooting

### Routes not matching

- Check that the path pattern matches exactly (including leading `/`)
- Verify route parameters use `:paramName` syntax
- Ensure the router is mounted at the correct base path in Dream

### 404 on all routes

- Verify `Dream.get "/**"` catches all routes
- Check that `notFound` page module is correctly defined
- Ensure routes are registered in the router configuration

### Hydration mismatches

- Ensure server and client render identical route trees
- Check that route parameters are parsed consistently
- Verify no client-only logic runs during SSR

## Related Documentation

- [Dream Router Store Setup](dream-router-store-setup.md) - Complete integration guide
- [Universal Store](universal-reason-react.store.md) - State management integration
- [Dream Framework](https://github.com/aantron/dream) - Web server framework
