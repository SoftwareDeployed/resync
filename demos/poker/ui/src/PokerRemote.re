[@melange_only]
module Browser = {
  external setTimeout: (unit => unit, int) => int = "setTimeout";
  external clearTimeout: int => unit = "clearTimeout";
};

[@melange_only]
module Reader = {
  type pending = {
    id: int,
    summary: PokerArchive.summary,
    reply: result(PokerArchive.hand, unit) => unit,
    timer: int,
  };

  /* One review at a time. Request IDs keep increasing across table resets;
     the generation also invalidates reads held by a previous render. */
  let create = (ready, send, publish, reconstruct) => {
    let generation = ref(0);
    let serial = ref(0);
    let pending = ref(None: option(pending));
    let cancel = id => switch (pending^) {
    | Some(request) when request.id == id =>
      Browser.clearTimeout(request.timer);
      pending := None;
    | _ => ()
    };
    let failPending = () => switch (pending^) {
    | Some(request) => cancel(request.id); request.reply(Error())
    | None => ()
    };
    let archive = summaries => {
      let scope = generation^;
      let read: PokerArchive.read = (number, reply) => {
        switch (Array.find_opt((hand: PokerArchive.summary) => hand.number == number, summaries)) {
        | Some(summary) when scope == generation^ && ready() =>
          failPending();
          serial := serial^ + 1;
          let id = serial^;
          let timer = Browser.setTimeout(() => {
            cancel(id);
            reply(Error());
          }, 15000);
          pending := Some({id, summary, timer, reply});
          try {
            send(PokerIntent.replay(number, id));
          } {
          | _ => failPending()
          };
          () => cancel(id);
        | _ => reply(Error()); () => ()
        };
      };
      publish(({summaries, read}: PokerArchive.source));
    };
    let reset = () => {
      generation := generation^ + 1;
      failPending();
      archive([||]);
    };
    let receive = (id, number, events) => switch (pending^) {
    | Some(request) when request.id == id =>
      cancel(id);
      let result = try {
        /* Keep the authorized summary (including its diagnostic UUID) while
           using only the table-scoped hand number as the replay selector. */
        if (request.summary.number != number) {
          Error();
        } else {
          switch (reconstruct(events())) {
          | Ok((hand: PokerArchive.hand)) when hand.summary.number == number =>
            Ok({...hand, summary: request.summary})
          | _ => Error()
          };
        };
      } {
      | _ => Error()
      };
      request.reply(result);
    | _ => ()
    };
    (archive, receive, reset, failPending);
  };
};
