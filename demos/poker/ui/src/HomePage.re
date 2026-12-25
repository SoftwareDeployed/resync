open PokerTypes;

[@melange_only]
let inputValue = event => React.Event.Form.target(event)##value;

[@native_only]
let inputValue = _event => "";

[@melange_only]
let rangeStep = 1.0;

[@native_only]
let rangeStep = "1";

[@melange_only]
module Invite = {
  type clipboard;
  type input;
  [@mel.scope "navigator"] external clipboard: Js.Nullable.t(clipboard) = "clipboard";
  [@mel.send] external writeText: (clipboard, string) => Js.Promise.t(unit) = "writeText";
  [@mel.scope "document"] external getInput: string => Js.Null.t(input) = "getElementById";
  [@mel.send] external select: input => unit = "select";
};

[@melange_only]
let copyInvite = (url, report) => {
  let manual = () => {
    switch (Invite.getInput("table-invite")->Js.Null.toOption) {
    | Some(field) => Invite.select(field)
    | None => ()
    };
    report("Link selected. Copy it to share.");
  };
  switch (Invite.clipboard->Js.Nullable.toOption) {
  | None => manual()
  | Some(clipboard) =>
    Invite.writeText(clipboard, url)
    |> Js.Promise.then_(() => Js.Promise.resolve(report("Link copied")))
    |> Js.Promise.catch(_ => Js.Promise.resolve(manual()))
    |> ignore
  };
};

[@native_only]
let copyInvite = (_url, _report) => ();

let clamp = (low, high, value) => max(low, min(high, value));

type opponentMode =
  | JevMode
  | LocalMode;

type jevStatus =
  | Checking
  | Unavailable
  | Available(string, bool);

type jevLogEntry = {
  id: int,
  seat: int,
  handNumber: int,
  street: street,
  actionLabel: string,
  decision: PokerStreamClient.decision,
};

type connectionState =
  | Connecting
  | Restoring
  | Connected
  | Disconnected(string);

let percent = value => string_of_int(int_of_float(value *. 100.0 +. 0.5));

