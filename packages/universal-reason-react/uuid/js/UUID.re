[@melange_only]
[@mel.module "uuidv7"]
external uuidv7: unit => string = "uuidv7";

[@melange_only]
[@mel.scope "Number"]
external parseIntBase: (string, int) => float = "parseInt";

[@melange_only]
let makeJs = () => uuidv7();

[@melange_only]
let timestampJs = (uuid: string) => {
  // UUIDv7 format: 018ff67f-07cc-7e8b-8f5e-1f8c3e5b7a9b
  // First 48 bits (12 hex chars) are the Unix timestamp in milliseconds
  // Characters 0-7 (before first dash) + characters 9-12 (after first dash)
  if (String.length(uuid) < 13 || String.get(uuid, 8) != '-') {
    0.0;
  } else {
    let hexPart1 = String.sub(uuid, 0, 8);   // First 8 hex chars
    let hexPart2 = String.sub(uuid, 9, 4);   // Next 4 hex chars (after first dash)
    let timestamp = parseIntBase(hexPart1 ++ hexPart2, 16);

    timestamp == timestamp ? timestamp : 0.0;
  };
};

[@native_only]
let makeJs = () => {
  let now = Unix.gettimeofday();
  let time_ms = Int64.of_float(now *. 1000.0);
  let rand_state = Random.State.make_self_init();
  Uuidm.v7_non_monotonic_gen(
    ~now_ms=() => time_ms,
    rand_state,
    (),
  )->Uuidm.to_string;
};

[@native_only]
let timestampJs = (uuid: string) => {
  switch (Uuidm.of_string(uuid)) {
  | Some(u) =>
    switch (Uuidm.time_ms(u)) {
    | Some(ms) => Int64.to_float(ms)
    | None => 0.0
    }
  | None => 0.0
  }
};

/* Channels historically allow any UUID-shaped value. Write keys also
   require an assigned version and the RFC 9562 variant. */
let isHexDigit = c =>
  switch (c) {
  | '0' .. '9'
  | 'a' .. 'f'
  | 'A' .. 'F' => true
  | _ => false
  };

let hasValidFormat = value => {
  let rec check = i =>
    switch (i) {
    | 36 => true
    | 8 | 13 | 18 | 23 => String.get(value, i) == '-' && check(i + 1)
    | _ => isHexDigit(String.get(value, i)) && check(i + 1)
    };
  String.length(value) == 36 && check(0);
};

let isValidKey = value =>
  hasValidFormat(value)
  && (
    switch (String.get(value, 14), String.get(value, 19)) {
    | ('1' .. '8', ('8' | '9' | 'a' | 'A' | 'b' | 'B')) => true
    | _ => false
    }
  );

let make = () => makeJs();

let timestamp = uuid => timestampJs(uuid);
