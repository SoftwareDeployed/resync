open Tilia.React;

[@melange_only]
let handleInputChange = (setDraft, event) => {
  let value = React.Event.Form.target(event)##value;
  setDraft(_ => value);
};

[@native_only]
let handleInputChange = (_setDraft, _event) => ();

[@melange_only]
let handleSend =
    (
      store: LlmChatStore.t,
      sendPromptMutation: UseMutation.mutation_result(LlmChatStore.send_prompt_payload),
      prompt,
      setDraft,
    ) => {
  let threadId =
    switch (store.state.current_thread_id) {
    | Some(id) => id
    | None => ""
  };
  let trimmedPrompt = String.trim(prompt);
  if (String.length(trimmedPrompt) > 0 && String.length(threadId) > 0) {
    let messageId = UUID.make();
    let assistantMessageId = UUID.make();
    let _ =
      sendPromptMutation.mutate({
        message_id: messageId,
        assistant_message_id: assistantMessageId,
        thread_id: threadId,
        prompt: trimmedPrompt,
      })
      /* UnsentMessages shows one that fails. */
      |> Js.Promise.catch(_ => Js.Promise.resolve());
    setDraft(_ => "");
  };
};

[@native_only]
let handleSend = (_store, _sendPromptMutation, _prompt, _setDraft) =>
  ();

/* The page goes to the address of a chat once that is open. */
let onThreadClick = (selectThread: string => Js.Promise.t(unit), threadId, _event) => {
  let _ = selectThread(threadId) |> Js.Promise.catch(_ => Js.Promise.resolve());
  ();
};

let onNewChatClick =
    (createThread: LlmChatStore.create_thread_payload => Js.Promise.t(unit), _event) => {
  let _ =
    createThread({id: UUID.make(), title: "New Chat"})
    |> Js.Promise.catch(_ => Js.Promise.resolve());
  ();
};

let onDeleteThread =
    (
      _router: UniversalRouter.routerApi,
      deleteThread: string => Js.Promise.t(unit),
      threadId,
      event,
    ) => {
  React.Event.Mouse.stopPropagation(event);
  React.Event.Mouse.preventDefault(event);
  let _ = deleteThread(threadId);
};

/* Leaves the open chat if the server does not have it. The list alone does not
   tell, because a new chat can be missing from it for a moment. So this asks for
   the chat, and the answer comes after everything that is still to be sent.
   While the chat is missing it asks again, after longer and longer pauses.
   Returns how to stop that. */
[@melange_only]
let leaveIfGone =
    (
      ~store: LlmChatStore.t,
      ~router: UniversalRouter.routerApi,
      ~selectThread: string => Js.Promise.t(unit),
      ~onLeave: unit => unit,
      threadId,
    ) => {
  let stopped = ref(false);
  /* Another chat can be opened before an answer has been dealt with, or before
     this asks. Asking then would bring this one back. */
  let isOpen = () => !stopped^ && store.state.current_thread_id == Some(threadId);
  /* The page opens the chat of its new address. */
  let leave = () => {
    onLeave();
    router.replace(
      switch (store.state.threads) {
      | [||] => RouteHandles.Chat.path()
      | threads => RouteHandles.Thread.path(~threadId=ThreadId.ofString(threads[0].id), ())
      },
    );
  };
  let rec ask = pause =>
    if (isOpen()) {
      let askLater = () =>
        Js.Global.setTimeout(~f=() => ask(min(2 * pause, 60000)), pause) |> ignore;
      selectThread(threadId)
      |> Js.Promise.then_(() => Js.Promise.resolve(askLater()))
      |> Js.Promise.catch(error =>
           Js.Promise.resolve(
             switch (Js.Exn.anyToExnInternal(error)) {
             | Failure(reason) when reason == LlmChatStore.noActiveThread =>
               if (isOpen()) {
                 leave();
               }
             | _ => askLater()
             },
           )
         )
      |> ignore;
    };
  ask(2000);
  () => stopped := true;
};

[@native_only]
let leaveIfGone =
    (~store as _, ~router as _, ~selectThread as _, ~onLeave as _, _threadId, ()) => ();

[@melange_only]
let handleKeyDown =
    (
      store,
      sendPromptMutation: UseMutation.mutation_result(LlmChatStore.send_prompt_payload),
      draft,
      setDraft,
      event,
    ) => {
  let key = React.Event.Keyboard.key(event);
  let shift = React.Event.Keyboard.shiftKey(event);
  if (key == "Enter" && !shift) {
    React.Event.Keyboard.preventDefault(event);
    handleSend(store, sendPromptMutation, draft, setDraft);
  };
};

