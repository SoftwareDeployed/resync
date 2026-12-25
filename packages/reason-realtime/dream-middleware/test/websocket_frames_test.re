/* Dream reads WebSocket frames through httpun-ws. Release 0.2.0 hands the
   application only the first two frames of a socket read and then stays one
   frame behind for the life of the connection, so a command waits for the
   client's next ping. dune-project pins the fix (anmonteiro/httpun-ws#83).

   If this suite fails, the switch still has the unpinned library:
   run scripts/opam-pin-from-dune-project.sh, then `opam install httpun-ws`. */
module Connection = Httpun_ws.Server_connection;

let pinned = "; if not, httpun-ws lacks the fix pinned in dune-project";

/* A masked client text frame shorter than 126 bytes. */
let masked_text = text => {
  let length = String.length(text);
  assert(length < 126);
  let key = [|0x11, 0x22, 0x33, 0x44|];
  let frame = Bytes.create(6 + length);
  Bytes.set(frame, 0, Char.chr(0x81));
  Bytes.set(frame, 1, Char.chr(0x80 lor length));
  Array.iteri((index, byte) => Bytes.set(frame, 2 + index, Char.chr(byte)), key);
  String.iteri(
    (index, character) =>
      Bytes.set(frame, 6 + index, Char.chr(Char.code(character) lxor key[index mod 4])),
    text,
  );
  Bytes.to_string(frame);
};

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
let read = (connection, messages) => {
  let bytes = String.concat("", List.map(masked_text, messages));
  let length = String.length(bytes);
  let buffer = Bigstringaf.of_string(~off=0, ~len=length, bytes);
  let consumed = Connection.read(connection, buffer, ~off=0, ~len=length);
  Alcotest.(check(int))("the read is consumed", length, consumed);
  ignore(Connection.next_read_operation(connection));
};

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

let suite = (
  "websocket frames",
  [
    Alcotest.test_case("three frames in one socket read are all delivered", `Quick, burst),
    Alcotest.test_case("repeated two-frame reads leave no backlog", `Quick, steady),
  ],
);
