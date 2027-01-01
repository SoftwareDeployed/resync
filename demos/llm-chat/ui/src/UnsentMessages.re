/* Messages that did not reach the server, so that nobody has to write them
   again. They stay until they are closed. Opening another chat starts the page
   anew, so they are shown outside of it. */
type message = {
  id: string,
  text: string,
  isChatGone: bool,
};

let messages: ref(array(message)) = ref([||]);
let onChange = ref(() => ());
let set = next => {
  messages := next;
  (onChange^)();
};

let add = (~isChatGone, text) =>
  if (String.trim(text) != "") {
    set((messages^)->Js.Array.concat(~other=[|{id: UUID.make(), text, isChatGone}|]));
  };
let remove = id => set((messages^)->Js.Array.filter(~f=message => message.id != id));

/* From the start, because a message of an earlier visit can fail before React
   has taken over the page. */
[@melange_only]
let _listener =
  LlmChatStore.Events.listen((event: StoreEvents.store_event(LlmChatStore.action)) =>
    switch (event) {
    | ActionFailed({action: Some(SendPrompt({prompt, _})), message: reason, _}) =>
      add(~isChatGone=reason == LlmChatStore.noActiveThread, prompt)
    | _ => ()
    }
  );

[@react.component]
let make = () => {
  let (shown, setShown) = React.useState(() => [||]);
  React.useEffect0(() => {
    let show = () => setShown(_ => messages^);
    onChange := show;
    show();
    Some(() => onChange := (() => ()));
  });
  if (Array.length(shown) == 0) {
    React.null;
  } else {
    <div className="unsent-messages" id="unsent-messages" role="alert">
      {shown
       ->Js.Array.map(~f=({id, text, isChatGone}: message) =>
           <div key=id className="unsent-message">
             <strong>
               {React.string(
                  isChatGone
                    ? "This message was not sent, because its chat is gone:"
                    : "This message may not have been sent:",
                )}
             </strong>
             <p> {React.string(text)} </p>
             <button type_="button" onClick={_ => remove(id)}> {React.string("Close")} </button>
           </div>
         )
       ->React.array}
    </div>;
  };
};
