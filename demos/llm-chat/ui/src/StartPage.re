/* The two Reacts spell these attributes differently. */
[@melange_only]
let postTo = (url, children) => <form method="post" action=url> children </form>;
[@native_only]
let postTo = (url, children) => <form method_="post" action={`String(url)}> children </form>;

/* The way in for somebody without a chat. It is a form, so it also works
   before the script has loaded, and only pressing the button makes a guest. */
let make = (~params as _, ~searchParams as _, ()) =>
  <main className="start-page" id="start-page">
    <h1> {React.string("LLM Chat")} </h1>
    <p>
      {React.string(
         "Talk to a language model. Only this browser can open your chats, unless you share a link to a copy.",
       )}
    </p>
    {postTo(
       RouteHandles.StartChat.href(),
       <button id="start-chatting" type_="submit"> {React.string("Start chatting")} </button>,
     )}
  </main>;
