[@melange_only]
module Browser = {
  type clipboard;
  [@mel.scope "navigator"] external clipboard: Js.Nullable.t(clipboard) = "clipboard";
  [@mel.send] external writeText: (clipboard, string) => Js.Promise.t(unit) = "writeText";
  external setTimeout: (unit => unit, int) => int = "setTimeout";
  external clearTimeout: int => unit = "clearTimeout";
  type options = {block: string};
  [@mel.send] external scrollIntoView: (Dom.element, options) => unit = "scrollIntoView";
};

[@melange_only]
let afterAction = advance => {
  let id = Browser.setTimeout(advance, 1500);
  Some(() => Browser.clearTimeout(id));
};

[@native_only]
let afterAction = _ => None;

[@melange_only]
let reveal = selector =>
  switch (ReactDOM.querySelector(selector)) {
  | Some(node) => Browser.scrollIntoView(node, {block: "nearest"})
  | None => ()
  };

[@native_only]
let reveal = _selector => ();

let showHistory = () => reveal(".rr-replay");
let showActions = () => reveal(".action-dock");

[@melange_only]
let inputValue = event => React.Event.Form.target(event)##value;

[@native_only]
let inputValue = _event => "";

/* At rail size an index is easier to read than a scaled full card face. */
let cardIndex = (index, card: PokerTypes.card) => {
  let red = card.suit == PokerTypes.Diamonds || card.suit == PokerTypes.Hearts;
  <span key={string_of_int(index)} role="img" ariaLabel={PokerHand.cardName(card)}
    className={red ? "rr-index rr-red" : "rr-index"}>
    {React.string(PokerHand.rankLabel(card.rank))}
    <svg viewBox="-22 -22 44 44" ariaHidden=true>
      <path fill="currentColor" d={PokerCard.suitPath(card.suit)} />
    </svg>
  </span>;
};

let percentage = value => {
  let tenths = int_of_float(value *. 10. +. 0.5);
  string_of_int(tenths / 10) ++ "." ++ string_of_int(tenths mod 10) ++ "%";
};

let seats = (frame: PokerArchive.frame, pockets, equity: option(PokerEquity.t)) =>
  <div className="rr-seats">
    {Array.init(Array.length(frame.players), i => {
       let player = frame.players[i];
       let next = frame.currentPlayer == Some(i);
       let status = next ? "To act" : player.busted ? "Out" : player.folded ? "Folded"
         : player.lastAction == "" ? string_of_int(player.chips) ++ " chips" : player.lastAction;
       player.name == "" ? React.null :
       <div key={string_of_int(i)} className={next ? "rr-player rr-next" : "rr-player"}>
         <div>
           <strong> {React.string(player.name)} </strong>
           <span> {React.string(status)} </span>
         </div>
         <span className="rr-pocket">
           {switch (pockets[i]) {
            | Some((first, second)) => <> {cardIndex(0, first)} {cardIndex(1, second)} </>
            | None => React.string(player.busted ? "Out" : "Hidden")
            }}
         </span>
         <strong className="rr-percent">
           {switch (equity) {
            | Some(odds) when pockets[i] != None && !player.folded && !player.busted =>
              React.string(percentage(odds.percent[i]))
            | _ => React.null
            }}
         </strong>
       </div>;
     })->React.array}
    {switch (equity) {
     | Some(odds) =>
       <p>
         {React.string(
            (odds.unknown ? "Estimated showdown equity vs. random hidden hands. "
              : odds.estimated ? "Estimated showdown equity. " : "Exact showdown equity. ")
            ++ "Ties split; side pots excluded."
          )}
       </p>
     | None => React.null
     }}
  </div>;

[@melange_only]
let copyUuid = (uuid, report) => {
  let manual = () => report("Select the UUID and copy it manually.");
  try {
    switch (Browser.clipboard->Js.Nullable.toOption) {
    | None => manual()
    | Some(clipboard) =>
      Browser.writeText(clipboard, uuid)
      |> Js.Promise.then_(() => Js.Promise.resolve(report("Copied")))
      |> Js.Promise.catch(_ => Js.Promise.resolve(manual()))
      |> ignore
    };
  } {
  | _ => manual()
  };
};

