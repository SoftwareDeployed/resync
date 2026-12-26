open PokerView;

type admission = Solo | Host | Join(string) | Restore(string);
type phase = Connecting | Restoring | Playable | Disconnected(string) | Expired(string);
type view = {
  game: PokerTypes.game,
  room,
  status,
  revision: float,
  clock: option(clock),
};
type observer = {
  phase: phase => unit,
  confirmed: view => unit,
  settled: unit => unit,
  tick: option(clock) => unit,
  thinking: int => unit,
  decision: jevDecision => unit,
  notice: string => unit,
  archive: PokerArchive.source => unit,
};
type binding = {send: PokerIntent.command => unit, pending: unit => bool, dispose: unit => unit};

[@melange_only]
module Client = {
  module Session = PokerSession.Session;
  [@mel.scope "window"] external auditSnapshot: Js.Undefined.t(bool => unit) = "pokerAuditSnapshot";
  module Owner = RealtimeClientMultiplexed.Owner;
  let eventUrl = () => UniversalRouter.publicPath(UniversalRouter.Realtime.events.path);
  let owner = () => Owner.make(~eventUrl=eventUrl(), ~baseUrl="", ());

  let attach = fun
    | Solo => PokerIntent.intent("solo", [||])
    | Host => PokerIntent.host()
    | Join(code) => PokerIntent.join(code)
    | Restore(token) => PokerIntent.restore(token);

  let decode = json => {
    let data = Decode.object_("projection", json);
    let revision = Decode.field(data, "revision", Decode.integer(0));
    switch (Decode.message(Decode.required(data, "status")), Decode.message(Decode.required(data, "state"))) {
    | (Status(status), State({table, room}, clock)) =>
      Some({game: gameOfRaw(table), room, status, clock, revision: float_of_int(revision)})
    | _ => Decode.fail("Invalid poker projection")
    };
  };

  type store = {projection: option(view)};
  type command = {revision: float, hand: int, turn: int, intent: PokerIntent.command};
  let encode = command => PokerIntent.jsonObject([|
    ("revision", Js.Json.number(command.revision)),
    ("hand", Js.Json.number(float_of_int(command.hand))),
    ("turn", command.turn > 0 ? Js.Json.number(float_of_int(command.turn)) : Js.Json.null),
    ("intent", PokerIntent.encode(command.intent)),
  |]);

