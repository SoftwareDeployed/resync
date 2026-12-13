/* React keys give each card one lifetime across betting snapshots. Keep the
   animation state on those DOM identities, never on game or server state. */
[@melange_only]
module Motion = {
  type frame;
  [@mel.obj]
  external frame:
    (
      ~transform: string=?,
      ~rotate: string=?,
      ~opacity: int=?,
      ~offset: float=?,
      ~visibility: string=?,
      ~height: string=?,
      ~face: [@mel.as "--face-display"] string=?,
      ~back: [@mel.as "--back-display"] string=?,
      unit
    ) =>
    frame;

  type options = {
    duration: float,
    delay: float,
    easing: string,
    fill: string,
  };
  type timing = {
    duration: float,
    delay: float,
    endTime: float,
    localTime: Js.Nullable.t(float),
    progress: Js.Nullable.t(float),
  };
  type timeline = {currentTime: Js.Nullable.t(float)};
  type effect;
  type animation;
  [@mel.send]
  external animate: (Dom.element, array(frame), options) => animation =
    "animate";
  [@mel.get]
  external animateMethod:
    Dom.element => Js.Undefined.t((array(frame), options) => animation) =
    "animate";
  [@mel.get]
  external timeline: animation => Js.Nullable.t(timeline) = "timeline";
  [@mel.set] external setStart: (animation, float) => unit = "startTime";
  [@mel.set] external onFinish: (animation, unit => unit) => unit = "onfinish";
  [@mel.set] external onCancel: (animation, unit => unit) => unit = "oncancel";
  [@mel.get] external playState: animation => string = "playState";
  [@mel.get] external effect: animation => effect = "effect";
  [@mel.send] external getTiming: effect => timing = "getComputedTiming";
  [@mel.send] external cancel: animation => unit = "cancel";
  [@mel.send] external reverse: animation => unit = "reverse";

  type mediaQuery;
  [@mel.scope "window"]
  external matchMedia: string => mediaQuery = "matchMedia";
  [@mel.get] external matches: mediaQuery => bool = "matches";
  [@mel.send]
  external listen: (mediaQuery, string, unit => unit) => unit =
    "addEventListener";
  type animations;
  [@mel.new] external makeSet: unit => animations = "Set";
  [@mel.send] external add: (animations, animation) => unit = "add";
  [@mel.send] external remove: (animations, animation) => unit = "delete";
  [@mel.send]
  external forEach: (animations, animation => unit) => unit = "forEach";

  type rect = {
    left: float,
    top: float,
    width: float,
    height: float,
  };
  type style = {rotate: string};
  type classes;
  [@mel.send]
  external query: (Dom.element, string) => Dom.element = "querySelector";
  [@mel.send]
  external queryAll: (Dom.element, string) => Js.Array.array_like(Dom.element) =
    "querySelectorAll";
  [@mel.get] external classList: Dom.element => classes = "classList";
  [@mel.send] external contains: (classes, string) => bool = "contains";
  [@mel.get] external sheet: Dom.element => Dom.element = "firstElementChild";
  [@mel.get] external width: Dom.element => float = "offsetWidth";
  [@mel.send] external bounds: Dom.element => rect = "getBoundingClientRect";
  external computedStyle: Dom.element => style = "getComputedStyle";

  type point = {
    x: float,
    y: float,
  };
  type state = {
    mutable position: point,
    mutable up: bool,
    mutable folded: bool,
    pitch: option(animation),
    mutable reveal: option(animation),
  };
  type cards;
  [@mel.new] external makeCards: unit => cards = "WeakMap";
  [@mel.send] [@mel.return undefined_to_opt]
  external get: (cards, Dom.element) => option(state) = "get";
  [@mel.send] external save: (cards, Dom.element, state) => unit = "set";

  let cards = makeCards();
  let reduced = matchMedia("(prefers-reduced-motion: reduce)");
  let moving = makeSet();
  listen(reduced, "change", () =>
    if (matches(reduced)) {
      forEach(moving, cancel);
    }
  );