[@native_only]
let copyUuid = (_uuid, _report) => ();

module HandId = {
  [@react.component]
  let make = (~uuid) => {
    let (status, setStatus) = React.useState(() => "");
    <div className="rr-hand-id">
      <div className="rr-line">
        <span> {React.string("Hand UUID")} </span>
        <span role="status"> {React.string(status)} </span>
        <button type_="button" ariaLabel="Copy hand UUID"
          onClick={_ => copyUuid(uuid, message => setStatus(_ => message))}>
          {React.string("Copy")}
        </button>
      </div>
      <code> {React.string(uuid)} </code>
    </div>;
  };
};

module Review = {
  [@react.component]
  let make = (~hand: PokerArchive.hand, ~myTurn, ~close) => {
    let ((step, playing), setPlayback) = React.useState(() => (0, false));
    let last = Array.length(hand.frames) - 1;
    let frame = hand.frames[step];
    React.useEffect0(() => {showHistory(); None});
    let odds = React.useMemo2(() => PokerArchive.equity(hand, step), (hand, step));
    let seek = index => setPlayback(_ => (max(0, min(index, last)), false));
    /* A seek, pause or unmount cancels the single pending advance. Live
       game updates don't change the playback cadence. */
    React.useEffect2(() => {
      playing ? afterAction(() => setPlayback(current =>
        current == (step, true) ? (step + 1, step + 1 < last) : current
      )) : None;
    }, (step, playing));
    let street = PokerEngine.streetName(frame.street);
    <>
      <div className="rr-line">
        <button type_="button" autoFocus=true onClick={_ => close()}> {React.string("History")} </button>
        <h2> {React.string("Replay #" ++ string_of_int(hand.summary.number))} </h2>
      </div>
      {switch (hand.summary.uuid) {
       | Some(uuid) => <HandId uuid />
       | None => React.null
       }}
      <div role="status" className="rr-notice">
        {myTurn
           ? <button type_="button" onClick={_ => {close(); showActions()}}>
               {React.string("Your turn: return to live table")}
             </button>
           : React.string("The live table continues during replay.")}
      </div>
      <div className="rr-felt">
        <div className="rr-line">
          <strong> {React.string(street)} </strong>
          <strong> {React.string("Pot " ++ string_of_int(frame.pot))} </strong>
        </div>
        <div className="rr-board" role="group" ariaLabel="Replay board">
          {Array.init(5, i =>
             i < Array.length(frame.board) ? cardIndex(i, frame.board[i])
             : <span key={string_of_int(i)} ariaHidden=true className="rr-empty" />
           )->React.array}
        </div>
      </div>
      <div className="rr-streets" role="group" ariaLabel="Jump to street">
        {Array.init(last + 1, i => {
           let target = hand.frames[i].street;
           i > 0 && target == hand.frames[i - 1].street ? React.null :
             <button key={string_of_int(i)} type_="button" ariaPressed={string_of_bool(target == frame.street)}
               onClick={_ => seek(i)}>
               {React.string(PokerEngine.streetName(target))}
             </button>;
         })->React.array}
      </div>
      <div className="rr-current" role="status" ariaAtomic=true>
        <span> {React.string(string_of_int(step + 1) ++ " / " ++ string_of_int(last + 1))} </span>
        <strong> {React.string(frame.label)} </strong>
      </div>
      {switch (frame.decision) {
       | Some(jev) =>
         <p className="rr-jev">
           {React.string("Jev (" ++ jev.model ++ ") chose " ++ jev.choice ++
             switch (jev.adjustment) {
             | Some(reason) => ". Adjusted by " ++ reason ++ "."
             | None => "."
             })}
         </p>
       | None => React.null
       }}
      <input type_="range" ariaLabel="Replay action" min="1" max={string_of_int(last + 1)}
        value={string_of_int(step + 1)} disabled={last == 0}
        onChange={event => switch (int_of_string_opt(inputValue(event))) {
          | Some(value) => seek(value - 1)
          | None => ()
          }} />
      <div className="rr-controls">
        <button type_="button" ariaLabel="Previous action" disabled={step == 0} onClick={_ => seek(step - 1)}>
          {React.string("Prev")}
        </button>
        <button type_="button" disabled={last == 0}
          onClick={_ => setPlayback(_ => (step == last ? 0 : step, !playing))}>
          {React.string(playing ? "Pause" : step == last ? "Replay" : "Play")}
        </button>
        <button type_="button" ariaLabel="Next action" disabled={step == last} onClick={_ => seek(step + 1)}>
          {React.string("Next")}
        </button>
      </div>
      {seats(frame, hand.pockets, odds)}
      <details className="rr-actions">
        <summary> {React.string("Full action log")} </summary>
        <ol className="rr-log">
          {Array.init(last + 1, i =>
             <li key={string_of_int(i)}>
               <button type_="button" ariaPressed={string_of_bool(step == i)} onClick={_ => seek(i)}>
                 {React.string(hand.frames[i].label)}
               </button>
             </li>
           )->React.array}
        </ol>
      </details>
    </>;
  };
};

