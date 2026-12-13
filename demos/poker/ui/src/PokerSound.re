type cue =
  | Shuffle
  | Deal
  | Fold
  | Chips
  | Win;

let cueName = cue =>
  switch (cue) {
  | Shuffle => "shuffle"
  | Deal => "deal"
  | Fold => "fold"
  | Chips => "chips"
  | Win => "win"
  };

[@melange_only]
module Audio = {
  type t;
  [@mel.new] external make: string => t = "Audio";
  [@mel.set] external setPreload: (t, string) => unit = "preload";
  [@mel.set] external setTime: (t, float) => unit = "currentTime";
  [@mel.send] external pause: t => unit = "pause";
  [@mel.send] external play: t => Js.Promise.t(unit) = "play";

  let enabled = ref(false);
  let cache: Js.Dict.t(t) = Js.Dict.empty();
  let file = fun
    | "shuffle" => "card-shuffle.ogg"
    | "deal" => "card-slide-6.ogg"
    | "fold" => "card-slide-1.ogg"
    | "chips" => "chips-collide-1.ogg"
    | "win" => "chips-collide-2.ogg"
    | _ => invalid_arg("Unknown sound cue");

  let get = cue =>
    switch (Js.Dict.get(cache, cue)) {
    | Some(audio) => audio
    | None =>
      let audio = make(UniversalRouter.publicPath("/static/sounds/") ++ file(cue));
      setPreload(audio, "auto");
      Js.Dict.set(cache, cue, audio);
      audio;
    };

  let reset = audio =>
    try {
      pause(audio);
      setTime(audio, 0.0);
    } {
    | _ => ()
    };
};

[@melange_only]
let setEnabled = nextEnabled => {
  Audio.enabled := nextEnabled;
  if (!nextEnabled) {
    Audio.cache->Js.Dict.values->Js.Array.forEach(~f=Audio.reset);
  };
};

[@native_only]
let setEnabled = _enabled => ();

[@melange_only]
let playNamed = cue =>
  if (Audio.enabled^) {
    try {
      let audio = Audio.get(cue);
      Audio.reset(audio);
      Audio.play(audio)
      |> Js.Promise.catch(_ => Js.Promise.resolve())
      |> ignore;
    } {
    | _ => ()
    };
  };

[@native_only]
let playNamed = _cue => ();

let play = cue => playNamed(cueName(cue));