[@native_only]
let handleKeyDown = (_store, _sendPromptMutation, _draft, _setDraft, _event) =>
  ();

let hasCurrentStreamAssistantMessage = (~messages, streaming: LlmChatStore.streaming_state) =>
  switch (streaming.currentStreamId) {
  | Some(streamId) =>
    messages->Js.Array.some(~f=(message: Model.Message.t) =>
      message.role == "assistant" && message.id == streamId
    )
  | None => false
  };

let isStreamingForThread = (~currentThreadId, streaming: LlmChatStore.streaming_state) =>
  switch (streaming.currentThreadId) {
  | Some(threadId) => threadId == currentThreadId && streaming.isStreaming
  | None => false
  };

let streamingTextForThread = (~currentThreadId, streaming: LlmChatStore.streaming_state) => {
  let activeText =
    switch (streaming.currentThreadId, streaming.currentStreamId) {
    | (Some(threadId), Some(streamId)) when threadId == currentThreadId =>
      streaming.activeStreams
      ->Belt.Map.String.get(streamId)
      ->Belt.Option.getWithDefault("")
    | _ => ""
    };
  if (String.length(activeText) > 0) {
    activeText;
  } else {
    switch (streaming.streamError) {
    | Some({thread_id, message}) when thread_id == currentThreadId =>
      "Error: " ++ message
    | _ => ""
    };
  };
};

let currentStreamIdForThread = (~currentThreadId, streaming: LlmChatStore.streaming_state) =>
  switch (streaming.currentThreadId, streaming.currentStreamId) {
  | (Some(threadId), Some(streamId)) when threadId == currentThreadId =>
    Some(streamId)
  | _ => None
  };

let startsWith = (~prefix, value) => {
  let prefixLength = String.length(prefix);
  String.length(value) >= prefixLength
  && String.sub(value, 0, prefixLength) == prefix;
};

let activeStreamTextForMessage = (~streaming: LlmChatStore.streaming_state, ~messageId) =>
  switch (streaming.currentStreamId) {
  | Some(streamId) when streamId == messageId =>
    streaming.activeStreams
    ->Belt.Map.String.get(streamId)
    ->Belt.Option.getWithDefault("")
  | _ => ""
  };

/* The stream is ahead of the saved message, unless the page has missed a part of it. */
let displayAssistantContent = (~message: Model.Message.t, ~streaming) => {
  let activeText = activeStreamTextForMessage(~streaming, ~messageId=message.id);
  startsWith(~prefix=message.content, activeText) ? activeText : message.content;
};

let lastQuestionId = (messages: array(Model.Message.t)) =>
  messages->Js.Array.reduce(
    ~f=
      (last, message: Model.Message.t) =>
        message.role == "user" ? Some(message.id) : last,
    ~init=None,
  );

/* When an answer ends or the connection is lost, the saved message can still be a
   part behind. Until it has caught up, the page shows what it already had of that
   answer, but never beside another one. An error stays until the next question. */
let useShownStream = (~messages, received: LlmChatStore.streaming_state) => {
  let question = lastQuestionId(messages);
  /* What was shown last, and the question that its error belongs to. */
  let last = React.useRef((received, question));
  let (kept, failed) = last.current;
  let isBehind =
    switch (received.currentStreamId) {
    | None => Option.is_none(received.streamError)
    | Some(id) =>
      kept.currentStreamId == Some(id)
      && !(received.activeStreams->Belt.Map.String.has(id))
    };
  let shown =
    if (!isBehind) {
      received;
    } else if (question == failed) {
      kept;
    } else {
      {...kept, streamError: None};
    };
  React.useEffect1(
    () => {
      let isOldError =
        Option.is_some(shown.streamError)
        && shown.streamError === kept.streamError;
      last.current = (shown, isOldError ? failed : question);
      None;
    },
    [|shown|],
  );
  shown;
};

let appendCurrentStreamMessage =
    (
      ~messages,
      ~currentThreadId,
      ~currentStreamId,
      ~hasCurrentStreamRow,
      ~streamingText,
      ~streamError: option(LlmChatStore.stream_error),
    ) =>
  switch (currentStreamId, streamError) {
  | (Some(streamId), _)
      when String.length(streamingText) > 0 && !hasCurrentStreamRow =>
    messages->Js.Array.concat(
      ~other=[|
        {
          Model.Message.id: streamId,
          thread_id: currentThreadId,
          role: "assistant",
          content: "",
        },
      |],
    )
  | (None, Some({thread_id, message}))
      when thread_id == currentThreadId && String.length(streamingText) > 0 =>
    messages->Js.Array.concat(
      ~other=[|
        {
          Model.Message.id: "stream-error-" ++ thread_id,
          thread_id: currentThreadId,
          role: "assistant",
          content:
            String.length(streamingText) > 0 ? streamingText : "Error: " ++ message,
        },
      |],
    )
  | _ => messages
  };

