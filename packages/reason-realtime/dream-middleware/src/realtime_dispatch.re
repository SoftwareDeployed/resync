/* Both Dream transports use these decisions. In particular, an effect
   runs after the reply callback, not as part of the execution guard. */
open Lwt.Syntax;
module Frame = Realtime_frame;

let send_result = (~channel, ~action_id, ~send, result) => {
  let ack = (~error=?, status) => send(Frame.ack(~channel, ~action_id, ~status, ~error?, ()));
  switch (result) {
  | Mutation_result.NoAck => Lwt.return_unit
  | Ack(Ok(())) => ack("ok")
  | Ack(Error(error)) => ack(~error, "error")
  | Ack_after_commit(after_commit) =>
    let* () = ack("ok");
    Lwt.catch(after_commit, exn => {
      Printf.eprintf("[resync] after_commit failed for %s: %s\n%!", action_id, Printexc.to_string(exn));
      Lwt.return_unit;
    });
  };
};

let mutation = (~execute: Realtime_actions.t, ~channel, ~send, ~close, request, frame) =>
  switch (frame) {
  | Frame.Mutation(_, action) =>
    let* result = execute(request, ~channel, action);
    send_result(~channel, ~action_id=action.action_id, ~send, result);
  | InvalidMutation(_, action_id, error) =>
    let* () = send(Frame.ack(~channel, ~action_id, ~status="error", ~error, ()));
    close();
  | _ => Lwt.return_unit
  };

module P = Realtime_membership.Private;

let handle = (
  ~participant=?, ~protocol_error=?,
  ~resolve, ~execute, ~media, ~send, ~close, ~subscribe, ~unsubscribe,
  request, channels, frame,
) => {
  let current = switch (channels) {
  | [first, ..._] => first
  | [] => ""
  };
  let without = channel => List.filter(c => c != channel, channels);
  let unchanged = () => Lwt.return(channels);

  let private_channel = channel => Option.fold(~none=false,
    ~some=s => P.private_channel(s, channel), participant);
  let invalid = () => {
    Option.iter(stop => stop(1008), protocol_error);
    unchanged();
  };
  switch (participant, frame) {
  | (Some(s), _) when !P.live(s) => unchanged()
  | (Some(s), Frame.Ping) when !P.ping(s) => unchanged()
  | (Some(s), Select(channel)) when private_channel(channel) =>
    P.select(s, channel); unchanged()
  | (Some(s), Unsubscribe(channel)) when private_channel(channel) =>
    P.unsubscribe(s, channel); unchanged()
  | (Some(s), Attach(channel, payload)) when private_channel(channel) =>
    P.attach(s, request, channel, payload); unchanged()
  | (Some(s), Command(command)) when private_channel(command.channel) =>
    let* () = P.command(s, command);
    unchanged();
  | (Some(s), InvalidPrivate(Some(channel)) | Mutation(Some(channel), _)
              | InvalidMutation(Some(channel), _, _)) when private_channel(channel) =>
    P.reject(s, channel, Resync); unchanged()
  | (Some(_), (Malformed | InvalidPrivate(_) | Attach(_) | Command(_))) => invalid()
  | (Some(s), Mutation(None, _)) when channels == [] && P.occupied(s) => unchanged()
  | _ => switch (frame) {
  | Frame.Ping =>
    let* () = send(Frame.pong);
    unchanged();
  | Select(selection) =>
    let* resolved = resolve(request, selection);
    switch (resolved) {
    | _ when Option.fold(~none=false, ~some=s => !P.live(s), participant) => unchanged()
    | None => unchanged()
    | Some(channel) when private_channel(channel) => invalid()
    | Some(channel) =>
      let* subscribed = subscribe(channel);
      switch (subscribed) {
      | None => unchanged()
      | Some(id) => Lwt.return([id, ...without(id)])
      };
    };
  | Unsubscribe(channel) =>
    let* () = unsubscribe(channel);
    Lwt.return(without(channel));
  | Mutation(Some(channel), action) when !List.mem(channel, channels) =>
    /* An explicit target must already belong to this socket. Never redirect
       a stale writer to the last selected query, or touch its receipt. */
    let* () = send(Frame.ack(
      ~channel, ~action_id=action.action_id, ~status="error", ~error="Not subscribed", (),
    ));
    unchanged();
  | Mutation(_, _) | InvalidMutation(_, _, _) =>
    let channel = switch (frame) {
    | Mutation(Some(id), _) | InvalidMutation(Some(id), _, _) => id
    | _ => current
    };
    let* () = mutation(~execute, ~channel, ~send, ~close, request, frame);
    unchanged();
  | Media(payload) =>
    switch (media, channels) {
    | (Some(handler), [channel, ..._]) =>
      let* result = handler(request, channel, payload);
      switch (result) {
      | Ok(()) => unchanged()
      | Error(message) =>
        let* () = send(Frame.error(message));
        let* () = close();
        unchanged();
      };
    | _ => unchanged()
    };
  | Malformed =>
    let* () = send(Frame.ack(
      ~channel=current, ~action_id="", ~status="error", ~error="Unknown message", (),
    ));
    unchanged();
  | Attach(_) | Command(_) | InvalidPrivate(_) | Ignore => unchanged()
    }
  };
};
