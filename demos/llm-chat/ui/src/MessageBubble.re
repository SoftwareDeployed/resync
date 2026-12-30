[@react.component]
let make = (~role, ~content, ~isStreaming=false) =>
  <ChatMessageView
    role
    content
    isStreaming
    className={role == "user" ? "message message--user" : "message message--assistant"}
  />;
