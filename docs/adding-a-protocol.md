# Adding a protocol

A protocol is one class that implements `sekimori::protocol::Protocol`
(`src/core/protocol/protocol.hpp`), plus one line in the registry (`src/core/protocol/protocol.cpp`).
Everything else works for it without changes: scenarios and their verdicts, the built-in server
(listeners, `data:`, `simulate:`, faults), the HTTP API and the UI.

`tests/test_protocol.cpp` is a complete small example: a tag-based text protocol ("test-tags")
written only against the public interface, with its own keys, an extra UDP channel and its own
fault action. `src/core/modbus/protocol.cpp` and `src/core/fins/protocol.cpp` are real ones.

A client that sends one request and waits for its response can derive from
`protocol::RequestClient` (`src/core/protocol/request_client.hpp`): it keeps the queue, the timeout,
the time taken and the log, and runs a handshake before the first request when the protocol needs
one (FINS/TCP's node addresses). The protocol only builds the bytes and reads what arrives.

## Who does what

| common (do not write it again) | the protocol |
|---|---|
| opens channels: TCP, UDP, serial, built-in (`src/core/transport`) | cuts frames, encodes and decodes messages |
| listens where the server file says, plus `extra_listeners()` | sessions and handshakes |
| holds the server's values (`protocol::Memory`) | says which areas there are (`areas()`) |
| reads the common scenario keys (`name`, `target`, `timeout_ms`, `server`, `steps`, `expect`, ...) | reads its own keys and a step's `request:` |
| judges a step: status, code, values, time, response bytes | fills in a `protocol::Result` |
| picks the fault rule for a request (`FaultInjector::select`) | applies its own fault actions |
| byte-level faults (`protocol::send_faulted`) | calls it with the response |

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

1. **Options.** Derive from `protocol::Options` for what your server and client read from YAML
   (`unit`, `tags`, `slot`, ...). List the key names in `server_keys()` / `client_keys()`;
   the common parser rejects any other unknown key. Parse them in `parse_server_options` /
   `parse_client_options`. Throw with `yaml_util::fail(node, message)` so the user sees the line.
2. **Channels.** `transports()` lists what the protocol runs over (`tcp`, `udp`, `serial`), the
   usual one first. The UI offers only these for a server's `listen:` and a scenario's `target:`
   (a built-in target is always allowed) and picks the first for a new server; the config reader
   refuses any other. Modbus TCP: `tcp`, `udp`. Modbus RTU: `serial`, `tcp`, `udp`.
3. **Areas.** `areas(server_options)` returns the fixed areas or the declared tags.
4. **Requests.** Derive from `protocol::Request`. `parse_request(node, client_options)` reads a
   step's `request:` mapping. `request_form()` returns `"yaml"` (the UI shows a text box for the
   request) unless the UI has a form for your protocol.
5. **Server.** `create_server(io, settings)` returns a `protocol::Server`. `attach(channel, role)`
   is called for every connection, UDP peer or serial port; answer on that channel. For each
   request, `settings.faults->select(FaultRequest{function, unit, area, address, count})` gives
   the fault rule (or none). Fill in the area (or tag) and the addresses the request reads or
   writes, so rules with `area:` / `address:` work (Modbus: `modbus::fault_request`). Apply your
   own actions to the response, then call `protocol::send_faulted(io, channel, bytes, rule)`.
   `stop()` closes every attached channel. Handlers run on the io_context's thread.
6. **Client.** `create_client(io, main_channel, settings)` returns a `protocol::Client`.
   `request(req, done)` calls `done` exactly once with a `Result`:
   - `ok`, `exception` (the device refused: put its code in `exc_code`), `timeout` (no fitting
     answer within `settings.timeout_ms`), `error` (a broken answer, the channel closed, ...).
   - `values` are the numbers read, `request` / `response` the bytes, `elapsed_ms` the time.
   Document when each happens in README.md, as Modbus does.
7. **Faults.** `parse_function` / `function_names` / `function_name` map a fault rule's
   `function:` to your command codes (CIP services, ...). `supports(action)` says which actions
   you implement beyond the common byte-level ones (`exception`, `wrong_unit`, `bad_checksum`, ...).
   The UI only offers those.
8. **Register it.** Add it to the registry in `src/core/protocol/protocol.cpp`, next to
   `modbus::make_protocols()`, and add the source files to `src/CMakeLists.txt`.
9. **Messages.** Write messages in English with `tr()`; add the Japanese to
   `src/core/i18n_ja.cpp` (`python3 tools/check_i18n.py`).
10. **Tests and examples.** Unit tests in `tests/`, a scenario against the built-in server in
   `examples/`, and README sections for its keys and request.

## Extra channels

Some protocols use more than one channel. `extra_listeners(server_options)` returns the channels
the server listens on besides the main endpoint (same host), each with a `role`. Your server's
`attach` gets that role. A client opens them with `settings.open_channel(spec, callback)`: to the
target's host, or to the built-in server when the target is `builtin`.

## How EtherNet/IP fits

`src/core/enip` is the tag protocol example (`tests/test_enip.cpp`, `examples/enip-builtin.yaml`).

| EtherNet/IP | sekimori |
|---|---|
| explicit messaging, TCP 44818 | the main channel; `default_port()` 44818 |
| RegisterSession, Forward Open | the client's handshake (`protocol::RequestClient`); the server answers them on the main channel |
| implicit I/O, UDP 2222 | not done; it would be `extra_listeners()` → `{ role: "io", type: "udp", port: 2222 }` |
| tags (`Speed`, `Counts[3]`) and their CIP types | `address_style()` Tags; `areas()` from `tags:` |
| `request: { read: Speed, count: 1 }` / `{ write: Speed, value: 1.5 }` | `parse_request` |
| CIP general status | `exc_code`, so `expect: { exception: 5 }` works |
| CIP services (0x4C Read Tag, 0x4D Write Tag, ...) | `parse_function` (`read_tag`, `write_tag`, ...) |
| a wrong session handle, sender context, reply service | the common fault actions (`wrong_unit`, `wrong_transaction_id`, `wrong_function`) |
