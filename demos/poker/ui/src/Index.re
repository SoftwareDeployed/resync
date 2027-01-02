let rootElement = ReactDOM.querySelector("#root");

let%melange_only _ =
  switch (rootElement) {
  | Some(root) =>
    ReactDOM.Client.hydrateRoot(root, <Routes.App state=() />)
    ->ignore
  | None => Js.Console.error("[Poker] No root element found")
  };
