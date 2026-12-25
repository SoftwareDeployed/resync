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
    let (_, release) = QueryCache.subscribe(~t=UseQuery.getQueryCache(),
      ~key="poker-status", ~channel="poker-status", ());
    let active = ref(None: option(binding));
    let playable = ref(false);
    let shared = ref(false);
    let stop = () => {
      playable := false;
      Option.iter(binding => binding.dispose(), active^);
      active := None;
    };
    let rec start = (~replaced=false, admission) => {
      stop();
      let phase = phase => {
        playable := phase == Playable;
        switch (phase) {
        | Disconnected("left") => start(Solo)
        | Disconnected("replaced") when !replaced => switch (Session.load()) {
          | Some(token) => start(Restore(token), ~replaced=true)
          | None => ui.phase(phase)
          }
        | _ => ui.phase(phase)
        };
      };
      active := Some(Client.mount(~owner, ~admission, {
        phase,
        confirmed: view => {
          shared := view.room.players > 0;
          ui.status(view.status);
          ui.state(view.game, view.room);
          ui.clock(view.clock);
        },
        tick: ui.clock, thinking: ui.thinking, decision: ui.decision,
        notice: ui.notice, archive: ui.archive,
      }));
    };
    let invite = () => Session.takeInvite(~attached=shared^,
      ~join=code => if (shared^) {
        ui.notice("Leave this table before joining another.");
      } else {start(Join(code))},
      ~onServerError=message => if (playable^) {ui.notice(message)} else {
        ui.phase(Disconnected(message));
      });
    let reconnect = () => if (Session.invited()) {invite()} else {
      start(switch (Session.load()) { | Some(token) => Restore(token) | None => Solo });
    };
    let onHash = () => if (playable^) {invite()};
    Session.listen(onHash);
    reconnect();
    {
      send: intent => if (playable^) {Option.iter((binding: binding) => binding.send(intent), active^)},
      host: () => if (playable^ && !shared^) {start(Host)},
      reconnect,
      close: () => {
        Session.unlisten(onHash);
        stop();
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
