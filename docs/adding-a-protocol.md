# Adding a protocol

A protocol is one class that implements `sekimori::protocol::Protocol`
(`src/core/protocol/protocol.hpp`), plus one line in the registry (`src/core/protocol/protocol.cpp`).
Everything else works for it without changes: scenarios and their verdicts, the built-in server
(listeners, `data:`, `simulate:`, `links:`, faults), the HTTP API and the UI.

## Quick start

```
python3 tools/new_protocol.py my-proto "My Protocol"            # binary, with a length field
python3 tools/new_protocol.py --ascii my-proto "My Protocol"    # serial text frames
cmake --build build && ./build/tests/sekimori_tests -tc="*My Protocol*"
./build/src/sekimori-cli run examples/my-proto-builtin.yaml
```

The script copies a template into `src/core/my_proto/`, `tests/test_my_proto.cpp` and
`examples/my-proto-builtin.yaml`, and adds them to the CMake files and the registry. Each template
is a whole working protocol: server, client, YAML keys, its own fault actions, tests and a
scenario. It builds and passes as it is; then change its wire format into the real one. `TODO`
marks the places that are about the toy protocol. Both templates are built and tested in CI
(`sekimori_template_tests`, `sekimori_template_ascii_tests`), so they do not go stale.

Pick the template nearer to the real protocol:

| template | the toy protocol | near to |
|---|---|---|
| `tools/protocol_template` (default) | binary over TCP/UDP: id, length, unit, function, address, count | Modbus TCP, SLMP, FINS, EtherNet/IP |
| `tools/protocol_template_ascii` (`--ascii`) | serial text: `@` station command address count values FCS `*` CR, hexadecimal fields, an XOR check, no transaction id | Host Link, MEWTOCOL, KV, CompoWay/F, Fatek |

## The SDK

The parts a protocol is made of. Use them instead of writing the same thing again.

