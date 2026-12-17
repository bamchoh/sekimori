# sekimori

A test tool for FA communication protocols. sekimori talks to a device as a client or plays the
device as a server, and it can misbehave on purpose: delay, stay silent, corrupt a frame, answer
with an error code, drop the connection. Scenarios written in YAML say what to send and what should
come back, and each step gets a pass or fail verdict, for the normal cases and the abnormal ones.

Named after the 関守 (sekimori), the guard of a checkpoint on the old Japanese roads.

[日本語](README.ja.md)

## Status

Milestone 5: the core, Modbus TCP / RTU, fault injection, scenarios with verdicts, a command line
runner, and a window where scenarios and server files are edited in a form (or as YAML), run
with live results, and the built-in server's values and faults seen and changed while it runs.
The built-in server can change values by itself (counters, blinking bits, random readings) and
keep them between runs. Messages and the UI are in Japanese or English. Protocols plug into a common interface, for
register protocols like Modbus and tag protocols like EtherNet/IP alike
([docs/adding-a-protocol.md](docs/adding-a-protocol.md)); more protocols come next.

sekimori runs on Windows only. The window is drawn by WebView2 (the Microsoft Edge WebView2
Runtime, part of Windows 10 / 11 as installed by Windows Update; otherwise install it from
Microsoft).

## Build

Needs Windows, CMake 3.20+, Visual Studio 2022 (MSVC) and Node.js 20+ (npm builds the UI in `web/`
into one HTML file that the program carries).
Libraries (asio, yaml-cpp, nlohmann/json, doctest, webview) are downloaded at configure time when
they are not installed. To build without Node.js, pass a UI built elsewhere:
`-DSEKIMORI_WEB_HTML=path/to/index.html`.

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

The programs are in `build/src/Release/`: `sekimori.exe` (the window) and `sekimori-cli.exe`
(the command line).

The core and `sekimori-cli` also build on Linux; CI uses that only to run the tests with sanitizers.

## Use

```
sekimori.exe [--workspace DIR] [--server server.yaml] [--lang ja|en]
sekimori-cli.exe run <scenario.yaml> [--json] [--verbose]
```

The language defaults to the `SEKIMORI_LANG` variable, then the system's language; the window has
its own switch too.

- `sekimori.exe` opens the window. Files are read from and saved to the workspace folder
  (default: `Documents\sekimori`, made when missing); other files on the PC can be opened and saved
  too. `--server` starts the built-in server for a device under test to connect to.
  It takes a server file or a scenario: a scenario's `server:` section listens where its `target`
  points, or on 127.0.0.1:502 when the target is `builtin`. "Start as server" in the window does
  the same. To be a Modbus TCP server for other machines, press "New server" (it listens on
  0.0.0.0:502) and "Start as server", and allow sekimori in the Windows Firewall prompt. A server
  file is started, not run: "Run" is only for scenarios. Behind the window, the program answers its HTTP API on 127.0.0.1 at a free port, for
  the window only; nothing listens on other addresses. `SEKIMORI_DEVTOOLS=1` opens the developer
  tools.
- `sekimori-cli.exe run` runs a scenario and prints the verdicts. The exit code is 0 only when
  every step passes, so it can run in CI. `--json` prints the result with every request and
  response.

## Scenarios

```yaml
name: read and timeout
protocol: modbus-tcp            # or modbus-rtu
target: { type: builtin }       # tcp / udp (host, port), serial (port, baud_rate, data_bits, parity, stop_bits)
unit: 1
timeout_ms: 300
server:                         # the built-in server; listens where target points unless listen is given
  unit: 1
  data:
    holding_registers: { 0: [100, 200, 300] }
    coils: { 0: [1, 0, 1] }
  faults: []                    # faults for every step
steps:
  - name: normal read
    request: { function: read_holding_registers, address: 0, count: 3 }
    expect: { status: ok, values: [100, 200, 300], max_ms: 100 }
  - name: server does not answer
    faults: [ { action: no_response } ]     # for this step only
    request: { function: read_holding_registers, address: 0, count: 1 }
    expect: { status: timeout }
  - name: raw PDU
    request: { raw: "2B 0E 01 00" }
    expect: { exception: 1 }
  - wait_ms: 500
  - reconnect: true
```