[@melange_only]
let messageListElement = () =>
  Webapi.Dom.document
  |> Webapi.Dom.Document.getElementById("message-list");

[@melange_only]
let scrollToBottomElement = el =>
  Webapi.Dom.Element.setScrollTop(
    el,
    float_of_int(Webapi.Dom.Element.scrollHeight(el)),
  );

[@melange_only]
let scrollToBottom = () => {
  switch (messageListElement()) {
  | Some(el) => scrollToBottomElement(el)
  | None => ()
  };
};

[@melange_only]
let isNearBottomElement = el => {
  let scrollTop = Webapi.Dom.Element.scrollTop(el);
  let scrollHeight = Webapi.Dom.Element.scrollHeight(el);
  let clientHeight = Webapi.Dom.Element.clientHeight(el);
  scrollTop +. float_of_int(clientHeight) > float_of_int(scrollHeight) -. 80.0;
};

[@melange_only]
let isNearBottom = () => {
  switch (messageListElement()) {
  | Some(el) => isNearBottomElement(el)
  | None => true
  };
};

[@native_only]
let messageListElement = () => None;

[@native_only]
let scrollToBottomElement = _el => ();

[@native_only]
let scrollToBottom = () => ();

[@native_only]
let isNearBottomElement = _el => true;

[@native_only]
let isNearBottom = () => true;

[@melange_only]
let cancelScheduledScroll = scrollRafId => {
  switch (scrollRafId^) {
  | Some(rafId) =>
    Webapi.cancelAnimationFrame(rafId);
    scrollRafId := None;
  | None => ()
  };
};

[@melange_only]
let scheduleScrollToBottom = (scrollRafId, shouldStickToBottomRef) => {
  let scrollIfSticky = () =>
    if (shouldStickToBottomRef^) {
      scrollToBottom();
    };
  cancelScheduledScroll(scrollRafId);
  scrollIfSticky();
  scrollRafId := Some(Webapi.requestCancellableAnimationFrame(_ => {
    scrollIfSticky();
    scrollRafId := Some(Webapi.requestCancellableAnimationFrame(_ => {
      scrollIfSticky();
      scrollRafId := None;
    }));
  }));
};

[@melange_only]
let useAutoScroll = (messages, isStreaming, streamingText) => {
  let shouldStickToBottomRef = React.useMemo1(() => ref(true), [||]);
  let scrollRafId = React.useMemo1(() => ref(None), [||]);

  React.useEffect0(() => {
    switch (messageListElement()) {
    | Some(el) =>
      shouldStickToBottomRef := isNearBottomElement(el);
      let onScroll = _event => {
        let shouldStick = isNearBottomElement(el);
        shouldStickToBottomRef := shouldStick;
        if (!shouldStick) {
          cancelScheduledScroll(scrollRafId);
        };
      };
      Webapi.Dom.Element.addEventListener("scroll", onScroll, el);
      /* Pin on DOM mutations while sticky: Streamdown reveals streamed content
         progressively, decoupled from store commits, so render-driven scrolls
         alone can lag behind growth by a full chunk. Scrolling in the same
         frame as the growth keeps the list pinned. */
      let observer =
        Webapi.Dom.MutationObserver.make((_records, _observer) =>
          if (shouldStickToBottomRef^) {
            scrollToBottom();
          }
        );
      Webapi.Dom.MutationObserver.observe(
        el,
        [%obj {childList: true, subtree: true, characterData: true}],
        observer,
      );
      Some(() => {
        Webapi.Dom.Element.removeEventListener("scroll", onScroll, el);
        Webapi.Dom.MutationObserver.disconnect(observer);
      });
    | None => None
    };
  });

  /* useLayoutEffect so the stick-scroll lands synchronously after the DOM
     commit (before paint); a passive effect can slip a frame behind content
     growth and briefly leave the list un-pinned during streaming. */
  React.useLayoutEffect3(
    () => {
      if (shouldStickToBottomRef^) {
        scheduleScrollToBottom(scrollRafId, shouldStickToBottomRef);
      };
      None;
    },
    (messages, isStreaming, streamingText),
  );
};

