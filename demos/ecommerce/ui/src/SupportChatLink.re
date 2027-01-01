/* The way to the chat demo, which plays the support agent. Behind one host it
   is a sibling of the shop. On a developer's machine it has a server of its
   own. */
let href = () =>
  UniversalRouter.mountPath() == "/"
    ? Constants.llm_chat_url : UniversalRouter.publicPath("/../llm-chat/");

[@react.component]
let make = () =>
  <div className="fixed bottom-4 right-4 z-50">
    <a
      id="support-chat-link"
      href={href()}
      target="_blank"
      rel="noopener noreferrer"
      className="flex items-center gap-2 rounded-full bg-slate-700 px-4 py-3 text-sm font-medium text-white shadow-lg transition-colors hover:bg-slate-800">
      <Lucide.IconMessageCircle size=18 />
      {React.string("Support")}
    </a>
  </div>;
