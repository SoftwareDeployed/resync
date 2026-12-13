[@melange_only]
module Style = {
  [@mel.module "./style.css"] external sheet: unit = "default";
  let () = sheet;
};

let root =
  switch (ReactDOM.querySelector("#root")) {
  | Some(el) => el
  | None => failwith("No root element found")
  };

let store = TodoStore.hydrateStore();

let app =
  React.createElement(
    TodoStore.Context.Provider.make,
    {
      "value": store,
      "children": <UniversalRouter router=Routes.router state=store />,
    },
  );

ReactDOM.Client.hydrateRoot(root, app) |. ignore;
