type fetch_event =
  | Chunk(string)
  | Error(string)
  | Done;

[@melange_only]
module Browser = {
  type controller;
  type signal;
  type stream;
  type reader;
  type bytes;
  type decoder;
  type response = {ok: bool, status: int, body: Js.Nullable.t(stream)};
  type result;
  [@mel.get] external finished: result => bool = "done";
  [@mel.get] external value: result => bytes = "value";

  [@mel.new] external controller: unit => controller = "AbortController";
  [@mel.get] external signal: controller => signal = "signal";
  [@mel.send] external abort: controller => unit = "abort";
  external fetch: (string, {.
    "method": string, "body": string, "signal": signal,
    "headers": {. "Content-Type": string},
  }) => Js.Promise.t(response) = "fetch";
  [@mel.send] external getReader: stream => reader = "getReader";
  [@mel.send] external read: reader => Js.Promise.t(result) = "read";
  [@mel.send] external cancel: reader => Js.Promise.t(unit) = "cancel";
  [@mel.new] external decoder: string => decoder = "TextDecoder";
  [@mel.send] external decode: (decoder, bytes, {. "stream": bool}) => string = "decode";
  [@mel.send] external finish: decoder => string = "decode";
  external describe: Js.Promise.error => string = "String";
};

[@melange_only]
let post = (~url: string, ~body: string): StreamPipe.t(fetch_event) => {
  module B = Browser;
  module P = Js.Promise;
  let (let*) = (promise, fn) => P.then_(fn, promise);
  StreamPipe.make(~subscribe=next => {
    /* Each subscription owns its reader. An unsubscribe can race either
       the initial fetch or a read already waiting on the next chunk. */
    let controller = B.controller();
    let reader = ref(None);
    let closed = ref(false);
    let stop = event => {
      if (!closed^) {
        closed := true;
        reader := None;
        next(event);
      };
      P.resolve();
    };
    let start = (response: B.response) =>
      switch (closed^, response.ok, response.body->Js.Nullable.toOption) {
      | (true, _, _) => P.resolve()
      | (_, false, _) => stop(Error("HTTP " ++ string_of_int(response.status)))
      | (_, _, None) => stop(Error("Missing response body"))
      | (_, _, Some(stream)) =>
        let source = B.getReader(stream);
        reader := Some(source);
        let decoder = B.decoder("utf-8");
        let rec pump = () => {
          let* chunk = B.read(source);
          if (closed^) {
            P.resolve();
          } else if (B.finished(chunk)) {
            let tail = B.finish(decoder);
            if (tail != "") {
              next(Chunk(tail));
            };
            stop(Done);
          } else {
            let bytes = B.value(chunk);
            next(Chunk(B.decode(decoder, bytes, {"stream": true})));
            closed^ ? P.resolve() : pump();
          };
        };
        pump();
      };
    B.fetch(url, {
      "method": "POST",
      "headers": {"Content-Type": "application/json"},
      "body": body,
      "signal": B.signal(controller),
    })
    |> P.then_(start)
    |> P.catch(error => stop(Error(B.describe(error))))
    |> ignore;
    () =>
      if (!closed^) {
        closed := true;
        B.abort(controller);
        switch (reader^) {
        | None => ()
        | Some(source) =>
          reader := None;
          B.cancel(source) |> P.catch(_ => P.resolve()) |> ignore;
        };
      }
  });
};

[@native_only]
let post = (~url: string, ~body: string) : StreamPipe.t(fetch_event) => {
  StreamPipe.make(~subscribe=(_next => () => ()));
};
