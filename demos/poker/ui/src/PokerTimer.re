/* Observe the native deadline locally, without per-second server traffic.
   A clock without a private turn ID is always silent and read-only. */
[@melange_only]
module Browser = {
  external setInterval: (unit => unit, int) => int = "setInterval";
  external clearInterval: int => unit = "clearInterval";

  type context;
  type node;
  type param;
  [@mel.new] external create: unit => context = "AudioContext";
  [@mel.send] external resume: context => Js.Promise.t(unit) = "resume";
  [@mel.get] external time: context => float = "currentTime";
  [@mel.get] external destination: context => node = "destination";
  [@mel.send] external oscillator: context => node = "createOscillator";
  [@mel.send] external volume: context => node = "createGain";
  [@mel.get] external frequency: node => param = "frequency";
  [@mel.get] external gain: node => param = "gain";
  [@mel.send] external set: (param, float, float) => unit = "setValueAtTime";
  [@mel.send] external ramp: (param, float, float) => unit = "linearRampToValueAtTime";
  [@mel.send] external connect: (node, node) => unit = "connect";
  [@mel.send] external start: (node, float) => unit = "start";
  [@mel.send] external stop: (node, float) => unit = "stop";
  [@mel.get] external state: context => string = "state";
  let audio: ref(option(context)) = ref(None);
  let note = (ctx, hz, offset) => {
    let voice = oscillator(ctx);
    let level = volume(ctx);
    let at = time(ctx) +. offset;
    set(frequency(voice), hz, at);
    set(gain(level), 0., at);
    ramp(gain(level), 0.11, at +. 0.012);
    ramp(gain(level), 0., at +. 0.18);
    connect(voice, level);
    connect(level, destination(ctx));
    start(voice, at);
    stop(voice, at +. 0.2);
  };
};

/* Browsers require a user gesture to unlock audio. Never queue a belated
   chime if the browser suspended the context in the background. */
[@melange_only]
let unlock = () =>
  try {
    let ctx = switch (Browser.audio^) {
    | Some(existing) => existing
    | None =>
      let ctx = Browser.create();
      Browser.audio := Some(ctx);
      ctx;
    };
    if (Browser.state(ctx) == "suspended") {
      Browser.resume(ctx) |> Js.Promise.catch(_ => Js.Promise.resolve()) |> ignore;
    };
  } {
  | _ => ()
  };

[@native_only]
let unlock = () => ();

[@melange_only]
let chime = () =>
  try {
    switch (Browser.audio^) {
    | Some(ctx) when Browser.state(ctx) == "running" =>
      Browser.note(ctx, 660., 0.);
      Browser.note(ctx, 880., 0.21);
    | _ => ()
    };
  } {
  | _ => ()
  };

[@native_only]
let chime = () => ();

[@melange_only]
let tick = update => {
  let id = Browser.setInterval(update, 200);
  Some(() => Browser.clearInterval(id));
};

[@native_only]
let tick = _ => None;

let seconds = ms => (ms + 999) / 1000;
let duration = ms => string_of_int(seconds(ms)) ++ "s";

[@react.component]
let make = (~clock: PokerStreamClient.clock, ~mine: bool, ~alerts: bool, ~requestTime) => {
  let (now, setNow) = React.useState(PokerStreamClient.now);
  React.useEffect0(() => tick(() => setNow(_ => PokerStreamClient.now())));
  let elapsed = max(0, int_of_float(now -. clock.receivedAt));
  let left = max(0, clock.remainingMs - elapsed);
  let owner = mine && clock.turn > 0;
  let urgent = left <= 5000 && left > 0;
  let warned = React.useRef(false);
  React.useEffect2(
    () => {
      if (urgent && !warned.current && owner && alerts) {
        chime();
      };
      warned.current = urgent;
      None;
    },
    (urgent, owner),
  );

  /* The server grants time, then debits only the part actually used. */
  let earning = min(elapsed, clock.regularMs);
  let credits = clock.refillMs > 0 && earning >= clock.refillMs
    ? 1 + (earning - clock.refillMs) / 15000 : 0;
  let refill = max(0, clock.refillMs + credits * 15000 - earning);
  let spent = max(0, elapsed - clock.regularMs);
  let bank = max(0, min(30000, clock.bankMs + credits * 1000) - spent);
  let grant = min(10000, bank - max(0, clock.reservedMs - spent));
  let available = owner && left <= 10000 && left > 0 && grant > 0;
  <div className={urgent ? "turn-time clock-urgent" : "turn-time"}>
    <span className="turn-seconds" role="timer" ariaLive="off"> {React.string(duration(left))} </span>
    {owner
       ? <>
           <span className="bank-balance">
             {React.string(bank > 0 ? "Bank " ++ duration(bank)
               : refill > 0 ? "Refill " ++ duration(refill) : "Bank empty")}
           </span>
           {available
              ? <button className="bank-action" type_="button"
                  ariaLabel={"Use up to " ++ string_of_int(seconds(grant)) ++ " seconds from time bank"}
                  onClick={_ => requestTime(clock.turn)}>
                  {React.string("+" ++ duration(grant))}
                </button>
              : React.null}
         </>
       : React.null}
  </div>;
};