/* Keyed by hand number, not list position. A new deal doesn't refetch or
   reset playback. Closing the review invalidates even a late remote reply. */
module Selected = {
  [@react.component]
  let make = (~number, ~read: PokerArchive.read, ~close, ~myTurn) => {
    let (response, setResponse) = React.useState(() => None);
    React.useEffect0(() => {
      let active = ref(true);
      let cancel = read(number, result => {
        if (active^) {setResponse(_ => Some(result))};
      });
      Some(() => {active := false; cancel()});
    });
    switch (response) {
    | Some(Ok(hand)) when hand.summary.number == number && Array.length(hand.frames) > 0 =>
      <Review hand myTurn close />
    | _ =>
      <>
        <button type_="button" onClick={_ => close()}> {React.string("History")} </button>
        <p role="status">
          {React.string(response == None ? "Loading hand..." : "This hand is unavailable.")}
        </p>
      </>
    };
  };
};

[@react.component]
let make = (~source: PokerArchive.source, ~handNumber: int, ~actions: array(string), ~myTurn: bool) => {
  let (selected, setSelected) = React.useState(() => None);
  let close = () => setSelected(_ => None);
  let empty = Array.length(source.summaries) == 0;
  React.useEffect1(() => {
    if (empty) {close()};
    None;
  }, [|empty|]);
  <section className="rail-card rr-replay" ariaLabel="Hand history and replay">
    {switch (selected) {
     | Some(number) when !empty =>
       <Selected key={string_of_int(number)} number read=source.read myTurn close />
     | _ =>
       <>
         <div className="rr-line">
           <h2> {React.string("Hand history")} </h2>
           <span> {React.string("Latest first")} </span>
         </div>
         {handNumber == 0 ? React.null :
            <>
              <span className="eyebrow"> {React.string("ACTION LOG / HAND #" ++ string_of_int(handNumber))} </span>
              <ol key={string_of_int(handNumber)} className="rr-log" tabIndex={0} ariaLabel="Current hand actions">
                {Array.init(Array.length(actions), i =>
                   <li key={string_of_int(i)}> {React.string(actions[i])} </li>
                 )->React.array}
              </ol>
            </>}
         <span className="eyebrow"> {React.string("RECENT HANDS")} </span>
         {empty ? <p> {React.string("Completed hands will appear here for replay.")} </p> :
            <ol className="rr-hands" ariaLabel="Completed hands">
              {source.summaries->Js.Array.map(~f=(hand: PokerArchive.summary) =>
                 <li key={string_of_int(hand.number)}>
                   <button type_="button" onClick={_ => setSelected(_ => Some(hand.number))}>
                     <span className="rr-line">
                       <strong> {React.string("Hand #" ++ string_of_int(hand.number))} </strong>
                       <span> {React.string("Pot " ++ string_of_int(hand.pot))} </span>
                       <strong> {React.string("Replay")} </strong>
                     </span>
                     <span> {React.string(hand.result)} </span>
                   </button>
                 </li>
               )->React.array}
            </ol>}
       </>
     }}
  </section>;
};
