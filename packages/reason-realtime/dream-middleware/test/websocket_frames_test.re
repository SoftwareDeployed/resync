/* Dream reads WebSocket frames through httpun-ws. Release 0.2.0 hands the
   application only the first two frames of a socket read and then stays one
   frame behind for the life of the connection, so a command waits for the
   client's next ping. It also keeps a connection that both sides have closed.
   dune-project pins the fixes (anmonteiro/httpun-ws#83 and #86).

   If this suite fails, the switch still has the unpinned library:
   run scripts/opam-pin-from-dune-project.sh, then `opam install httpun-ws`. */
module Connection = Httpun_ws.Server_connection;

let pinned = "; if not, httpun-ws lacks the fix pinned in dune-project";

/* A masked client frame shorter than 126 bytes. */
let masked = (first, text) => {
  let length = String.length(text);
  assert(length < 126);
  let key = [|0x11, 0x22, 0x33, 0x44|];
  let frame = Bytes.create(6 + length);
  Bytes.set(frame, 0, Char.chr(first));
  Bytes.set(frame, 1, Char.chr(0x80 lor length));
  Array.iteri((index, byte) => Bytes.set(frame, 2 + index, Char.chr(byte)), key);
  String.iteri(
    (index, character) =>
      Bytes.set(frame, 6 + index, Char.chr(Char.code(character) lxor key[index mod 4])),
    text,
  );
  Bytes.to_string(frame);
};
let masked_text = masked(0x81);

/* Collect each message as Dream does: read the payload to its end. */
let connect = delivered => {
  let connection =
    Connection.create_websocket(_socket => {
      Httpun_ws.Websocket_connection.frame: (~opcode as _, ~is_fin as _, ~len as _, payload) => {
        let text = Buffer.create(16);
        let rec read = () =>
          Httpun_ws.Payload.schedule_read(
            payload,
            ~on_eof=() => delivered := [Buffer.contents(text), ...delivered^],
            ~on_read=(bytes, ~off, ~len) => {
              Buffer.add_string(text, Bigstringaf.substring(bytes, ~off, ~len));
              read();
            },
          );
        read();
      },
      eof: (~error as _=?, ()) => (),
    });
  ignore(Connection.next_read_operation(connection));
  connection;
};

/* One socket read. The runtime asks for the next operation once and then
   blocks in the following read, so nothing else can release a frame. */
let feed = (connection, bytes) => {
  let length = String.length(bytes);
  let buffer = Bigstringaf.of_string(~off=0, ~len=length, bytes);
  let consumed = Connection.read(connection, buffer, ~off=0, ~len=length);
  Alcotest.(check(int))("the read is consumed", length, consumed);
  Connection.next_read_operation(connection);
};
let read = (connection, messages) =>
  ignore(feed(connection, String.concat("", List.map(masked_text, messages))));

let messages = Alcotest.(list(string));

let burst = () => {
  let delivered = ref([]);
  let connection = connect(delivered);
  let opening = ["ping", "select", "attach"];
  read(connection, opening);
  Alcotest.check(
    messages, "every frame of one read reaches the application" ++ pinned,
    opening, List.rev(delivered^),
  );
};

let steady = () => {
  let delivered = ref([]);
  let connection = connect(delivered);
  let sent = ref([]);
  List.iter(
    batch => {
      read(connection, batch);
      sent := sent^ @ batch;
      Alcotest.check(
        messages, "no frame waits for a later read" ++ pinned,
        sent^, List.rev(delivered^),
      );
    },
    [["a", "b"], ["c"], ["d", "e"], ["f"]],
  );
};

/* A client waits until the server ends the connection (RFC 6455, 5.5.1). */
let closing = () => {
  let socket = ref(None);
  let connection =
    Connection.create_websocket(opened => {
      socket := Some(opened);
      {
        Httpun_ws.Websocket_connection.frame: (~opcode as _, ~is_fin as _, ~len as _, _payload) => (),
        eof: (~error as _=?, ()) => (),
      };
    });
  Httpun_ws.Wsd.close(~code=`Normal_closure, Option.get(socket^));
  let ended = feed(connection, masked(0x88, "\003\232")) == `Close;
  Alcotest.(check(bool))("the server ends the connection" ++ pinned, true, ended);
};

let suite = (
  "websocket frames",
  [
    Alcotest.test_case("three frames in one socket read are all delivered", `Quick, burst),
    Alcotest.test_case("repeated two-frame reads leave no backlog", `Quick, steady),
    Alcotest.test_case("a connection that both sides have closed ends", `Quick, closing),
  ],
);