`target: { type: builtin }` connects to the built-in server in memory, without a port.
To test a real device, point `target` at it and leave out `server`.

The keys above except `unit` and `request:` are common to every protocol. `unit` is Modbus's own
key (the server's `unit` too), and each protocol reads its own `request:`.

**Values:** the server's values are areas with a type. Modbus has four fixed areas: `coils` and
`discrete_inputs` (BOOL), `holding_registers` and `input_registers` (UINT, 65536 each). A tag
protocol declares one area per tag. `data:` gives the first values by address
(`holding_registers: { 0: [100, 200] }`); a tag takes a number or a list (`Counter: 5`).
Unsigned types also take negative numbers as their bit pattern (UINT -1 is 65535).

**Requests:** `function` (name or number), `address`, `count`, `value` / `values`, or `raw` (hex PDU).
Functions: `read_coils`, `read_discrete_inputs`, `read_holding_registers`, `read_input_registers`,
`write_single_coil`, `write_single_register`, `write_multiple_coils`, `write_multiple_registers`.

**Expectations:** `status` (`ok`, `exception`, `timeout`, `error`; default `ok`), `exception` (code),
`values`, `response` (the whole ADU in hex), `max_ms`, `min_ms`. A step may `repeat` N times.

### How the client ends a request

| status | when |
|---|---|
| `ok` | a response that fits the request |
| `exception` | the server answered with an exception response |
| `timeout` | no fitting response within `timeout_ms`. The connection stays open; a late response is discarded (TCP: its transaction id is old, RTU: no request is waiting) |
| `error` | a response that does not fit (CRC, MBAP length, unit id, function code, length, write echo), the connection closed, or the request could not be sent |

TCP responses with another transaction id are discarded while waiting (they are not errors).
RTU frames are cut by the length the function code implies, or at a 20 ms gap when it implies none.

### Faults

A fault rule changes the built-in server's response. `function`, `unit`, `area` and `address`
choose the requests; `skip`, `count` and `probability` choose which of them; `delay_ms` waits
before any action.

`address` is one address (`100`) or a range (`100..109`, both ends included). A request matches
when any address it reads or writes is in it, so a read of 95..100 matches `100..109`. `area` is
the memory area (`holding_registers`, `coils`, ...) or, for a tag protocol, the tag. Requests
without addresses (raw PDUs, other function codes) never match a rule with `area` or `address`.

```yaml
faults:
  - { action: exception, area: holding_registers, address: 100..109, exception_code: 2 }
  - { action: no_response, area: coils, address: 0, function: write_single_coil }
```
The first rule that selects a request applies.
The byte-level actions work for every protocol; `exception`, `bad_checksum`, `wrong_transaction_id`,
`wrong_unit` and `wrong_function` only where the protocol supports them (Modbus supports all).

| action | effect |
|---|---|
| `delay` | answer after `delay_ms` |
| `no_response` | do not answer |
| `exception` | answer with `exception_code` |
| `corrupt` | XOR the byte at `offset` (negative counts from the end) with `xor` |
| `truncate` | send only the first `length` bytes |
| `bad_checksum` | RTU: wrong CRC. TCP: wrong MBAP length |
| `wrong_transaction_id` | TCP: transaction id + 1 |
| `wrong_unit` | unit id + 1 |
| `wrong_function` | another function code |
| `garbage` | send `data` (hex) instead |
| `duplicate` | send the response twice |
| `split` | send `split_at` bytes, wait `split_delay_ms`, send the rest |
| `disconnect` | close the connection instead of answering |
| `close_after_reply` | answer, then close |

### Values that change by themselves

The built-in server (a scenario's `server:` or a server file) can change its own values, so a
device under test sees a counter count or a bit blink:

```yaml
simulate:
  - { action: increment, address: 10, every_ms: 1000 }                  # 0, 1, 2, ... 65535, 0
  - { action: toggle, area: coils, address: 0, every_ms: 500 }           # off, on, off, ...
  - { action: random, area: input_registers, address: 0, min: 200, max: 250, every_ms: 200 }
  - { action: sequence, address: 20, count: 2, values: [1, 5, 9] }       # 1, 5, 9, 1, ... at 20 and 21
```

| action | each tick |
|---|---|
| `increment` / `decrement` | add / subtract `step` (1). Past `max` / `min` it goes to the other end, or stays at the end with `wrap: false` |
| `toggle` | `min` <-> `max` |
| `random` | a random value `min`..`max` |
| `sequence` | the next of `values` |

`area` is `holding_registers` unless given (for a tag protocol, the tag's name), `count` (1)
changes that many addresses the same way, `every_ms` is 1000 unless given (10 or more). `min` and
`max` default to the area's type: 0 and 1 for BOOL, 0 and the largest value for integers (65535
for UINT; a negative `min` reads the values as signed, so INT/UINT max 32767), 0 and 100 for REAL.

### Keeping the values

A server file with `persist: state/values.yaml` (a path in the workspace) saves the server's values
there every second when they changed and when it stops, and reads them back at the next start
(they replace `data`). The file has the same shape as `data`, only non-zero values. A file that
cannot be read stops the start instead of losing the values. Scenarios cannot use it.

## HTTP API

What the window uses (on 127.0.0.1 only). `sekimori-cli serve` serves it at a fixed port for
working on the UI.

| | |
|---|---|
| `GET /api/status` | version and workspace |
| `GET /api/protocols` | the protocols: name, title, keys, areas, functions, fault actions |
| `GET /api/files`, `GET/PUT/DELETE /api/files/<path>` | files in the workspace |
| `POST /api/validate`, `POST /api/run` | check / run a scenario (body: YAML) |
| `POST /api/run/cancel` | stop the running scenarios after their current step |
| `GET/POST/DELETE /api/server` | the built-in server (POST body: server YAML) |
| `PUT /api/server/faults` | replace its faults while it runs (body: YAML list) |
| `GET /api/server/memory?area=&address=&count=` | its values as JSON numbers (count 1..2000; area: an area or a tag) |
| `PUT /api/server/memory` | write values (body: `{"area": "holding_registers", "address": 3, "values": [1, -1]}`); none is written if one does not fit the type |
| `GET /api/log?since=N` | log entries after N |
| `GET /api/events` | WebSocket: `log`, `run_started`, `step`, `run_finished` events as JSON |

Messages come in the language of `?lang=ja|en` or the `Accept-Language` header.

## Layout

- `src/core/transport` TCP, UDP, serial and in-memory channels, protocol independent
- `src/core/protocol` the interface every protocol implements, the registry, typed values
  (`Memory`). Adding a protocol: [docs/adding-a-protocol.md](docs/adding-a-protocol.md)
- `src/core/modbus` PDUs, framing, server, client; `protocol.*` plugs them into the interface
- `src/core/fault.*` fault rules
- `src/core/scenario` YAML, runner, verdicts
- `src/core/http` HTTP server, API and WebSocket events
- `src/core/i18n*` message language; `i18n_ja.cpp` the Japanese for every English message
- `web` the UI (React + TypeScript + Vite), built into the program
- `src/app` the programs: `gui_main.cpp` the window, `cli_main.cpp` the command line,
  `backend.*` what both run behind the UI
- `tests` unit tests (doctest), `examples` scenarios

## Working on the UI

```
cd web
npm ci
npm run dev        # http://localhost:5173/ in a browser, the API goes to 127.0.0.1:8790
                   # where `sekimori-cli serve --workspace DIR` answers
npx vitest run     # unit tests of the form <-> YAML conversion
```

`SEKIMORI_URL` points the dev server at another sekimori. A new English message in the C++ code
needs its Japanese in `src/core/i18n_ja.cpp`: `python3 tools/check_i18n.py` lists the missing ones.

## License

MIT. See [LICENSE](LICENSE).
