open PokerClientStore;

type t = {
  send: PokerIntent.command => unit,
  host: unit => unit,
  reconnect: unit => unit,
  close: unit => unit,
};

type callbacks = {
  phase: phase => unit,
  state: (PokerTypes.game, PokerView.room) => unit,
  status: PokerView.status => unit,
  clock: option(PokerView.clock) => unit,
  archive: PokerArchive.source => unit,
  thinking: int => unit,
  decision: PokerView.jevDecision => unit,
  notice: string => unit,
};

[@melange_only]
module Browser = {
  module Session = PokerSession.Session;
  [@mel.scope "window"] external statusLoaded: Js.Undefined.t(unit => unit) = "pokerStatusLoaded";
  type meta;
  [@mel.scope "document"] external query: string => Js.Null.t(meta) = "querySelector";
  [@mel.get] external content: meta => string = "content";
  [@mel.scope "location"] external reload: unit => unit = "reload";

  let resync = lazy({
    let override = try (PokerSession.Browser.getItem("poker.transport")->Js.Null.toOption) {
    | _ => None
    };
    switch (override) {
    | Some("resync") => true
    | Some("bridge") => false
    | _ => switch (query("meta[name=poker-transport]")->Js.Null.toOption) {
      | Some(meta) => content(meta) == "resync"
      | None => false
      }
    };
  });

  let bridge = (ui: callbacks) => {
    let stream = PokerStreamClient.connect(
      ~onOpen=() => (),
      ~onState=(game, room) => {ui.state(game, room); ui.phase(Playable)},
      ~onClock=ui.clock, ~onStatus=ui.status, ~onArchive=ui.archive,
      ~onThinking=ui.thinking, ~onDecision=ui.decision, ~onServerError=ui.notice,
      ~onDisconnected=reason => ui.phase(Disconnected(reason)),
    );
    {send: intent => stream.sendJson(PokerIntent.encode(intent)), host: () => PokerStreamClient.host(stream),
     reconnect: reload, close: stream.close};
  };

  let store = (ui: callbacks) => {
    let owner = Client.owner();
    UseQuery.initCacheWithOwner(owner);
    let t = UseQuery.getQueryCache();
    let key = "poker-status";
    let listener = QueryCache.listenLoadedResults(~t, result =>
      if (result.channel == key && Array.length(result.rows) == 1) {
        Option.iter(report => report(), Js.Undefined.toOption(statusLoaded));
      }
    );
    let (_, release) = QueryCache.subscribe(~t, ~key, ~channel=key, ());
    let refreshStatus = () => {
      let entry = QueryCache.getOrCreateEntry(~t, ~key, ());
      Option.iter(handle =>
        ignore(QueryCache.sendSelectFrame(~handle, ~channel=key, ~updatedAt=0.)),
        entry.subscriptionHandle);
    };
    let active = ref(None: option(binding));
    let playable = ref(false);
    let shared = ref(false);
    let started = ref(false);
    /* Strip same-document links immediately, but never race admission.
       The pending invite lives only until the binding settles. */
    let pendingInvite = ref(None);
    let refusedHost = ref(false);
    let returnFirst = () => ui.notice("Return to the lobby before changing tables.");
    let commandPending = () => switch (active^) {
    | Some(binding) => binding.pending()
    | None => false
    };
    let attaching = ref(false);
    let stop = () => {
      playable := false;
      pendingInvite := None;
      refusedHost := false;
      Option.iter(binding => binding.dispose(), active^);
      active := None;
    };
    let rec start = (~replaced=false, admission) => {
      stop();
      attaching := true;
      let recovering = ref(replaced);
      let phase = phase => {
        playable := phase == Playable;
        switch (phase) {
        | Playable =>
          attaching := false;
          recovering := false;
          ui.phase(phase);
          settleSwitch()
        | Expired(_) => attaching := false; pendingInvite := None; ui.phase(phase); refreshStatus()
        | Disconnected("left") => start(Solo)
        | Disconnected("replaced") when !recovering^ => switch (Session.load()) {
          | Some(token) => start(Restore(token), ~replaced=true)
          | None => ui.phase(phase)
          }
        | Disconnected(_) => attaching := false; pendingInvite := None; ui.phase(phase)
        | _ => ui.phase(phase)
        };
      };
      active := Some(Client.mount(~owner, ~admission, {
        phase, settled: settleSwitch,
        confirmed: view => {
          shared := view.room.players > 0;
          started := view.game.handNumber != 0;
          ui.status(view.status);
          ui.state(view.game, view.room);
          ui.clock(view.clock);
        },
        tick: ui.clock, thinking: ui.thinking, decision: ui.decision,
        notice: ui.notice, archive: ui.archive,
      }));
    }
    /* The snapshot can arrive before the ack. Do not switch until both
       the binding and the command have settled. A Deal snapshot clears
       the lobby notice, so reassert a refused Host after settlement. */
    and settleSwitch = () =>
      if (playable^ && !commandPending()) {
        let invite = pendingInvite^;
        pendingInvite := None;
        if (refusedHost^) {
          refusedHost := false;
          returnFirst();
        };
        Option.iter(code => switchTable(Join(code)), invite);
      }
    /* A fresh binding cannot enforce the old seat's admission rules.
       Mirror PokerOwner.enter before giving up the current binding. */
    and switchTable = admission =>
      if (commandPending()) {
        refusedHost := true;
        returnFirst();
      } else if (playable^ && shared^) {
        ui.notice("Leave this table first.");
      } else if (playable^ && started^) {
        returnFirst();
      } else {start(admission)};
    /* Deliberate first-admission difference: the bridge clears a saved
       credential before trying the initial link. A denied Resync join
       preserves the old seat for an explicit Reconnect. */
    let invite = () => Session.takeInvite(~attached=(shared^ || Session.load() != None),
      ~join=code => if (attaching^ || commandPending()) {pendingInvite := Some(code)} else {switchTable(Join(code))},
      ~onServerError=message => if (playable^ || attaching^) {ui.notice(message)} else {
        ui.phase(Disconnected(message));
      });
    let reconnect = () => if (Session.invited()) {invite()} else {
      start(switch (Session.load()) { | Some(token) => Restore(token) | None => Solo });
    };
    let onHash = () => if (playable^ || attaching^) {invite()};
    Session.listen(onHash);
    reconnect();
    {
      send: intent => if (playable^) {Option.iter((binding: binding) => binding.send(intent), active^)},
      host: () => if (playable^) {switchTable(Host)},
      reconnect,
      close: () => {
        Session.unlisten(onHash);
        stop();
        QueryCache.unlistenLoadedResults(~t, listener);
        release();
        Client.Owner.retire(owner);
        UseQuery.disposeCache();
      },
    };
  };
};

[@melange_only]
let connect = ui => Lazy.force(Browser.resync) ? Browser.store(ui) : Browser.bridge(ui);
[@native_only]
let connect = (_: callbacks): t => invalid_arg("Poker bindings require a browser");