| part | what it does |
|---|---|
| `protocol::ServerBase<State>` (`protocol/server_base.hpp`) | a server's sessions (one per TCP connection, UDP peer, serial port), with your `State` in each; the log (connected, disconnected, every byte in and out, faults); `stop()`. You write `on_data(session, bytes)`. |
| `protocol::FrameCutter` (`protocol/frame_cutter.hpp`) | cuts a byte stream into frames; you only say how long the first frame is (`Measured::frame(n)`, `need_more()`, `bad(error)`). Checks a datagram is exactly one frame. `ServerBase::frames()` does both. |
| `protocol::Delimited` (`protocol/frame_cutter.hpp`) | the measure for frames that end with a byte instead of saying their length: `Delimited("\r", 1024)` (a line), `Delimited("\x03", 512).starts("\x02").trailer(1).restart()` (STX ... ETX and a BCC; junk before STX is cut off as its own frame; an STX before the end starts again). `.lf_after_cr()` takes CR LF as one end. |
| `ServerBase::select_fault` / `reply` | the fault rule for a request (logged), and sending the answer with the rule's byte-level action (delay, no response, corrupt, truncate, garbage, duplicate, split, disconnect). |
| `protocol::ResponseFaults` | your own fault actions as small functions: `exception(code)`, `wrong_transaction_id`, `wrong_unit`, `wrong_function` (before the response is built: `edit`), `bad_checksum(bytes)` (after: `finish`). `protocol::supports_fault` lists them for `Protocol::supports`. |
| `protocol::RequestClient` (`protocol/request_client.hpp`) | a client that sends one request and waits for its answer: queue, timeout, time taken, log, a handshake before the first request (FINS/TCP node addresses, EtherNet/IP sessions). You write `encode` and `on_data`; in `on_data`, `frames(cutter_, data, on_frame)` cuts the frames as `ServerBase::frames()` does and ends the request with Error on bytes that are not a frame. |
| `byte_order.hpp` | `get_be16`, `get_le32`, `put_be16`, `put_le32`, ... for big and little endian fields. |
| `hex_text.hpp` | numbers as hexadecimal text, for ASCII frames: `hex_text(v, digits)`, `put_hex(frame, v, digits)`, `get_hex<T>(text, at, digits)` (nullopt when short or not a digit; `HexCase::Upper` refuses `a`..`f`), `hex_digit(c)`. |
| `checksum.hpp` | the usual checks over a `std::string` or `Bytes`, or a range of it: `sum8`, `xor8`, `lrc8` (the two's complement of the sum), `crc16_ibm` (Modbus RTU; DF1 with init 0), `crc16_ccitt` (S-Bus). Write a text checksum with `hex_text(xor8(text), 2)`. |
| `protocol::Memory` (`protocol/memory.hpp`) | the server's values (areas or tags). Lock `mutex()` around reads and writes. |
| `yaml_util.hpp` | reading YAML keys with line numbers in errors: `integer_in`, `word_value`, `text`, `check_keys`, `fail`. |
| `testing::ServerKit` (`tests/server_kit.hpp`) | a test's server on a loopback channel: `exchange(bytes)` returns the answer, `faults(yaml)` sets rules, `memory_set` / `memory_get`, `logged(kind, text)`. No ports, no threads. |

A server's whole shape:

```cpp
struct SessionState {
  protocol::FrameCutter cutter = make_cutter();  // per connection
};

class Server : public protocol::ServerBase<SessionState> {
 public:
  using ServerBase::ServerBase;

 protected:
  void on_data(const SessionPtr& s, const Bytes& data) override {
    for (auto& frame : frames(s, s->cutter, data)) {
      Request req = parse(frame);
      Response res = process(memory(), req);
      auto rule = select_fault(s, FaultRequest{req.function, req.unit, "words", req.address, req.count});
      protocol::ResponseFaults faults;
      faults.exception = [&](std::uint32_t code) { res.status = code; };
      faults.wrong_unit = [&] { res.unit += 1; };
      faults.edit(rule);
      Bytes out = build(res);
      faults.finish(rule, out);
      reply(s, std::move(out), rule);
    }
  }
};
```

Real ones: `src/core/slmp/protocol.cpp` (the simplest), `src/core/fins/protocol.cpp` (a TCP
handshake and its own error answers), `src/core/enip/protocol.cpp` (sessions and connections in the
session state), `src/core/modbus/server.cpp` (its own framer: RTU frames also end at a gap).
`tests/test_protocol.cpp` is a text protocol with an extra channel, written in a test.

## Who does what

| common (do not write it again) | the protocol |
|---|---|
| opens channels: TCP, UDP, serial, built-in (`src/core/transport`) | cuts frames (measures them), encodes and decodes messages |
| listens where the server file says, plus `extra_listeners()` | sessions and handshakes |
| holds the server's values (`protocol::Memory`) | says which areas there are (`areas()`) |
| reads the common scenario keys (`name`, `target`, `timeout_ms`, `server`, `steps`, `expect`, ...) | reads its own keys and a step's `request:` |
| judges a step: status, code, values, time, response bytes | fills in a `protocol::Result` |
| picks the fault rule for a request (`select_fault`) | says what a request touches (`FaultRequest`) |
| byte-level faults (`reply`) | where its own fault actions change the response (`ResponseFaults`) |

## Values: one model for registers and tags

The server's values are a list of **areas**. Each area has a name, a type and a size:

| protocol | areas |
|---|---|
| Modbus | four fixed areas: `coils` (BOOL, 65536), `discrete_inputs` (BOOL), `holding_registers` (UINT), `input_registers` (UINT) |
| a tag protocol (EtherNet/IP, ...) | one area per tag, declared in the server file: `tags: { Speed: REAL, Counts: "DINT[10]" }` |

Types: `BOOL`, `SINT`, `INT`, `DINT`, `LINT`, `USINT`, `UINT`, `UDINT`, `ULINT`, `REAL`, `LREAL`
(the IEC 61131-3 / CIP elementary types). An address is an index in the area (0 for a scalar tag).

`address_style()` tells the UI how to show them: `Registers` (an area picker and addresses) or
`Tags` (a tag name). `data:`, `simulate:` and the memory API use the same names for both.

Values travel as JSON numbers. `Memory::set_json` checks them against the type: signed types take
their range; unsigned types also take negative numbers as their bit pattern (UINT -1 is 65535);
BOOL takes 0 / 1; REAL takes what fits a float.

Lock `Memory::mutex()` while reading or writing it: `simulate:` and the HTTP API change it from
other threads.

## Steps

The template has each of these done; this is what to change in it.

1. **Options.** Derive from `protocol::Options` for what your server and client read from YAML
   (`unit`, `tags`, `slot`, ...). List the key names in `server_keys()` / `client_keys()`;
   the common parser rejects any other unknown key. Parse them in `parse_server_options` /
   `parse_client_options`. Throw with `yaml_util::fail(node, message)` so the user sees the line.
   For the keys the form should show, return fields from `server_fields()` / `client_fields()`
   (`number_field`, `choice_field`, `switch_field`, `text_field`; labels with `tr()`). The UI shows
   exactly these, with your choices: it knows no key names. Keys without a field (lists, maps) are
   written in the YAML.
2. **Channels.** `transports()` lists what the protocol runs over (`tcp`, `udp`, `serial`), the
   usual one first. The UI offers only these for a server's `listen:` and a scenario's `target:`
   (a built-in target is always allowed) and picks the first for a new server; the config reader
   refuses any other. Modbus TCP: `tcp`, `udp`. Modbus RTU: `serial`, `tcp`, `udp`.
3. **Areas.** `areas(server_options)` returns the fixed areas or the declared tags.
4. **Requests.** Derive from `protocol::Request`. `parse_request(node, client_options)` reads a
   step's `request:` mapping. `request_form()` returns `"yaml"` (the UI shows a text box for the
   request) unless the UI has a form for your protocol.