[@react.component]
let make = () => {
  let (confirmed, setConfirmed) = React.useState(() => false);
  let (game, setGame) = React.useState(() => PokerEngine.createGame());
  PokerCard.useMotion(game);
  let (room, setRoom) = React.useState(() => PokerStreamClient.solo);
  let (history, setHistory) = React.useState(() => PokerHistory.empty);
  let (remote, setRemote) = React.useState(() => (None: option(PokerArchive.source)));
  let archive = React.useMemo2(() => switch (remote) {
    | Some(source) => source
    | None => PokerArchive.memory(history.hands)
  }, (remote, history.hands));
  let (reviewingBust, setReviewingBust) = React.useState(() => false);
  let liveOdds = React.useMemo2(
    () => PokerHistory.liveEquity(game, room.faceUpSeats), (game, room.faceUpSeats),
  );
  let shared = room.players > 0;
  let sittingOut = index => Array.exists(i => i == index, room.sittingOut);
  let away = sittingOut(PokerEngine.humanIndex);
  let owesBlinds = away && room.missedBlinds > 0;
  let waitingForBlind = room.blindChoice == "wait";
  let postingBlinds = room.blindChoice == "post";
  let postAmount = min(room.missedBlinds, game.players[0].chips);
  let (clock, setClock) = React.useState(() => (None: option(PokerStreamClient.clock)));
  let (alerts, setAlerts) = React.useState(() => true);
  let (copyStatus, setCopyStatus) = React.useState(() => "");
  let (betTarget, setBetTarget) = React.useState(() => PokerEngine.bigBlindAmount);
  let (message, setMessage) = React.useState(() => "");
  let (opponentMode, setOpponentMode) = React.useState(() => JevMode);
  let (jevStatus, setJevStatus) = React.useState(() => Checking);
  let (jevLog, setJevLog) = React.useState(() => [||]);
  let (soundEnabled, setSoundEnabled) = React.useState(() => false);
  let (connectionState, setConnectionState) = React.useState(() => Connecting);
  let (thinkingSeat, setThinkingSeat) = React.useState(() => None);
  let gameRef = React.useRef(game);
  let streamRef = React.useRef(None);
  let jevLogId = React.useRef(0);
  let pendingJev = React.useRef(None: option(PokerArchive.jev));
  let soundEnabledRef = React.useRef(false);
  gameRef.current = game;

  let playSound = cue =>
    if (soundEnabledRef.current) {
      PokerSound.play(cue);
    };
  let playDealSounds = () => {
    playSound(PokerSound.Shuffle);
    playSound(PokerSound.Deal);
  };
  let hasPrefix = (prefix, value) =>
    String.length(value) >= String.length(prefix)
    && String.sub(value, 0, String.length(prefix)) == prefix;
  let playStreamedTransition = (current: game, next: game) => {
    if (next.handNumber > current.handNumber) {
      playDealSounds();
    } else if (next.handNumber == current.handNumber) {
      next.players->Js.Array.forEach(~f=player => {
        let before = current.players[player.id].lastAction;
        let after = player.lastAction;
        if (before != after) {
          if (hasPrefix("Fold", after)) {
            playSound(PokerSound.Fold);
          } else if (
            hasPrefix("Call", after)
            || hasPrefix("Bet", after)
            || hasPrefix("Raise", after)
            || hasPrefix("All-in", after)
          ) {
            playSound(PokerSound.Chips);
          };
        };
      });
      if (Array.length(next.board) > Array.length(current.board)) {
        playSound(PokerSound.Deal);
      };
      if (next.handOver && !current.handOver) {
        playSound(PokerSound.Win);
      };
    };
  };
  let toggleSound = () => {
    let nextEnabled = !soundEnabledRef.current;
    soundEnabledRef.current = nextEnabled;
    PokerSound.setEnabled(nextEnabled);
    setSoundEnabled(_ => nextEnabled);
  };
  let logJevDecision = (seat, handNumber, street, actionLabel, decision) => {
    let id = jevLogId.current + 1;
    jevLogId.current = id;
    let entry = {id, seat, handNumber, street, actionLabel, decision};
    setJevLog(currentEntries => {
      let entries = Js.Array.concat(~other=currentEntries, [|entry|]);
      Js.Array.slice(~start=0, ~end_=min(8, Array.length(entries)), entries);
    });
  };

  let options = PokerEngine.legalOptions(game, PokerEngine.humanIndex);
  let sizingMin = game.currentBet == 0 ? options.minBet : options.minRaiseTo;
  let sizingMax = game.currentBet == 0 ? options.maxBet : options.maxRaiseTo;
  let canSize = (options.canBet || options.canRaise) && sizingMax >= sizingMin;
  let sizingTarget = canSize ? clamp(sizingMin, sizingMax, betTarget) : sizingMin;
  let pot = PokerEngine.potTotal(game);

  React.useEffect0(() => {
    let persistent = ref(false);
    let stream =
      PokerDriver.connect({
        phase: phase => switch (phase) {
        | Connecting => {
            setConfirmed(_ => false);
            setConnectionState(_ => Connecting);
            setRemote(_ => None);
            setHistory(_ => PokerHistory.empty);
            pendingJev.current = None;
            setJevLog(_ => [||]);
            setMessage(_ => "");
          }
        | Restoring => setConnectionState(_ => Restoring)
        | Playable => setConnectionState(_ => Connected)
        | Disconnected(reason) | Expired(reason) =>
          let message = switch (reason) {
          | "idle" => "Disconnected after 10 minutes of inactivity. Reconnect to play again."
          | "busy" => "This seat is active in another tab. Close it before reconnecting."
          | "revoked" => "This seat is no longer available. Reconnect for a new table."
          | "invalid_attach" | "denied" => "Invalid table link. Ask the host for a new invite."
          | "timeout" | "transport" | "resync" | "replaced" => "Disconnected from the table. Reconnect to continue."
          | reason => reason
          };
          setConnectionState(_ => Disconnected(message));
          setClock(_ => None);
          setThinkingSeat(_ => None);
          setMessage(_ => message);
        },
        state: (next, nextRoom: PokerStreamClient.room) => {
          setConfirmed(_ => true);
          let current = gameRef.current;
          setRoom(_ => nextRoom);
          let jev = nextRoom.players == 0 ? pendingJev.current : None;
          pendingJev.current = None;
          if (!persistent^) {
            setHistory(previous => PokerHistory.record(~jev?, previous, next, nextRoom.faceUpSeats));
          };
          if (next.handNumber == 0) {setReviewingBust(_ => false)};
          if (nextRoom.players > 0 || next.handNumber == 0) {
            setMessage(_ => "");
          };
          if (nextRoom.players == 0 || next.handNumber > 0) {
            setCopyStatus(_ => "");
          };
          playStreamedTransition(current, next);
          gameRef.current = next;
          setGame(_ => next);
          setThinkingSeat(_ => None);
          if (next.handNumber > current.handNumber) {
            setMessage(_ => "");
          };
          if (next.handNumber == 0 && current.handNumber != 0) {
            setJevLog(_ => [||]);
            jevLogId.current = 0;
            setBetTarget(_ => PokerEngine.bigBlindAmount);
          };
        },
        clock: value => setClock(_ => value),
        archive: source => setRemote(_ => Some(source)),
        status: (status: PokerStreamClient.status) => {
          persistent := status.persistent;
          setJevStatus(_ => status.available ? Available(status.model, status.showJevDecisions) : Unavailable);
          setOpponentMode(_ => status.opponentMode == "jev" ? JevMode : LocalMode);
          setThinkingSeat(_ => None);
        },
        thinking: seat => setThinkingSeat(_ => Some(seat)),
        decision: (event: PokerStreamClient.jevDecision) => {
          if (!persistent^) {pendingJev.current = Some(PokerStreamClient.archiveDecision(event))};
          logJevDecision(event.seat, event.handNumber, event.street, event.actionLabel, event.decision);
          setMessage(_ => "");
        },
        notice: error => setMessage(_ => error),
      });
    streamRef.current = Some(stream);
    Some(
      () => {
        stream.close();
        streamRef.current = None;
      },
    );
  });

  React.useEffect1(
    () => {
      if (canSize) {
        setBetTarget(_ => sizingMin);
      };
      None;
    },
    [|game|],
  );

  let withDriver = send =>
    switch (streamRef.current) {
    | Some(stream) => send(stream)
    | None => setMessage(_ => "Disconnected from the table. Reload to reconnect.")
    };

  let sendIntent = intent => withDriver(driver => driver.send(intent));
  let reconnect = () => withDriver(driver => driver.reconnect());

  let deal = () => {
    setMessage(_ => "");
    sendIntent(PokerIntent.deal());
  };

  let restart = () => {
    setMessage(_ => "");
    setJevLog(_ => [||]);
    jevLogId.current = 0;
    setBetTarget(_ => PokerEngine.bigBlindAmount);
    sendIntent(PokerIntent.restart());
  };

  let act = action => {
    setMessage(_ => "");
    sendIntent(PokerIntent.act(action));
  };

  let selectMode = mode => {
    setMessage(_ => "");
    sendIntent(PokerIntent.selectMode(mode == JevMode ? "jev" : "local"));
  };

  let status =
    switch (connectionState) {
    | Disconnected(reason) => reason
    | Connecting => "Connecting to the table stream..."
    | Restoring => "Restoring the table..."
    | Connected =>
      if (owesBlinds) {
        if (waitingForBlind) {
          "Waiting for your big blind. You can still choose to post.";
        } else if (postingBlinds) {
          "Posting on the next eligible deal. No chips taken until then.";
        } else if (postAmount > PokerEngine.bigBlindAmount) {
          "Missed both blinds. " ++ string_of_int(PokerEngine.bigBlindAmount)
          ++ " counts as a bet; the rest goes to the pot.";
        } else {
          "Missed a blind. Wait for your big blind or post to play sooner.";
        };
      } else if (away) {
        /* React escapes the apostrophe in HTML; client text nodes take ASCII, not entity markup. */
        "Sitting out. You'll disconnect after 10 minutes of inactivity.";
      } else if (game.handNumber == 0) {
        if (!shared) {
          "Deal to play against five computer opponents, or start a private table.";
        } else if (room.players == 1) {
          "Share your invite link. You need one more player to deal.";
        } else if (room.host) {
          "Deal when everyone is seated. New players can only join in the lobby.";
        } else {
          "You're seated. Waiting for the host to deal.";
        };
      } else if (game.handOver) {
        game.result;
      } else {
        switch (game.currentPlayer) {
        | Some(index) when index == PokerEngine.humanIndex =>
          let toCall = max(0, game.currentBet - game.players[index].streetCommitted);
          toCall > 0 ? string_of_int(toCall) ++ " to call" : "Check or bet";
        | Some(index) =>
          game.players[index].name
          ++ (
            switch (opponentMode, jevStatus) {
            | (JevMode, Available(_, _)) when !shared => " is thinking with Jev"
            | _ => " is considering the action"
            }
          )
        | None =>
          switch (liveOdds) {
          | Some(value) => value.estimated ? "All-in: estimated equity" : "All-in: exact equity"
          | None => "Completing the board"
          }
        };
      }
    };

  let opponentState =
    switch (connectionState) {
    | Disconnected(_) => "Table disconnected"
    | Connecting | Restoring => "Connecting to table..."
    | Connected =>
      switch (opponentMode, jevStatus) {
      | (_, Unavailable) => "Jev is not configured on this server. Opponents use local rules."
      | (LocalMode, _) => "Local opponents"
      | (JevMode, Checking) => "Checking Jev availability..."
      | (JevMode, Available(_, _)) =>
        switch (game.currentPlayer, thinkingSeat) {
        | (Some(index), Some(thinking)) when index != PokerEngine.humanIndex && thinking == index && !game.handOver =>
          "Jev thinking | " ++ game.players[index].name
        | (Some(index), _) when index != PokerEngine.humanIndex && !game.handOver =>
          "Jev preparing | " ++ game.players[index].name
        | _ => "Jev opponents ready"
        }
      }
    };

  let (configuredModel, showJevDecisions) =
    switch (jevStatus) {
    | Available(model, show) => (model, show)
    | _ => ("", false)
    };
  let isConnected = connectionState == Connected;
  let jevAvailable = isConnected && configuredModel != "";

  let sizingAction = game.currentBet == 0 ? Bet(sizingTarget) : RaiseTo(sizingTarget);
  let sizingLabel = game.currentBet == 0 ? "Bet" : "Raise to";
  let potTarget = denominator =>
    PokerEngine.potFractionTarget(
      ~pot,
      ~currentBet=game.currentBet,
      ~callAmount=options.callAmount,
      ~minimum=sizingMin,
      ~maximum=sizingMax,
      1,
      denominator,
    );
  let canDealFirst =
    isConnected
    && game.handNumber == 0
    && game.players[PokerEngine.humanIndex].chips > 0
    && PokerEngine.fundedCount(game) >= 2;
  let canDealNext =
    isConnected
    && game.handOver
    && game.players[PokerEngine.humanIndex].chips > 0
    && PokerEngine.fundedCount(game) >= 2;
  let felted = !shared && game.handOver && game.players[PokerEngine.humanIndex].chips <= 0;
  let showingBust = isConnected && felted && !reviewingBust;
  let wasShowingBust = React.useRef(false);
  React.useEffect1(() => {
    wasShowingBust.current = showingBust;
    None;
  }, [|showingBust|]);
  let roomLabel = string_of_int(room.players) ++ (room.players == 1 ? " player" : " players") ++ " at the table";
  let privateTurn =
    game.handNumber == 0
      ? roomLabel
      : game.handOver
      ? (!isConnected ? "Table disconnected" : room.canDeal ? "Dealing the next hand soon"
         : PokerEngine.fundedCount(game) >= 2 ? "Waiting for players to return" : "Game over")
      : game.players[0].busted ? "Out of chips. Watching the hand."
      : game.currentPlayer == Some(0) ? "Choose a legal action" : "Waiting for another player";

  !confirmed ?
    <main className="poker-app">
      <section className="rail-card">
        <h1> {React.string("River Room")} </h1>
        <p className="next-hand-status" role="status"> {React.string(status)} </p>
        {switch (connectionState) {
         | Disconnected(_) =>
           <button className="primary-action" type_="button" onClick={_ => reconnect()}>
             {React.string("Reconnect")}
           </button>
         | _ => React.null
         }}
      </section>
    </main> :
  <div className="poker-app" onClick={_ => if (alerts && isConnected) {PokerTimer.unlock()}}>
    <header className="room-header">
      <div className="brand-lockup">
        <span className="brand-mark" ariaHidden={true}> {React.string("R")} </span>
        <div>
          <span className="eyebrow"> {React.string("RESYNC / TABLE 06")} </span>
          <h1> {React.string("River Room")} </h1>
        </div>
      </div>
      <div className="room-meta">
        <span className="live-dot" ariaHidden={true} />
        <span> {React.string("Play chips")} </span>
        <span className="meta-divider" ariaHidden={true} />
        <span> {React.string("10 / 20")} </span>
        <button
          className="sound-toggle"
          type_="button"
          disabled={!isConnected}
          ariaPressed={string_of_bool(soundEnabled)}
          onClick={_ => toggleSound()}>
          {React.string(soundEnabled ? "Cards on" : "Cards off")}
        </button>
      </div>
    </header>

    <main>
      <section className="game-layout" ariaLabel="Texas Hold'em poker room">
        <div className={game.handNumber == 0 ? "table-column in-lobby" : "table-column"}>
          <div className="table-toolbar">
            <div>
              <span className="eyebrow"> {React.string("HAND " ++ string_of_int(game.handNumber))} </span>
              <strong> {React.string(PokerEngine.streetName(game.street))} </strong>
            </div>
            <div className="toolbar-chips">
              <span> {React.string("Pot")} </span>
              <strong> {React.string(string_of_int(pot))} </strong>
            </div>
          </div>

          <div className="table-scroll" role="group" ariaLabel="Poker table">
            <div className="table-stage">
              <div className="table-felt">
                <div className="felt-line" ariaHidden={true} />
                {game.handNumber == 0
                   ? <div className="card-pack" ariaHidden={true}> <PokerCard.Back pack=true /> </div>
                   : <PokerCard.Piles key={string_of_int(game.handNumber)} game />}
                <div className="board-area">
                  <span className="board-label"> {React.string("COMMUNITY CARDS")} </span>
                  <div className="board-cards">
                    {Array.init(5, index =>
                       <PokerCard
                         key={string_of_int(game.handNumber) ++ "-" ++ string_of_int(index)}
                         card={index < Array.length(game.board) ? Some(game.board[index]) : None}
                       />
                     )->React.array}
                  </div>
                  <div className="pot-display">
                    <span> {React.string("TOTAL POT")} </span>
                    <strong> {React.string(string_of_int(pot))} </strong>
                  </div>
                </div>
                {Array.init(PokerEngine.playerCount, index =>
                   <PokerSeat
                     key={string_of_int(index)}
                     game
                     index
                     sittingOut={sittingOut(index)}
                     faceUp={Array.mem(index, room.faceUpSeats)}
                     equity={switch (liveOdds) {
                     | Some(odds) when PokerEngine.isContender(game.players[index]) =>
                       Some(odds.labels[index])
                     | _ => None
                     }}
                   />
                 )->React.array}
              </div>
            </div>
          </div>

          <div className="status-bar">
            <span className={game.currentPlayer == Some(PokerEngine.humanIndex) ? "status-pip status-pip-active" : "status-pip"} ariaHidden={true} />
            <span role="status" ariaLive="polite" ariaAtomic={true}> {React.string(message == "" || away ? status : message)} </span>
            {switch (clock) {
             | Some(clock) when isConnected =>
               <PokerTimer
                 key={string_of_int(clock.turn)}
                 clock
                 mine={game.currentPlayer == Some(PokerEngine.humanIndex)}
                 alerts
                 requestTime={turn => sendIntent(PokerIntent.requestTime(turn))}
               />
             | _ => React.null
             }}
          </div>

          <section className="action-dock" ariaLabel="Poker actions">
            <div className="action-topline">
              <div>
                <span className="eyebrow">
                  {React.string(shared ? "PRIVATE TABLE" : game.handNumber == 0 ? "TEXAS HOLD'EM" : "YOUR DECISION")}
                </span>
                <strong>
                  {React.string(!isConnected ? "Table connection" :
                     away ? "Sitting out" : liveOdds != None ? "Running out the board" :
                     shared ? privateTurn : game.handNumber == 0 ? "Choose how to play" :
                     game.handOver ? "Hand complete" : game.currentPlayer == Some(0) ? "Choose a legal action" : "Opponents are playing")}
                </strong>
              </div>
              <span className="your-stack"> {React.string("Your stack " ++ string_of_int(game.players[0].chips))} </span>
            </div>

            {isConnected && shared && game.handNumber == 0 && room.host && room.players < PokerEngine.playerCount
               ? <div className="invite-row">
                   <input id="table-invite" ariaLabel="Private table invite link" readOnly=true value={room.invite} />
                   <button type_="button" onClick={_ => copyInvite(room.invite, text => setCopyStatus(_ => text))}>
                     {React.string("Copy invite link")}
                   </button>
                   {copyStatus == "" ? React.null : <span role="status"> {React.string(copyStatus)} </span>}
                 </div>
               : React.null}
            {!isConnected
               ? <div className="hand-flow-actions">
                   <span className="next-hand-status" role="status"> {React.string(status)} </span>
                   {connectionState == Connecting || connectionState == Restoring ? React.null :
                      /* Mount a new button: reusing Restart skips React's autoFocus. */
                      <button key="reconnect" className="primary-action" type_="button" autoFocus={wasShowingBust.current} onClick={_ => reconnect()}>
                        {React.string("Reconnect")}
                      </button>}
                 </div>
               : away
               ? <div className="hand-flow-actions">
                   {owesBlinds
                      ? <>
                          <button className="primary-action" type_="button" disabled=waitingForBlind
                            onClick={_ => sendIntent(PokerIntent.returnToPlay(~post=false))}>
                            {React.string(waitingForBlind ? "Waiting for BB" : "Wait for big blind")}
                          </button>
                          <button type_="button" disabled=postingBlinds
                            onClick={_ => sendIntent(PokerIntent.returnToPlay(~post=true))}>
                            {React.string((postingBlinds ? "Posting " : "Post ") ++ string_of_int(postAmount))}
                          </button>
                        </>
                      : <button className="primary-action" type_="button" onClick={_ => {
                          setMessage(_ => "");
                          sendIntent(PokerIntent.resume());
                        }}>
                          {React.string("I'm back")}
                        </button>}
                   {shared
                      ? <button type_="button" onClick={_ => sendIntent(PokerIntent.leave())}>
                          {React.string("Leave table")}
                        </button>
                      : React.null}
                 </div>
               : shared && (game.handNumber == 0 || game.handOver)
               ? <div className="hand-flow-actions">
                   {game.handOver
                      ? (room.host
                           ? <button type_="button" disabled={!isConnected} onClick={_ => restart()}>
                               {React.string("Reopen lobby")}
                             </button>
                           : React.null)
                      : room.host
                          ? <button className="primary-action" type_="button" disabled={!isConnected || !room.canDeal} onClick={_ => deal()}>
                              {React.string("Deal first hand")}
                            </button>
                          : <span className="next-hand-status"> {React.string("Waiting for the host to deal.")} </span>}
                   <button type_="button" disabled={!isConnected} onClick={_ => sendIntent(PokerIntent.leave())}>
                     {React.string("Leave table")}
                   </button>
                 </div>
               : game.handNumber == 0
               ? <div className="hand-flow-actions">
                   <button className="primary-action" type_="button" onClick={_ => deal()} disabled={!canDealFirst}>
                     {React.string("Deal first hand")}
                   </button>
                   <button className="secondary-action" type_="button" disabled={!isConnected} onClick={_ => withDriver(driver => driver.host())}>
                     {React.string("Play with friends")}
                   </button>
                 </div>
               : game.handOver
               ? <div className="hand-flow-actions">
                   <span className="next-hand-status" role="status">
                     {React.string(canDealNext ? "Next hand deals automatically in a moment..." : "Restart the table to play again.")}
                   </span>
                   <button className="secondary-action" type_="button" disabled={!isConnected} onClick={_ => restart()}>
                     {React.string("Restart table")}
                   </button>
                 </div>
               : <>
                   {canSize
                      ? <div className="bet-sizing">
                          <div className="sizing-heading">
                            <label htmlFor="bet-size"> {React.string(sizingLabel ++ " " ++ string_of_int(sizingTarget))} </label>
                            <span> {React.string(string_of_int(sizingMin) ++ " - " ++ string_of_int(sizingMax))} </span>
                          </div>
                          <input
                            id="bet-size"
                            ariaLabel="Bet or raise target"
                            type_="range"
                            disabled={!isConnected}
                            min={string_of_int(sizingMin)}
                            max={string_of_int(sizingMax)}
                            step={rangeStep}
                            value={string_of_int(sizingTarget)}
                            onChange={event =>
                              switch (int_of_string_opt(inputValue(event))) {
                              | Some(value) => setBetTarget(_ => value)
                              | None => ()
                              }}
                          />
                          <div className="size-presets" ariaLabel="Bet size presets">
                            <button type_="button" onClick={_ => setBetTarget(_ => sizingMin)}> {React.string("Min")} </button>
                            <button type_="button" onClick={_ => setBetTarget(_ => potTarget(2))}> {React.string("1/2 pot")} </button>
                            <button type_="button" onClick={_ => setBetTarget(_ => potTarget(1))}> {React.string("Pot")} </button>
                            <button type_="button" onClick={_ => setBetTarget(_ => sizingMax)}> {React.string("Max")} </button>
                          </div>
                        </div>
                      : React.null}
                   <div className="action-buttons">
                     <button className="fold-action" type_="button" disabled={!isConnected || !options.canFold} onClick={_ => act(Fold)}>
                       {React.string("Fold")}
                     </button>
                     <button type_="button" disabled={!isConnected || !options.canCheck} onClick={_ => act(Check)}>
                       {React.string("Check")}
                     </button>
                     <button type_="button" disabled={!isConnected || !options.canCall} onClick={_ => act(Call)}>
                       {React.string(options.callAmount > 0 ? "Call " ++ string_of_int(options.callAmount) : "Call")}
                     </button>
                     <button className="raise-action" type_="button" disabled={!isConnected || !canSize} onClick={_ => act(sizingAction)}>
                       {React.string(sizingLabel ++ " " ++ string_of_int(sizingTarget))}
                     </button>
                     <button className="allin-action" type_="button" disabled={!isConnected || !options.canAllIn} onClick={_ => act(AllIn)}>
                       {React.string("All-in")}
                     </button>
                   </div>
                 </>}
          </section>
        </div>

        <aside className="room-rail" ariaLabel="Hand information">
          {shared ?
          <section className="rail-card opponent-card" ariaLabel="Private table">
            <div className="opponent-heading">
              <span className="eyebrow"> {React.string("PRIVATE TABLE")} </span>
              <span className="your-stack"> {React.string(room.host ? "Host" : "Guest")} </span>
            </div>
            <h2> {React.string("You're " ++ game.players[0].name)} </h2>
            <p>
              {React.string(roomLabel ++ ". " ++
                (game.handNumber == 0 ? "Only people with the invite link can join. No computer opponents."
                : "Reopening the lobby resets all play chips."))}
            </p>
            {game.handNumber > 0 && !game.handOver && !away
               ? <button className="sound-toggle" type_="button" disabled={!isConnected} onClick={_ => sendIntent(PokerIntent.leave())}>
                   {React.string("Leave table")}
                 </button>
               : React.null}
          </section> :
          <section className="rail-card opponent-card" ariaLabel="Opponent engine">
            <div className="opponent-heading">
              <span className="eyebrow"> {React.string("OPPONENTS")} </span>
              <div className="opponent-modes" role="group" ariaLabel="Opponent decision engine">
                <button
                  type_="button"
                  className={opponentMode == JevMode ? "opponent-mode-active" : ""}
                  ariaPressed={string_of_bool(opponentMode == JevMode)}
                  disabled={!jevAvailable}
                  onClick={_ => selectMode(JevMode)}>
                  {React.string("Jev")}
                </button>
                <button
                  type_="button"
                  className={opponentMode == LocalMode ? "opponent-mode-active" : ""}
                  ariaPressed={string_of_bool(opponentMode == LocalMode)}
                  disabled={!isConnected}
                  onClick={_ => selectMode(LocalMode)}>
                  {React.string("Local")}
                </button>
              </div>
            </div>
            <span className="opponent-state" role="status"> {React.string(opponentState)} </span>
            {opponentMode == JevMode && configuredModel != ""
               ? <span className="configured-model"> {React.string("Configured: " ++ configuredModel)} </span>
               : React.null}
          </section>}
          <section className="rail-card turn-rules" ariaLabel="Turn clock">
            <div className="rail-heading">
              <h2> {React.string("Turn clock")} </h2>
              <button className="sound-toggle" type_="button"
                disabled={!isConnected}
                ariaPressed={string_of_bool(alerts)}
                onClick={_ => {
                  if (!alerts) {PokerTimer.unlock()};
                  setAlerts(enabled => !enabled);
                }}>
                {React.string(alerts ? "Alerts on" : "Alerts off")}
              </button>
            </div>
            <p> {React.string("You have 30 seconds. In the last 10, tap +10s to use your bank. Only extra time used is charged. After a minute, you earn 1s every 15s of play, up to 30s. Alerts sound only on your turn, with 5s left.")} </p>
          </section>
          {!isConnected ? React.null : <PokerReplay
            source=archive
            handNumber=game.handNumber
            actions=game.history
            myTurn={game.currentPlayer == Some(PokerEngine.humanIndex)}
          />}
          {shared || !showJevDecisions ? React.null :
          <section className="rail-card jev-log-card" ariaLabelledby="jev-log-title">
            <div className="rail-heading">
              <h2 id="jev-log-title"> {React.string("Jev decision log")} </h2>
              <span> {React.string("Latest first")} </span>
            </div>
            <p className="jev-log-intro"> {React.string("The heading shows the play. Probabilities describe Jev's original choice, not the odds of winning. Local fallbacks are omitted.")} </p>
            {Array.length(jevLog) == 0
               ? <p className="jev-log-empty"> {React.string("No Jev decisions yet.")} </p>
               : <ol>
                   {Array.init(Array.length(jevLog), index => {
                      let entry = jevLog[index];
                      let decision = entry.decision;
                      let handLabel =
                        "Hand " ++ string_of_int(entry.handNumber)
                        ++ " | " ++ PokerStreamClient.streetName(entry.street);
                      <li key={string_of_int(entry.id)}>
                        <article ariaLabel={game.players[entry.seat].name ++ ", " ++ handLabel ++ ", " ++ entry.actionLabel}>
                          <header className="jev-entry-heading">
                            <strong>
                              {React.string(
                                 game.players[entry.seat].name
                                 ++ " (seat " ++ string_of_int(entry.seat + 1) ++ ") | "
                                 ++ entry.actionLabel
                               )}
                            </strong>
                            <span> {React.string(handLabel)} </span>
                          </header>
                          <dl className="jev-metadata">
                            <div>
                              <dt> {React.string("Model")} </dt>
                              <dd> {React.string(decision.model)} </dd>
                            </div>
                            <div>
                              <dt> {React.string("Jev choice")} </dt>
                              <dd> {React.string(decision.modelChoice)} </dd>
                            </div>
                            {switch (decision.adjustment) {
                             | Some(reason) =>
                               <div>
                                 <dt> {React.string("Adjusted by")} </dt>
                                 <dd> {React.string(reason)} </dd>
                               </div>
                             | None => React.null
                             }}
                            {switch (decision.timing) {
                             | Some((requestMs, pacingMs)) =>
                               <>
                                 <div>
                                   <dt> {React.string("Jev request")} </dt>
                                   <dd> {React.string(string_of_int(requestMs) ++ " ms")} </dd>
                                 </div>
                                 <div>
                                   <dt> {React.string("Added delay")} </dt>
                                   <dd> {React.string(string_of_int(pacingMs) ++ " ms")} </dd>
                                 </div>
                               </>
                             | None => React.null
                             }}
                            <div>
                              <dt> {React.string("Choice confidence")} </dt>
                              <dd> {React.string(percent(decision.confidence) ++ "%")} </dd>
                            </div>
                          </dl>
                          <ul className="jev-probabilities" ariaLabel="Action probabilities">
                            {Array.init(Array.length(decision.probabilities), probabilityIndex => {
                               let probability = decision.probabilities[probabilityIndex];
                               let probabilityPercent = percent(probability.value);
                               <li key={probability.action}>
                                 <span className="jev-probability-action"> {React.string(probability.action)} </span>
                                 <progress
                                   max="100"
                                   value=probabilityPercent
                                   ariaLabel={probability.action ++ " probability " ++ probabilityPercent ++ "%"}
                                 />
                                 <span className="jev-probability-value"> {React.string(probabilityPercent ++ "%")} </span>
                               </li>;
                             })->React.array}
                          </ul>
                        </article>
                      </li>;
                    })->React.array}
                 </ol>}
          </section>}
          <section className="rail-card result-card">
            <span className="eyebrow"> {React.string("TABLE STATUS")} </span>
            <h2> {React.string(game.handOver ? "Result" : PokerEngine.streetName(game.street))} </h2>
            <p> {React.string(status)} </p>
            <dl className="hand-facts">
              <div> <dt> {React.string("Blinds")} </dt> <dd> {React.string("10 / 20")} </dd> </div>
              <div> <dt> {React.string("Players")} </dt> <dd> {React.string(string_of_int(PokerEngine.fundedCount(game)) ++ " funded")} </dd> </div>
              <div> <dt> {React.string("Chip value")} </dt> <dd> {React.string(string_of_int(PokerEngine.chipTotal(game)))} </dd> </div>
            </dl>
          </section>
          <p className="fair-play-note">
            {React.string(
               shared || jevStatus == Unavailable
                 ? "Play chips only. No cards are sent to Jev. No accounts, wagers, or tracking."
                 : "Play chips only. Jev receives only the acting opponent's two cards and public table state. Local rules remain available; no accounts, wagers, or tracking.",
             )}
          </p>
        </aside>
      </section>
    </main>
    <footer className="room-footer">
      <span> {React.string("UNIVERSAL REASON REACT")} </span>
      <span> {React.string("SSR lobby | server-streamed hands | standard 52-card deck")} </span>
    </footer>
    {showingBust
       ? <div className="felted-overlay" role="dialog" ariaModal={true} ariaLabelledby="felted-title" ariaDescribedby="felted-description">
           <div className="felted-dialog">
             <span className="eyebrow"> {React.string("HAND COMPLETE")} </span>
             <h2 id="felted-title"> {React.string("You are felted")} </h2>
             <p id="felted-description"> {React.string("Your stack is empty. Restart the table for a fresh set of play chips.")} </p>
             <button className="review-bust" type_="button" onClick={_ => {
               setReviewingBust(_ => true);
               PokerReplay.showHistory();
             }}> {React.string("Review hands")} </button>
             <button className="primary-action" type_="button" disabled={!isConnected} autoFocus={true} onClick={_ => restart()}>
               {React.string("Restart table")}
             </button>
           </div>
         </div>
       : React.null}
  </div>;
};