  let play =
      (
        ~delay=0.,
        ~easing="ease-out",
        ~fill="backwards",
        node,
        frames,
        duration,
      ) => {
    let animation =
      animate(
        node,
        frames,
        {
          duration,
          delay,
          easing,
          fill,
        },
      );
    /* Anchor the composited pitch and printed sheet to the same frame. */
    switch (Js.Nullable.toOption(timeline(animation))) {
    | Some(clock) =>
      switch (Js.Nullable.toOption(clock.currentTime)) {
      | Some(now) => setStart(animation, now)
      | None => ()
      }
    | None => ()
    };
    add(moving, animation);
    let doneMoving = () => remove(moving, animation);
    onFinish(animation, doneMoving);
    onCancel(animation, doneMoving);
    animation;
  };

  let center = node => {
    let rect = bounds(node);
    {
      x: rect.left +. rect.width /. 2.,
      y: rect.top +. rect.height /. 2.,
    };
  };

  /* The unregistered CSS properties switch discretely at 50%, when the
     sheet is edge-on. Backwards fill hides its face during flight. */
  let turn = (~down=false, card, delay) => {
    let back =
      frame(
        ~face="none",
        ~back="grid",
        ~transform=
          "perspective(480px) translateY(0px) rotateY(180deg) scale(1)",
        (),
      );
    let edge =
      frame(
        ~transform=
          "perspective(480px) translateY(-5px) rotateY(90deg) scale(1.09)",
        (),
      );
    let face =
      frame(
        ~face="block",
        ~back="none",
        ~transform="perspective(480px) translateY(0px) rotateY(0deg) scale(1)",
        (),
      );
    play(
      ~delay,
      ~easing="ease-in-out",
      sheet(card),
      down ? [|face, edge, back|] : [|back, edge, face|],
      down ? 155. : 245.,
    );
  };

  let rest = "translate(0,0) rotate(0deg) scale(1)";
  let transform = (x, y, degrees, scale) =>
    "translate("
    ++ Js.Float.toString(x)
    ++ "px,"
    ++ Js.Float.toString(y)
    ++ "px) rotate("
    ++ Js.Float.toString(degrees)
    ++ "deg) scale("
    ++ Js.Float.toString(scale)
    ++ ")";

  /* React already rendered the final counts. Hold each unpitched layer
     on the same animation clock as its card, including a delayed runout.
     Cancelling for reduced motion leaves the correct static piles. */
  let hold = (node, value, duration) =>
    if (duration > 0.) {
      play(~fill="none", node, [|value, value|], duration)->ignore;
    };

  let pitch = (table, card, pack, origin, position, delay, ~board, ~ordinal) => {
    let step = query(table, ".pack-step:nth-child(" ++ string_of_int(ordinal + 1) ++ ")");
    hold(step, frame(~height="0px", ()), delay);
    let x = origin.x -. position.x;
    let y = origin.y -. position.y;
    let scale = width(pack) /. width(card);
    let spin = x > 0. ? (-1.) : 1.;
    let lift = Js.Math.min_float(30., Js.Math.hypot(x, y) *. 0.13);
    /* Neutralize the fan's individual rotation until the card lands. */
    let fan = computedStyle(card).rotate;
    let settle = fan == "none" ? "0deg" : fan;
    let frames = [|
      frame(
        ~opacity=0,
        ~rotate="0deg",
        ~transform=transform(x, y, -11., scale),
        (),
      ),
      frame(
        ~opacity=1,
        ~rotate="0deg",
        ~transform=
          transform(x *. 0.93, y *. 0.93 -. 5., (-11.) +. spin *. 10., scale),
        ~offset=0.06,
        (),
      ),
      frame(
        ~opacity=1,
        ~rotate="0deg",
        ~transform=
          transform(
            x *. 0.42,
            y *. 0.42 -. lift,
            spin *. (board ? 13. : 54.),
            1.04,
          ),
        ~offset=0.48,
        (),
      ),
      frame(
        ~opacity=1,
        ~rotate="0deg",
        ~transform=transform(-. x *. 0.009, -. y *. 0.009, spin *. 3., 1.),
        ~offset=0.9,
        (),
      ),
      frame(~opacity=1, ~rotate=settle, ~transform=rest, ()),
    |];
    play(
      ~delay,
      ~easing="cubic-bezier(.23,.48,.34,1)",
      card,
      frames,
      board ? 315. : 355.,
    );
  };

