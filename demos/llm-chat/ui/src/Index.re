[@melange_only]
module Style = {
  [@mel.module "./style.css"] external sheet: unit = "default";
  let () = sheet;
};

/* Enhance the server's escaped fallback without opening the private store
   or a realtime connection on a shared page. */
[@melange_only]
module SnapshotView = {
  [@mel.get] external children: Dom.element => Js.Array.array_like(Dom.element) = "children";
  [@mel.get] external text: Dom.element => string = "textContent";
  [@mel.send] external attribute: (Dom.element, string) => Js.Null.t(string) = "getAttribute";

  let mount = node => {
    let messages =
      Js.Array.from(children(node))
      ->Js.Array.mapi(~f=(item, index) =>
          <MessageBubble
            key={string_of_int(index)}
            role={attribute(item, "data-role")->Js.Null.toOption == Some("assistant") ? "assistant" : "user"}
            content={text(item)}
          />
        )
      ->React.array;
    ReactDOM.Client.createRoot(node)->ReactDOM.Client.render(messages);
  };
};

let%melange_only _ =
  switch (ReactDOM.querySelector("#snapshot-messages"), ReactDOM.querySelector("#root")) {
  | (Some(node), _) => SnapshotView.mount(node)
  | (None, Some(domNode)) =>
    let store = LlmChatStore.hydrateStore();

    let result =
      StoreBuilder.Bootstrap.withHydratedProvider(
        ~hydrateStore=() => store,
        ~provider=LlmChatStore.Context.Provider.make,
        ~children=
          React.array([|
            <UniversalRouter key="router" router=Routes.router state=store />,
            <UnsentMessages key="unsent" />,
          |]),
      );

    ReactDOM.Client.hydrateRoot(domNode, result.element)->ignore;
  | (None, None) => Js.log("No root element found")
  };