[@native_only]
let useAutoScroll = (_messages, _isStreaming, _streamingText) => ();

type connectionBanner = {
  disconnected: bool,
  pendingActions: int,
};

[@melange_only]
let useConnectionBanner = () => {
  let statusValue = LlmChatStore.Hooks.useConnectionStatus();
  let (hasConnectedOnce, setHasConnectedOnce) = React.useState(() => false);
  let (graceElapsed, setGraceElapsed) = React.useState(() => false);
  React.useEffect0(() => {
    switch (statusValue.connection) {
    | Open when !hasConnectedOnce => setHasConnectedOnce(_ => true)
    | _ => ()
    };
    None;
  });
  React.useEffect0(() => {
    let timerId =
      Js.Global.setTimeout(~f=() => setGraceElapsed(_ => true), 2500);
    Some(() => Js.Global.clearTimeout(timerId));
  });
  let disconnected =
    switch (statusValue.connection) {
    | Open => false
    /* Before the first successful open, only complain once the initial
       connection grace window has passed (avoids flashing on page load). */
    | WaitingForOpen => hasConnectedOnce || graceElapsed
    | NotApplicable => graceElapsed && !hasConnectedOnce
    };
  Some({disconnected, pendingActions: statusValue.pendingActions});
};

[@native_only]
let useConnectionBanner = () => None;