  /* Snapshots can arrive faster than the deal. Include pending delays by
     consulting the pitch's own timeline rather than elapsed wall time. */
  let localTime = timing =>
    switch (Js.Nullable.toOption(timing.localTime)) {
    | Some(time) => time
    | None => 0.
    };
  let flightLeft = pitch =>
    switch (pitch) {
    | None => 0.
    | Some(animation) =>
      switch (playState(animation)) {
      | "idle"
      | "finished" => 0.
      | _ =>
        let timing = getTiming(effect(animation));
        Js.Math.max_float(0., timing.endTime -. localTime(timing));
      }
    };

  let foldFace = (card, reveal, delay) => {
    let turnDown = () => {
      turn(~down=true, card, delay)->ignore;
      delay +. 100.;
    };
    switch (reveal) {
    | None => turnDown()
    | Some(animation) =>
      let timing = getTiming(effect(animation));
      switch (Js.Nullable.toOption(timing.progress)) {
      | Some(0.) =>
        cancel(animation);
        delay;
      | Some(progress) when progress > 0. && progress < 1. =>
        /* Retrace a partial flip: a second animation's backwards fill
           would flash the entire face while the sheet was edge-on. */
        let untilEdge =
          localTime(timing) -. timing.delay -. timing.duration /. 2.;
        reverse(animation);
        Js.Math.max_float(delay, untilEdge +. 25.);
      | _ => turnDown()
      };
    };
  };

  let muck = (card, state, target, index, handDelay) => {
    let delay = handDelay +. float_of_int(index * 34);
    let landing = center(target);
    let x = landing.x -. state.position.x;
    let y = landing.y -. state.position.y;
    let scale = width(target) /. width(card);
    let angle = computedStyle(target).rotate;
    let slideDelay = state.up ? foldFace(card, state.reveal, delay) : delay;
    let duration = 370.;
    /* Leave a live pitch alone, then hand off from the moving, face-down
       sheet to the matching permanent back on exactly the landing frame. */
    hold(card, frame(~visibility="visible", ()), slideDelay);
    hold(target, frame(~visibility="hidden", ()), slideDelay +. duration);
    let frames = [|
      frame(
        ~visibility="visible",
        ~opacity=1,
        ~rotate=computedStyle(card).rotate,
        ~transform=rest,
        (),
      ),
      frame(
        ~visibility="visible",
        ~opacity=1,
        ~rotate="0deg",
        ~transform=transform(x *. 0.65, y *. 0.65 -. 6., x > 0. ? 23. : -23., (1. +. scale) /. 2.),
        ~offset=0.62,
        (),
      ),
      frame(
        ~visibility="visible",
        ~opacity=1,
        ~rotate="0deg",
        ~transform=transform(x, y, 0., scale) ++ " rotate(" ++ (angle == "none" ? "0deg" : angle) ++ ")",
        (),
      ),
    |];
    play(
      ~delay=slideDelay,
      ~easing="ease-in-out",
      ~fill="none",
      card,
      frames,
      duration,
    )
    ->ignore;
  };