5. **Server.** Derive from `protocol::ServerBase<State>` and return it from `create_server`.
   In `on_data`, cut frames (`frames(s, s->cutter, data)`), answer from `memory()`, and for each
   request call `select_fault(s, FaultRequest{function, unit, area, address, count})`. Fill in the
   area (or tag) and the addresses the request reads or writes, so rules with `area:` /
   `address:` work (Modbus: `modbus::fault_request`). Apply your own actions with
   `ResponseFaults`, then `reply(s, bytes, rule)`. Handlers run on the io_context's thread.
   A protocol that must answer a broken stream itself (FINS/TCP sends an error and closes) calls
   the cutter's `feed` directly.
6. **Client.** Derive from `protocol::RequestClient` and return it from `create_client`.
   It calls `complete(result)` once per request with a `Result`:
   - `ok`, `exception` (the device refused: put its code in `exc_code`), `timeout` (no fitting
     answer within `settings.timeout_ms`; `RequestClient` does this), `error` (a broken answer,
     the channel closed, ...).
   - `values` are the numbers read, `response` the bytes (`RequestClient` fills in `request` and
     `elapsed_ms`).
   An answer to another request (a wrong id) is discarded, not completed: the request then times
   out, as a real client would. Document when each status happens in README.md, as Modbus does.
7. **Faults.** `parse_function` / `function_names` / `function_name` map a fault rule's
   `function:` to your command codes (CIP services, ...). `supports(action)` says which actions
   you implement beyond the common byte-level ones: `protocol::supports_fault(action, {...})` with
   the actions you set in `ResponseFaults`. The UI only offers those.
8. **Register it.** `tools/new_protocol.py` does it: the registry in
   `src/core/protocol/protocol.cpp`, the source in `src/CMakeLists.txt`, the test in
   `tests/CMakeLists.txt`.
9. **Messages.** Write messages in English with `tr()`; add the Japanese to
   `src/core/i18n_ja.cpp` (`python3 tools/check_i18n.py`). The template's messages already have
   theirs.
10. **Tests and examples.** Server bytes in and out with `testing::ServerKit` (a manual's example
    frames are the best test), the client and server together with a scenario against the
    built-in server in `examples/`, and README sections for its keys and request. CI runs every
    `examples/*-builtin.yaml`.

## Extra channels

Some protocols use more than one channel. `extra_listeners(server_options)` returns the channels
the server listens on besides the main endpoint (same host), each with a `role`. Your server's
`attach` gets that role. A client opens them with `settings.open_channel(spec, callback)`: to the
target's host, or to the built-in server when the target is `builtin`. A listener's port 0 is the main
endpoint's port, and `optional: true` lets the server start when the port is taken.

A server that must send first on an extra UDP listener (before the peer has sent anything)
calls `settings.open_peer(role, host, port, error)`: it gets a channel from that listener to the
address, attached as that role. EtherNet/IP sends its I/O data to the scanner this way. A session
whose bytes come every few milliseconds can keep them out of the log (`ServerBase::log_traffic`).

## How EtherNet/IP fits

`src/core/enip` is the tag protocol example (`tests/test_enip.cpp`, `examples/enip-builtin.yaml`).

| EtherNet/IP | sekimori |
|---|---|
| explicit messaging, TCP 44818 | the main channel; `default_port()` 44818 |
| List Identity over UDP, on the same port | `extra_listeners()` → `{ role: "discovery", type: "udp", port: 0, optional: true }` |
| RegisterSession, Forward Open | the client's handshake (`protocol::RequestClient`); the server answers them on the main channel |
| implicit I/O, UDP 2222 (adapter side, `src/core/enip/io.*`) | `extra_listeners()` → `{ role: "io", type: "udp", port: 2222 }` when the server file declares `assemblies:`; the server sends first with `settings.open_peer("io", host, port)`, and turns off the byte log of that role (`ServerBase::log_traffic`) |
| tags (`Speed`, `Counts[3]`) and their CIP types | `address_style()` Tags; `areas()` from `tags:` |
| `request: { read: Speed, count: 1 }` / `{ write: Speed, value: 1.5 }` | `parse_request` |
| CIP general status | `exc_code`, so `expect: { exception: 5 }` works |
| CIP services (0x4C Read Tag, 0x4D Write Tag, ...) | `parse_function` (`read_tag`, `write_tag`, ...) |
| a wrong session handle, sender context, reply service | the common fault actions (`wrong_unit`, `wrong_transaction_id`, `wrong_function`) |
