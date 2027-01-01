[@melange_only]
module Style = {
  [@mel.module "./style.css"] external sheet: unit = "default";
  let () = sheet;
};

let rootElement = ReactDOM.querySelector("#root");

let%melange_only _ =
  switch (rootElement) {
  | Some(domNode) =>
    let store = Store.hydrateStore();
    let cartStore = CartStore.hydrateStore();
    let order = PlacedOrder.hydrate();
    let state: Routes.pageState = {store, order};

    /* The order has used up the cart. Its page does not do this itself, because
       a visitor can come back to it with a new cart. */
    if (Option.is_some(order)) {
      CartStore.clear();
    };

    let appWithProvider =
      React.createElement(
        Store.Context.Provider.make,
        {
          "value": store,
          "children":
            React.createElement(
              CartStore.Context.Provider.make,
              {
                "value": cartStore,
                "children":
                  React.createElement(
                    PlacedOrder.Context.Provider.make,
                    {
                      "value": order,
                      "children": <UniversalRouter router=Routes.router state />,
                    },
                  ),
              },
            ),
        },
      );

    ReactDOM.Client.hydrateRoot(domNode, appWithProvider)->ignore;
  | None => Js.log("No root element found")
  };