  let animateTable = (table, dealer) => {
    let pack = query(table, ".card-pack");
    let origin = center(pack);
    let canMove =
      !matches(reduced) && Js.typeof(animateMethod(pack)) == "function";
    let seats = Js.Array.from(queryAll(table, ".seat"));
    /* Match PokerEngine.deal: two laps starting left of the button,
       skipping seats without cards. */
    let hands =
      Js.Array.slice(~start=dealer + 1, seats)
      ->Js.Array.concat(
          ~other=Js.Array.slice(~start=0, ~end_=dealer + 1, seats),
        )
      ->Js.Array.map(~f=seat =>
          (seat, Js.Array.from(queryAll(seat, ".playing-card")))
        )
      ->Js.Array.filter(~f=((_, hand)) => Array.length(hand) > 0);
    let boardDelay = ref(0.);
    let privateCards = hands->Js.Array.reduce(~init=0, ~f=(count, (_, hand)) => count + Array.length(hand));
    /* The newest backs are at the top. Consume only new folds, so duplicate
       snapshots and seats folding out of deal order never reshuffle a pile. */
    let newDiscards = ref(0);
    hands->Js.Array.forEachi(~f=((seat, hand), seatIndex) => {
      let folded = contains(classList(seat), "seat-folded");
      let handDelay =
        hand->Js.Array.reduce(~init=0., ~f=(delay, card) =>
          switch (get(cards, card)) {
          | Some(state) => Js.Math.max_float(delay, flightLeft(state.pitch))
          | None => delay
          }
        );
      boardDelay := Js.Math.max_float(boardDelay^, handDelay);
      hand->Js.Array.forEachi(~f=(card, index) => {
        let up = !contains(classList(card), "card-hidden");
        switch (get(cards, card)) {
        | None =>
          let position = center(card);
          let ordinal = seatIndex + index * Array.length(hands);
          let delay = float_of_int(ordinal * 78);
          let flight =
            canMove && !folded
              ? Some(
                  pitch(table, card, pack, origin, position, delay, ~board=false, ~ordinal),
                )
              : None;
          let arrival = flightLeft(flight);
          boardDelay := Js.Math.max_float(boardDelay^, arrival);
          let reveal =
            canMove && !folded && up
              ? Some(turn(card, arrival -. 45.)) : None;
          save(
            cards,
            card,
            {
              position,
              up,
              folded,
              pitch: flight,
              reveal,
            },
          );
        | Some(state) =>
          if (canMove && folded && !state.folded) {
            /* A folded computer hand arrives redacted, with its SVG already
               removed. Never turn an empty sheet or interrupt its pitch. */
            if (state.up && !up) {
              Option.iter(cancel, state.reveal);
              state.up = false;
            };
            if (flightLeft(state.pitch) == 0.) {
              state.position = center(card);
            };
            if (index == 0) {
              newDiscards := newDiscards^ + Array.length(hand);
            };
            let slot = string_of_int(newDiscards^ - index);
            let target = query(table, ".muck-card:nth-last-child(" ++ slot ++ ")");
            muck(card, state, target, index, handDelay);
          } else if (canMove && up && !state.up && !folded) {
            state.reveal =
              Some(turn(card, handDelay +. float_of_int(index * 65)));
          };
          state.up = up;
          state.folded = folded;
        };
      });
    });
    let board =
      queryAll(table, ".board-cards .playing-card:not(.card-placeholder)");
    Js.Array.from(board)
    ->Js.Array.forEachi(~f=(card, index) => {
        switch (get(cards, card)) {
        | Some(previous) =>
          boardDelay :=
            Js.Math.max_float(boardDelay^, flightLeft(previous.pitch))
        | None =>
          let position = center(card);
          let flight =
            canMove
              ? Some(
                  pitch(
                    table,
                    card,
                    pack,
                    origin,
                    position,
                    boardDelay^,
                    ~board=true,
                    ~ordinal=privateCards + index,
                  ),
                )
              : None;
          save(
            cards,
            card,
            {
              position,
              up: true,
              folded: false,
              pitch: flight,
              reveal: None,
            },
          );
          if (canMove) {
            turn(card, flightLeft(flight) -. 85.)->ignore;
            /* Fan out the flop, then give the turn and river separate beats. */
            boardDelay := boardDelay^ +. (index < 2 ? 82. : 307.);
          };
        }
      });
  };
};

[@melange_only]
let animateTable = (table, dealer) => Motion.animateTable(table, dealer);