module ConnectionBanner = {
  [@react.component]
  let make = (~state: option(connectionBanner)) =>
    switch (state) {
    | Some({disconnected: true, pendingActions}) =>
      <div className="connection-banner" id="connection-banner">
        {React.string(
           pendingActions > 0
             ? {js|You're offline — |js}
               ++ string_of_int(pendingActions)
               ++ " message(s) queued. They'll send automatically when the connection returns."
             : {js|Connection lost — reconnecting…|js},
         )}
      </div>;
    | _ => React.null;
    };
};

module View = {
  [@react.component]
  let make =
    leaf((~addressId: string) => {
      useTilia();
      module Hooks = LlmChatStore.Hooks;
      open Hooks;
      let store = LlmChatStore.Context.useStore();
      let router = UniversalRouter.useRouter();
      let (draft, setDraft) = React.useState(() => "");
      let latestDraft = React.useRef("");
      latestDraft.current = draft;
      let sendPromptMutation =
        useMutationResult((module LlmChatStore.Mutations.SendPrompt), ());
      let createThread =
        useMutation((module LlmChatStore.Mutations.CreateNewThread), ());
      let selectThread =
        useMutation((module LlmChatStore.Mutations.SelectThread), ());
      let deleteThread =
        useMutation((module LlmChatStore.Mutations.DeleteThread), ());

      let messages = store.state.messages;
      let threads = store.state.threads;
      let currentThreadId = Option.value(store.state.current_thread_id, ~default="");
      let isInList = id =>
        threads->Js.Array.some(~f=(thread: Model.Thread.t) => thread.id == id);
      let isListed = isInList(currentThreadId);
      let received = useStreaming();
      let streaming = useShownStream(~messages, received);
      let streamingText = streamingTextForThread(~currentThreadId, streaming);
      let currentStreamId =
        currentStreamIdForThread(~currentThreadId, streaming);
      let hasCurrentStreamRow =
        hasCurrentStreamAssistantMessage(~messages, streaming);
      let isStreaming = isStreamingForThread(~currentThreadId, received);
      let connectionBanner = useConnectionBanner();
      let renderedMessages =
        appendCurrentStreamMessage(
          ~messages,
          ~currentThreadId,
          ~currentStreamId,
          ~hasCurrentStreamRow,
          ~streamingText,
          ~streamError=streaming.streamError,
        );

      /* The page is mounted anew for every address, and by itself it goes only to the
         one of the open chat. So if the address names another one at first, somebody
         has gone back or forward, or the page has left a chat that is gone. */
      let isNew = React.useRef(true);
      /* Whether the open chat was missing from the list before the last change. */
      let wasMissing = React.useRef(false);
      React.useEffect1(
        () => {
          setDraft(_ => "");
          let openId = Option.value(store.state.current_thread_id, ~default="");
          if (openId != addressId) {
            if (isNew.current && isInList(addressId)) {
              selectThread(addressId)
              |> Js.Promise.catch(_ => Js.Promise.resolve())
              |> ignore;
            } else {
              /* A chat that is gone leaves no entry to go back to, but one that was
                 only missing from the list does. If no chat is open, it is gone. */
              let go =
                openId != "" && (isInList(addressId) || wasMissing.current)
                  ? router.push : router.replace;
              go(
                openId == ""
                  ? RouteHandles.Chat.path()
                  : RouteHandles.Thread.path(~threadId=ThreadId.ofString(openId), ()),
              );
            };
          };
          isNew.current = false;
          let rafId = Webapi.requestCancellableAnimationFrame(_ => {
            scrollToBottom();
          });
          Some(() => Webapi.cancelAnimationFrame(rafId));
        },
        [|currentThreadId|],
      );

      /* The server goes on naming a chat that is gone, because it cannot tell
         one from a chat that is not saved yet. */
      React.useEffect2(
        () => {
          wasMissing.current = !isListed && currentThreadId != "";
          if (wasMissing.current) {
            Some(
              leaveIfGone(
                ~store,
                ~router,
                ~selectThread,
                ~onLeave=() => UnsentMessages.add(~isChatGone=true, latestDraft.current),
                currentThreadId,
              ),
            );
          } else {
            None;
          };
        },
        (currentThreadId, isListed),
      );

      useAutoScroll(messages, isStreaming, streamingText);

      <>
        <ConnectionBanner state={connectionBanner} />
        <div className="chat-layout">
        <div className="thread-sidebar" id="thread-list">
          <button
            className="new-thread-button"
            id="new-thread-button"
            onClick={event => onNewChatClick(createThread, event)}>
            {React.string("New Chat")}
          </button>
          {threads
           ->Js.Array.map(~f=(thread: Model.Thread.t) => {
               let isActive =
                 switch (store.state.current_thread_id) {
                 | Some(currentId) => currentId == thread.id
                 | None => false
                 };
               <div
                 key={thread.id}
                 className={
                   "thread-item" ++ (isActive ? " thread-item--active" : "")
                 }
                 id={"thread-item-" ++ thread.id}
                 onClick={event => onThreadClick(selectThread, thread.id, event)}>
                 <span className="thread-item-title">
                   {React.string(thread.title)}
                 </span>
                  <button
                    id={"delete-thread-" ++ thread.id}
                    className="thread-delete-button"
                    onClick={event =>
                      onDeleteThread(router, deleteThread, thread.id, event)
                    }>
                    <Lucide.IconTrash size=14 />
                  </button>
               </div>;
             })
           ->React.array}
        </div>
        <div className="chat-main">
          {currentThreadId != "" && Array.length(messages) > 0 && !isStreaming
             ? <ShareSnapshot key=currentThreadId threadId=currentThreadId />
             : React.null}
          <div className="message-list" id="message-list">
            {
              if (currentThreadId == "") {
                /* The last chat is gone, and the start page comes next. */
                React.null;
              } else if (
                Array.length(messages) == 0
                && String.length(streamingText) == 0
              ) {
                <div className="empty-state" id="empty-thread-state">
                  {React.string("Send a message to start the conversation.")}
                </div>;
              } else {
                renderedMessages->Js.Array.map(~f=(message: Model.Message.t) => {
                  let isLastMessage = {
                    let len = Array.length(renderedMessages);
                    len > 0 && renderedMessages[len - 1].id == message.id;
                  };
                  let content =
                    if (message.role == "assistant") {
                      displayAssistantContent(~message, ~streaming);
                    } else {
                      message.content;
                    };
                  <MessageBubble
                    key={message.id}
                    role={message.role}
                    content
                    isStreaming={isStreaming && isLastMessage}
                  />;
                })
                ->React.array;
              }
            }
          </div>
          {String.length(currentThreadId) > 0
             ? <div className="chat-input-area">
                  <textarea
                    value=draft
                    placeholder="Type a message..."
                    id="prompt-input"
                    onChange={event => handleInputChange(setDraft, event)}
                    onKeyDown={
                      event =>
                        handleKeyDown(
                          store,
                          sendPromptMutation,
                          draft,
                          setDraft,
                          event,
                        )
                    }
                    rows=1
                  />
                  <button
                    id="send-button"
                    disabled={isStreaming || sendPromptMutation.loading}
                    onClick={_ =>
                      handleSend(
                        store,
                        sendPromptMutation,
                        draft,
                        setDraft,
                      )
                    }>
                    {React.string("Send")}
                  </button>
               </div>
             : React.null}
        </div>
      </div>
      </>;
    });
};

let make = (~params, ~searchParams as _, ()) =>
  <View
    addressId={Option.value(UniversalRouter.Params.find("threadId", params), ~default="")}
  />;