  /* Snapshot identity, not revision, scopes transient overlays: a presence
     update can replace a clock without advancing the journal. */
  type overlays = {baseline: view, clock: option(clock), thinking: option(int)};
  let mount = (~owner, ~admission, observer: observer): binding => {
    let channel = "poker." ++ String.concat("", String.split_on_char('-', UUID.make()));
    let current = ref(None: option(overlays));
    let pending = ref(false);
    let ended = ref(false);
    let ready = () => !ended^ && current^ != None && !pending^;
    let dispatch = ref(_ => ());
    let (archive, receive, reset, failRead) = PokerRemote.Reader.create(
      ready, intent => dispatch^(intent), observer.archive, reconstruct,
    );
    let (takeAdmission, clearAdmission) = PokerAdmission.once(admission);
    let session: StoreBuilder.session = {
      attach: () => {
        let admission = switch (takeAdmission()) {
        | Some(value) => value
        | None => invalid_arg("Poker admission already consumed")
        };
        switch (admission) {
        | Restore(_) => observer.phase(Restoring)
        | _ => ()
        };
        attach(admission);
      },
      onCredential: value => {
        let token = switch (value) {
        | None => None
        | Some(json) => switch (Js.Json.decodeString(json)) {
          | Some(token) when Session.validToken(token) => Some(token)
          | _ => Decode.fail("Invalid poker credential")
          }
        };
        Session.save(token);
        reset();
      },
      onEnded: reason => {
        clearAdmission();
        ended := true;
        failRead();
        if (reason != "disposed") {
          observer.phase(reason == "idle" ? Expired(reason) : Disconnected(reason));
        };
      },
    };
    /* An optional monitor can check the private serializer without ever
       receiving its output, even if the policy regresses. */
    let audit = ref(_ => ());
    let confirm = fun
      | Some(view: view) => {
        if (current^ == None && view.status.persistent) {reset()};
        current := Some({baseline: view, clock: view.clock, thinking: None});
        audit^(Some(view));
        observer.confirmed(view);
        observer.phase(Playable);
      }
      | None => ();
    /* Deliver each event in wire order, even when React batches renders.
       Only the shared router filters event IDs and stale revisions. */
    let reduceStream = (_, event) => {
      switch (current^) {
      | None => ()
      | Some(state) => switch (event: Decode.message) {
        | Clock(clock) => current := Some({...state, clock}); observer.tick(clock)
        | Thinking(seat, hand, street)
            when state.baseline.game.handNumber == hand
              && streetName(state.baseline.game.street) == street =>
          current := Some({...state, thinking: Some(seat)});
          observer.thinking(seat)
        | JevDecision(raw) when raw.handNumber == state.baseline.game.handNumber =>
          observer.decision(decisionOfRaw(raw))
        | Archive(hands) => archive(hands)
        | Replay(id, number, events) => receive(id, number, events)
        | ServerError(message) => observer.notice(message)
        | _ => ()
        }
      };
      current^;
    };
    module Seat = (val StoreBuilder.buildSynced(
      ~owner, ~session,
      StoreBuilder.make()
      |> StoreBuilder.withSchema({
           emptyState: None,
           reduce: (~state, ~action as _) => state,
           makeStore: (~state, ~derive as _=?, ()) => {projection: state},
         })
      |> StoreBuilder.withJson(
           ~state_of_json=decode, ~state_to_json=_ => Js.Json.null,
           ~action_of_json=_ => invalid_arg("Private poker commands are never replayed"),
           ~action_to_json=encode,
         )
      |> StoreBuilder.withSync(
           ~policy=StoreOffline.Synced.PrivateOnline({onConfirmed: confirm, onDisconnect: _ => ()}),
           ~storeName="poker.viewer", ~scopeKeyOfState=_ => channel,
           ~timestampOfState=_ => 0., ~setTimestamp=(~state, ~timestamp as _) => state,
           ~transport={subscriptionOfState: _ => Some(channel), encodeSubscription: value => value,
                       eventUrl: eventUrl(), baseUrl: ""},
           ~decodePatch=_ => None, ~updateOfPatch=(() , state) => state,
           ~streams=Some({
             decodeStreamEvent: payload => try (Some(Decode.message(payload))) {
               | _ => observer.notice("Invalid poker event"); None
             },
             emptyStreamingState: None, reduceStream, reconcilePatch: (_, _) => None,
           }), (),
         )
    ));
    let send = intent => switch (current^) {
    | Some({baseline, clock, _}) when ready() =>
      let turn = switch (clock) { | Some(clock) => clock.turn | None => 0 };
      let command = {revision: baseline.revision, hand: baseline.game.handNumber, turn, intent};
      pending := true;
      Seat.dispatchForMutation(command)
      |> Js.Promise.then_(() => {
           pending := false;
           if (!ended^) {observer.settled()};
           Js.Promise.resolve();
         })
      |> Js.Promise.catch(_ => {
           pending := false;
           if (!ended^) {
             switch (intent) {
             | PokerIntent.Replay(_, _) => failRead()
             | _ => ()
             };
             observer.notice("The table rejected that request. Check the current turn.");
             observer.settled();
           };
           Js.Promise.resolve();
         })
      |> ignore;
    | _ => ()
    };
    Option.iter(report => {
      audit := state => report(Seat.serializeSnapshot(state) == "null");
    }, Js.Undefined.toOption(auditSnapshot));
    dispatch := send;
    observer.phase(Connecting);
    let _ = Seat.hydrateStore();
    {send, pending: () => pending^, dispose: () => {clearAdmission(); Seat.dispose()}};
  };
};
