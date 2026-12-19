type phase = Closed | Confirm | Saving | Failed | Ready(string);

[@melange_only]
module Browser = {
  type response;
  type clipboard;
  external fetch: (string, {. "method": string}) => Js.Promise.t(response) = "fetch";
  [@mel.get] external ok: response => bool = "ok";
  [@mel.send] external text: response => Js.Promise.t(string) = "text";
  [@mel.scope "location"] external origin: string = "origin";
  [@mel.scope "navigator"] external clipboard: Js.Nullable.t(clipboard) = "clipboard";
  [@mel.send] external writeText: (clipboard, string) => Js.Promise.t(unit) = "writeText";
};

[@melange_only]
let publish = (threadId, report) => {
  report(Saving);
  Browser.fetch(SnapshotRoutes.createPath(threadId), {"method": UniversalRouter.Endpoint.methodName(SnapshotRoutes.create)})
  |> Js.Promise.then_(response => {
       if (!Browser.ok(response)) {
         report(Failed);
         Js.Promise.resolve(());
       } else {
         Browser.text(response)
         |> Js.Promise.then_(path => {
              report(String.starts_with(path, ~prefix=UniversalRouter.publicPath("/shared/"))
                ? Ready(Browser.origin ++ path) : Failed);
              Js.Promise.resolve(());
            });
       };
     })
  |> Js.Promise.catch(_ => Js.Promise.resolve(report(Failed)))
  |> ignore;
};

[@native_only]
let publish = (_threadId, _report) => ();

[@melange_only]
let copy = (url, report) => {
  let manual = () => report("Select and copy the link above.");
  switch (Browser.clipboard->Js.Nullable.toOption) {
  | None => manual()
  | Some(clipboard) =>
    Browser.writeText(clipboard, url)
    |> Js.Promise.then_(() => Js.Promise.resolve(report("Link copied")))
    |> Js.Promise.catch(_ => Js.Promise.resolve(manual()))
    |> ignore
  };
};

[@native_only]
let copy = (_url, _report) => ();

[@react.component]
let make = (~threadId) => {
  let (phase, setPhase) = React.useState(() => Closed);
  let (notice, setNotice) = React.useState(() => "");
  let change = next => setPhase(_ => next);
  <div className="share-snapshot">
    {switch (phase) {
     | Closed => <button onClick={_ => change(Confirm)}> {React.string("Share snapshot")} </button>
     | Saving => <span role="status"> {React.string("Creating link…")} </span>
     | Confirm | Failed =>
       <>
         <p>
           {React.string("Anyone with the link can read and fork the messages saved so far. Later messages stay private. Deleting or expiring this chat disables the link, not existing forks.")}
         </p>
         {phase == Failed ? <span role="alert"> {React.string("Could not share. Check your connection and try again.")} </span> : React.null}
         <button onClick={_ => publish(threadId, change)}> {React.string("Create link")} </button>
         <button onClick={_ => change(Closed)}> {React.string("Cancel")} </button>
       </>
     | Ready(url) =>
       <>
         <input ariaLabel="Snapshot link" readOnly=true value=url />
         <button onClick={_ => copy(url, text => setNotice(_ => text))}> {React.string("Copy link")} </button>
         <a href=url target="_blank" rel="noopener noreferrer"> {React.string("View snapshot")} </a>
         <button onClick={_ => {setNotice(_ => ""); change(Closed);}}> {React.string("Done")} </button>
         <span role="status"> {React.string(notice)} </span>
       </>
     }}
  </div>;
};
