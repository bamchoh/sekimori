# <img src="docs/images/icon.png" width="48" alt=""> sekimori

A test tool for FA communication protocols. sekimori talks to a device as a client or plays the
device as a server, and it can misbehave on purpose: delay, stay silent, corrupt a frame, answer
with an error code, drop the connection. Scenarios written in YAML say what to send and what should
come back, and each step gets a pass or fail verdict, for the normal cases and the abnormal ones.

Named after the 関守 (sekimori), the guard of a checkpoint on the old Japanese roads. The icon
is that checkpoint's gate, with traffic passing through it and a check that it is right
(`tools/icon/make_icon.py` makes the icon files from `tools/icon/icon-source.png`).

[日本語](README.ja.md)

## Status

Milestone 5: the core, Modbus TCP / RTU / ASCII, FINS (UDP / TCP), SLMP (3E / 4E, TCP / UDP), EtherNet/IP
(explicit messages, Logix tags, adapter I/O), KEYENCE KV (host link, TCP / UDP), Panasonic MEWTOCOL-COM
(TCP / UDP / serial), Yokogawa FA-M3 (personal computer link, TCP / UDP / serial), Omron Host Link (C-mode and FINS, serial / TCP / UDP), the Mitsubishi MC protocol on serial lines (4C / 3C / 2C / 1C, serial / TCP / UDP) and its 1E frame (TCP / UDP), Omron CompoWay/F (serial / TCP / UDP), Allen-Bradley DF1 (serial / TCP / UDP), Beckhoff ADS (TwinCAT, TCP), LS ELECTRIC XGT (FEnet, TCP / UDP; Cnet, serial / TCP / UDP), FATEK FBs (serial / TCP / UDP), KOYO DirectNET (serial / TCP / UDP), SAIA S-Bus (Ether-S-Bus on UDP / TCP; the serial data mode), DL/T 645-2007 (serial / TCP / UDP), BACnet/IP (UDP), the Pro-face Memory Link (a host that reads and writes a GP display; TCP / UDP / serial), fault injection, scenarios with verdicts, a command line
runner, and a window where scenarios and server files are edited in a form (or as YAML), run
with live results, and the built-in server's values and faults seen and changed while it runs.
The built-in server can change values by itself (counters, blinking bits, random readings) or when another
value changes (a coil turns on, a register follows); its
values last while it runs. Messages and the UI are in Japanese or English. Protocols plug into a common interface, for
register protocols like Modbus and tag protocols like EtherNet/IP alike
([docs/adding-a-protocol.md](docs/adding-a-protocol.md)).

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
sekimori-cli.exe protocols [name]
```

The language defaults to the `SEKIMORI_LANG` variable, then the system's language; the window has
its own switch too.

- `sekimori.exe` opens the window. Files are read from and saved to the workspace folder
  (default: `Documents\sekimori`, made when missing); other files on the PC can be opened and saved
  too. `--server` starts the built-in server for a device under test to connect to.
  It takes a server file or a scenario: a scenario's `server:` section listens where its `target`
  points, or on 127.0.0.1:502 when the target is `builtin`. In the window, "Start as server" starts
  a server file. To be a Modbus TCP server for other machines, press "New server" (it listens on
  0.0.0.0:502) and "Start as server", and allow sekimori in the Windows Firewall prompt. A server
  file is started, not run: "Run" is only for scenarios. The window opens on a new server file.
  While it runs, its faults are changed in the same form ("Apply to the running server") and the
  other settings with "Restart with the changes"; the right side shows its values. A scenario's
  own test server (`builtin`) runs only during the run, apart from the running server.
  The listen and target forms offer only what the protocol runs over (Modbus TCP: TCP or UDP;
  Modbus RTU and ASCII: serial, or TCP/UDP through a serial gateway; FINS: UDP or TCP; SLMP, MC 1E, KEYENCE KV and LS XGT: TCP or UDP; MEWTOCOL, FA-M3 and the Memory Link: TCP, UDP or serial; Omron Host Link, the MC protocol (serial), CompoWay/F, DF1, LS XGT Cnet, FATEK, DirectNET and DL/T 645: serial, or TCP/UDP through a serial gateway; S-Bus: UDP, TCP or serial; BACnet/IP: UDP; EtherNet/IP and ADS: TCP), with the fields of that type. Behind the window, the program answers its HTTP API on 127.0.0.1 at a free port, for
  the window only; nothing listens on other addresses. `SEKIMORI_DEVTOOLS=1` opens the developer
  tools.
- `sekimori-cli.exe run` runs a scenario and prints the verdicts. The exit code is 0 only when
  every step passes, so it can run in CI. `--json` prints the result with every request and
  response.
- `sekimori-cli.exe protocols` prints what each protocol takes (keys, areas with their sizes,
  functions, fault actions) as JSON, the same as `GET /api/protocols`; `protocols slmp` prints one.

### Having an AI write scenarios

`skills/sekimori-scenario/SKILL.md` (in the repository: `.claude/skills/sekimori-scenario/`) is a
skill that tells an AI how to write a scenario: what to ask, where to look things up
(`sekimori-cli protocols`, this README, `examples/`), which normal and abnormal cases to choose,
and to run it with `sekimori-cli run` until every step passes.

- Claude Code: copy the `sekimori-scenario` folder into `.claude\skills\` of the folder you work in
  (or `%USERPROFILE%\.claude\skills\` for every folder), and keep `sekimori-cli.exe`, this README
  and `examples` where the AI can read them (the unzipped folder). Then ask, for example, "write
  a scenario that tests our PLC's SLMP".
- claude.ai: zip the `sekimori-scenario` folder and upload it from your skills list
  (https://claude.ai/customize/skills/yours). There the AI cannot run `sekimori-cli.exe` (it is a
  Windows program): attach this README and the protocol's example to the chat, run the scenario
  yourself, and paste the result back.

## Scenarios

```yaml
name: read and timeout
protocol: modbus-tcp            # or modbus-rtu, modbus-ascii, fins, slmp, enip
target: { type: builtin }       # tcp / udp (host, port), serial (port, baud_rate, data_bits, parity, stop_bits); Modbus TCP: tcp/udp, Modbus RTU / ASCII: serial/tcp/udp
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
Unsigned types also take negative numbers as their bit pattern (UINT -1 is 65535). In the window, the
values pane of a running tag server lists every tag with its type and value (an array opens to
its elements); a register server shows a page of one area.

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
| `error` | a response that does not fit (CRC, LRC, MBAP length, unit id, function code, length, write echo), the connection closed, or the request could not be sent |

TCP responses with another transaction id are discarded while waiting (they are not errors).
RTU frames are cut by the length the function code implies, or at a 20 ms gap when it implies none.
ASCII frames (`protocol: modbus-ascii`) run from `:` to CR LF, as hex text with an LRC; a `:` in
the middle of a frame starts a new one (the cut one is thrown away), and a frame that never ends
is a `timeout`. Unit 0 is a broadcast for RTU and ASCII: the server acts on it without answering,
and the client does not wait. Serial lines for ASCII are often 7 data bits, even parity
(`data_bits: 7, parity: even`); set them on the endpoint.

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
| `bad_checksum` | RTU: wrong CRC. ASCII: wrong LRC. TCP: wrong MBAP length |
| `wrong_transaction_id` | TCP: transaction id + 1 |
| `wrong_unit` | unit id + 1 |
| `wrong_function` | another function code |
| `garbage` | send `data` (hex) instead |
| `duplicate` | send the response twice |
| `split` | send `split_at` bytes, wait `split_delay_ms`, send the rest |
| `disconnect` | close the connection instead of answering |
| `close_after_reply` | answer, then close |

### FINS

`protocol: fins` is Omron FINS over UDP (FINS/UDP, the usual one) or TCP (FINS/TCP), port 9600.
The built-in target uses FINS/TCP framing in memory.

- Keys: `node` (the destination node DA1, default 0) and `source_node` (SA1, default 0) in a
  scenario; `node` in a server (unset: answer frames to any node; set: frames to another node,
  except 0, are not answered, and FINS/TCP clients are told this node). On FINS/TCP the client
  first exchanges node addresses; a `node` or `source_node` of 0 takes the one the server gives.
- Areas (CS / CJ codes, all UINT words): `CIO`, `WR`, `HR`, `AR`, `DM`, `E0` (EM bank 0; the
  current bank is bank 0) with 65536 words each, and the present values `TIM` and `CNT` (32768
  each). A bit is a bit of a word (`CIO10.03`); bits of TIM / CNT (completion flags) are not held.
- Requests: `{ read: DM100, count: 3 }`, `{ read: CIO0.03, count: 2 }` (bits),
  `{ write: D200, values: [1, 2] }`, `{ write: CIO0.01, value: 1 }`, `{ fill: DM0, count: 10, value: 0 }`,
  `{ read_multiple: [DM100, CIO0.02] }`, `{ command: cpu_unit_data }` (also `cpu_unit_status`,
  `clock_read`: its values are year, month, day, hour, minute, second, weekday), or
  `{ raw: "01 01 82 00 64 00 01" }` (command code and parameters). Addresses: `CIO`, `W`/`WR`,
  `H`/`HR`, `A`/`AR`, `D`/`DM`, `T`/`TIM`, `C`/`CNT`, `E0_` followed by the word number.
- The server answers `memory_read` (0101), `memory_write` (0102), `memory_fill` (0103),
  `multiple_read` (0104), `cpu_unit_data` (0501), `cpu_unit_status` (0601) and `clock_read` (0701);
  others get end code 0401. Out of range: 1103 (start) or 1104 (count); an unknown area: 1101.
  These are also the fault rules' `function:` names.
- The client ends a request as `exception` when the end code is not 0 (its flag bits for relay and
  PLC errors left out); `expect: { exception: 0x1104 }`. A response with another SID is discarded
  while waiting (a late answer); one from another node (when `node` is not 0), with another command
  code, not marked as a response, or with the wrong data length is an `error`.
- Faults: `exception` sends `exception_code` as the end code, `wrong_transaction_id` changes the SID,
  `wrong_unit` the responding node (SA1), `wrong_function` the command code, `bad_checksum` makes the
  FINS/TCP length one byte short (FINS/UDP: the response bit of ICF off). A fault rule's `unit` is
  the destination node of the request. For `multiple_read`, `area` and `address` look at its first item.

### SLMP

`protocol: slmp` is Mitsubishi Electric SLMP (the MC protocol's 3E and 4E frames, binary or ASCII
code) over TCP (the usual one) or UDP, port 5007. The server answers both frames in both codes
(each request in its own); the client sends `frame: 3e` (default) or `4e`, `code: binary`
(default) or `ascii`, to `network` (default 0) and `pc` (default 255).

- ASCII code writes the same frame as hex text (`500000FF03FF000018000A04010001M*0001000008`):
  device codes of 2 characters (`D*`, `ZR`), numbers of 6 digits (hex for X, Y, B, W, ...), bits
  as one character each. It has only the MELSEC-Q / L device forms (subcommands 0000 / 0001), so
  a decimal device number above 999999 cannot be sent; a long-form request gets C059. An error
  answer carries the route, command and subcommand as text.

- Devices (MELSEC-Q / L codes), one area each: bit devices `X`, `Y`, `B`, `SB`, `DX`, `DY` (numbers
  in hex), `M`, `L`, `F`, `V`, `SM`, `TS`, `TC`, `SS`, `SC`, `CS`, `CC` (BOOL), and word devices `D`,
  `R`, `ZR`, `SD`, `TN`, `SN`, `CN`, `Z`, `W` and `SW` (hex) (UINT). A word access to a bit device
  takes 16 points from the number (the first is bit 0).
- Requests: `{ read: D100, count: 3 }`, `{ read: M0, count: 8 }` (bit devices in bits; `units: word`
  reads 16 points per word), `{ write: D200, values: [1, 2] }`, `{ write: X1E, values: [1, 1] }`,
  `{ read_random: [D0, M16], dwords: [D10] }` (values: the words, then the double words),
  `{ write_random: { D0: 1, D5: 2 } }` (all word or all bit devices), `{ command: read_type_name }`,
  `{ command: loopback, data: ABC }`, or `{ raw: "01 04 00 00 64 00 00 A8 01 00" }` (command,
  subcommand and data as sent).
- The server answers batch read / write (0401 / 1401, word and bit units, also the long device
  form of subcommands 0002 / 0003), random read / write (0403 / 1402), read type name (0101,
  `Q03UDECPU`) and loopback (0619); the route and monitoring timer are not checked. Others get end
  code C059; past a device's end C056; too many points C051; bits of a word device C05C; a data
  length that does not fit C061. The command names are the fault rules' `function:` names.
- The client ends a request as `exception` when the end code is not 0 (`expect: { exception: 0xC056 }`).
  4E: a response with another serial number is discarded while waiting. A response for another
  network or PC, of the other frame type, or with the wrong data length is an `error`.
- Faults: `exception` sends `exception_code` as the end code (with the error information),
  `wrong_transaction_id` changes the 4E serial number (3E has none), `wrong_unit` the PC number,
  `bad_checksum` makes the length one byte (ASCII: one character) short. `wrong_function` does not apply (a normal
  response has no command). A fault rule's `unit` is the request's PC number; `area` is the device.

### EtherNet/IP

`protocol: enip` is EtherNet/IP explicit messaging with the Logix tag services (as a
ControlLogix / CompactLogix answers them) over TCP, port 44818, and, as an adapter, implicit I/O
(class 1 connections, UDP 2222; see "EtherNet/IP I/O" below).
The server is meant to look like a CompactLogix to HMIs and drivers: its identity, structures,
strings, BOOL arrays and bit writes answer as a controller does (checked with pycomm3 and pylogix,
not with a real controller).

- Tags are declared in the server file, one area each: `tags: { Speed: REAL, Counts: "DINT[10]",
  Running: BOOL, Flags: "BOOL[64]", Message: STRING, Pump: Motor, Program:Main.Step: INT }` (BOOL,
  SINT, INT, DINT, LINT, USINT, UINT, UDINT, ULINT, REAL, LREAL, STRING, or a structure of
  `types:`; `"TYPE[n]"` is an array of n). A fault rule's `area` is the tag and `address` the
  element.
- Structures (UDTs) are declared under `types:`, members in order:
  `types: { Motor: { Speed: REAL, Run: BOOL, Faults: "DINT[4]", Name: STRING } }`. A member can be
  an earlier structure; BOOL arrays inside a structure are not supported. In the window, the
  "Structures" card of a server file makes them (name, members with type and array elements, order);
  renaming a structure renames it where it is used. They are laid out as
  Logix does (BOOL members packed into hidden SINTs, aligned members, arrays on 32-bit boundaries, size rounded to 4 or 8) and
  described by the Template object (class 0x6C), so clients can read and write a whole structure.
  Each member that holds values is its own area, named by its path (`Pump.Speed`,
  `Pump.Faults` with 4 values, `Message.LEN` / `Message.DATA` for a STRING): use those in `data:`,
  fault rules and `simulate:`.
- STRING is Logix's built-in ASCIISTRING82 (LEN DINT, DATA SINT[82]). BOOL arrays are read and
  written as DWORDs, 32 elements each (as on a controller; `"BOOL[n]"` is rounded up to 32).
  A bit of an integer (`Counts[0].3`) is written with Read Modify Write (0x4E).
- The Identity object answers as a 1769-L33ER (revision 32.11) unless the server file says
  otherwise: `identity: { vendor: 1, device_type: 0x0E, product_code: 0x0059, revision: "33.11",
  serial: 0x1234ABCD, product_name: "1769-L33ER/B LOGIX5333ER", status: 0x0030 }` (any of them;
  the product name is at most 32 characters). Copy the values of the controller you replace.
- Requests: `{ read: Speed }`, `{ read: "Counts[3]", count: 2 }`, `{ write: Speed, value: 1.5 }`,
  `{ write: "Counts[0]", type: DINT, values: [1, 2] }` (`type` defaults to DINT for whole numbers,
  REAL otherwise), `{ write: Message, type: STRING, value: hello }`, `{ write: "Flags[0]", type:
  DWORD, value: 5 }`, `{ write_bit: "Counts[0]", bit: 3, value: 1 }` (Read Modify Write; `type`
  DINT unless given), `{ identity: true }` (Identity object), `{ list_identity: true }`, or
  `{ raw: "4C 03 91 03 41 42 43 00 01 00" }` (a CIP request: service, path size, path, data).
  The client registers a session first. `slot: 0` sends through the backplane to that slot
  (Unconnected Send); `connected: true` opens a connection (Forward Open) and sends in it.
- The server answers ListIdentity, ListServices, ListInterfaces, RegisterSession / UnRegisterSession,
  SendRRData and SendUnitData; Read Tag (0x4C), Write Tag (0x4D), their fragmented forms (0x52,
  0x53), Multiple Service Packet (0x0A), Unconnected Send, Forward Open / Large Forward Open /
  Forward Close, the Identity object, and the symbol list (class 0x6B, Get Instance Attribute List;
  program tags under `Program:Name`), the Template object (class 0x6C) and Read Modify Write
  (0x4E), so tools like pycomm3 and pylogix can open it, list its tags and read its structures.
  Class 0xAC (attributes 1, 2, 3, 4, 10), which HMIs poll to see that the tag list changed, answers
  new values when the server is started with other tags or structures.
- Names are the same in upper and lower case (`speed` reads `Speed`), as on a controller, so two tags
  may not differ in case only.
- A reply never exceeds the T->O size of the client's Forward Open (504 bytes unconnected). What does
  not fit is left out with general status 0x06 (partial transfer): the client goes on with Read Tag
  Fragmented, or for the symbol list from the last instance + 1.
- List Identity is also answered over UDP on the server's port (44818), broadcasts included, so tools
  that search the network find the server. When another program has that UDP port, the log says so and
  the server runs without it.
- Not there yet: arrays of two or three dimensions, BOOL arrays inside a structure, the predefined
  TIMER / COUNTER / CONTROL structures, the controller's clock (class 0x8B).
  A STRING read back is text (`expect: { values: [hello] }`); another structure is its bytes.
  An unknown tag is general status 0x05; past the end 0xFF with extended status 0x2105; a write of
  the wrong type 0xFF / 0x2107. The service names (`read_tag`, `write_tag`, ...) are the fault
  rules' `function:` names.
- The client ends a request as `exception` when the general status is not 0 (`expect: { exception: 5 }`).
  A reply with another sender context (or, connected, sequence count) is discarded while waiting;
  another session handle, encapsulation status or reply service is an `error`.
- Faults: `exception` sends `exception_code` as the general status, `wrong_transaction_id` changes
  the sender context (connected: the sequence count), `wrong_unit` the session handle,
  `wrong_function` the reply service, `bad_checksum` makes the encapsulation length one byte short.
- `tools/interop_pycomm3.py` and `tools/interop_pylogix.py` check the server with pycomm3 and
  pylogix (`pip install pycomm3 pylogix`, then run one while a fresh
  `sekimori-cli serve --server examples/server-enip.yaml` is running).

#### EtherNet/IP I/O

The server is an adapter: a scanner (a PLC, a test program) opens a class 1 connection with
Forward Open (or Large Forward Open) on TCP 44818, then the scanner sends its outputs (O->T) and
the server its inputs (T->O) every RPI over UDP. `examples/server-enip-io.yaml` is one to start from.

- Assemblies are declared in the server file and made of tags:
  `assemblies: { 100: [Status, Counter, Temperature], 150: [Command, Setpoint], 101: 32 }`. An
  assembly is its tags' bytes one after another, as Read Tag sends them (a BOOL array as DWORDs,
  a structure laid out as Logix does); a number is a byte count and declares a tag
  `Assembly101: "SINT[32]"`. So the values are tags: the values pane, `data:`, `simulate:` and fault
  rules work on them. The UDP listener (port 2222) is opened only when there are assemblies.
- `io:` (all optional): `port` (2222), `input_only` (198) and `listen_only` (199), the O->T
  connection points of input only and listen only connections, `run_idle` (true: O->T data starts
  with the 32-bit run/idle header), `multicast` (239.192.1.0, the first of the 32 addresses T->O
  multicast uses), `log_packets` (false: the cyclic packets are not written to the log one by one).
- The connection path names the configuration instance and the connection points, O->T then T->O:
  `20 04 24 <config> 2C <output> 2C <input>`. The configuration instance and its data are not
  checked, nor the electronic key. In a Rockwell "Generic Ethernet Module" (data format SINT):
  input 100 with its size, output 150 with its size, configuration any instance with size 0.
- Connections: exclusive owner (O->T is an assembly: one owner per output assembly), input only
  (O->T is 198, a heartbeat) and listen only (199; only while another connection sends the same
  multicast stream). O->T is point to point; T->O point to point (to the scanner's address, or to
  the address and port in the request's T->O sockaddr item) or multicast (connections to the same
  input assembly at the same RPI share one stream; the reply says the address). RPIs from 1 ms
  to 10 s; the T->O data is sent every T->O RPI, its sequence count goes up each time.
- O->T data with the run bit is written to the output assembly; idle keeps the values. When no O->T
  packet arrives for RPI x 4 x 2^multiplier (10 s for the first one), the connection times out
  (logged), and its T->O stops. Forward Close ends it. The values stay as they were.
- A refused Forward Open answers general status 0x01 with the connection manager's extended
  status: 0x0100 the same connection is open, 0x0106 the output assembly has an owner, 0x0108 a
  connection type it does not take, 0x0109 a wrong size (with the size that fits), 0x0111 an RPI
  out of range (or another RPI than a shared multicast stream), 0x0117 an assembly that is not
  declared, 0x0119 listen only with nothing to listen to, 0x0315 a path it cannot read.
- The Assembly object (class 4) answers Get / Set Attribute Single, attribute 3 (data) and 4 (size).
- Faults on the T->O packets: a rule with `function: io` (and `unit:` the input assembly) applies to
  each packet the server is about to send: `no_response` skips it (`skip: 200, count: 50` makes
  the scanner time out), `delay`, `corrupt`, `truncate`, `garbage`, `duplicate` and `split` as
  for every protocol, `wrong_transaction_id` sends it with another connection id,
  `wrong_unit` repeats the last encapsulation sequence number (the scanner drops it as old),
  `bad_checksum` makes the data item's length one byte short, `disconnect` stops the connection
  without a word (as if the device left), `close_after_reply` sends it, then does that.
- On Windows the server asks for 1 ms timers while a connection is open (timeBeginPeriod).
  Multicast is sent on the default interface.
- Not done: the scanner side (a scenario that opens I/O connections), T->O with the run/idle
  header, change of state triggers, configuration data. Checked with unit tests and, point to
  point, with the EEIP scanner (`tools/interop_eeip.py`; its multicast has a bug of its own); not
  with a real scanner.

### KEYENCE KV

`protocol: keyence-kv` is the KEYENCE KV series host link (upper link) command protocol over TCP
(the usual one) or UDP, port 8501, as the KV-8000 / 7000 / 5000 Ethernet port answers it. Commands are
text lines: the request ends in CR, the answer in CR LF.

- Commands: `RD` / `RDS` (read one / several), `WR` / `WRS` (write), `ST` / `RS` / `STS` / `RSS`
  (set / reset relays), `?K` (model code), `?M` (operating mode, always 1 = RUN), `?E` (error number,
  always 000), `ER` (clear errors). Formats after the device: `.U` (unsigned 16, 5 digits), `.S`
  (signed 16), `.D` (unsigned 32), `.L` (signed 32), `.H` (hex 16); a relay without a format reads 0 / 1.
- Devices, one area each: relays `R`, `MR`, `LR`, `CR` (numbered channel and two-digit bit:
  `R1015` is channel 10, bit 15), `B` and `VB` (hex), and words `DM`, `EM`, `FM`, `ZF`, `W` (hex),
  `TM`, `CM`, `VM`, `Z` (1 to 12). A word format on a relay takes 16 relays from the number.
- Answers: `OK`, the values separated by spaces, `E0` (device number: unknown device, past its end,
  wrong count), `E1` (command: unknown command or values that do not fit). The server key
  `model_code` (default `55`, as given for KV-8000; not checked against a real controller) is
  the `?K` answer.
- Requests: `{ read: DM100 }`, `{ read: DM100, count: 3, format: S }` (RDS), `{ write: DM100, value: 5 }`
  (WR), `{ write: DM100, values: [1, 2], format: L }` (WRS), `{ set: R1000, count: 2 }`,
  `{ reset: R000 }`, `{ command: "?K" }` (`?K`, `?M`, `?E`, `ER`), `{ raw: "RD DM0" }` (the line
  without CR). The fault rules' `function:` names are the commands (`RD`, `WRS`, ...).
- The client ends a request as `exception` when the answer is `E0` .. `E9` (`expect: { exception: 4 }`
  for E4, write protected). Other unreadable answers are an `error`.
- Faults: only `exception` (answers `E` and the last digit of `exception_code`); `no_response`,
  `delay`, `truncate`, `garbage` and `disconnect` work as for every protocol.

### Panasonic MEWTOCOL

`protocol: mewtocol` is Panasonic's MEWTOCOL-COM (the FP series' command frames) over TCP (port
9094 by default), UDP or a serial line. A command is `%`, the station (2 digits), `#`, the text,
the BCC (the XOR of every character before it, 2 hex digits; a command may send `**`) and CR:
`%01#RDD0040000401` BCC CR answers `%01$RD64000000` BCC CR. An error answer is `%01!42` BCC CR.

- Commands: `RCS` / `RCP` / `RCC` (read one contact, up to 8 contacts, contact words), `WCS` /
  `WCP` / `WCC` (write them), `RD` / `WD` (data areas, 5-digit addresses) and `RT` (the PLC's
  status: model code, version, program capacity, mode = RUN, error flags 0). Words are 4 hex digits,
  the low byte first (100 is `6400`). The answer is one frame however long (multi-frame `&` answers
  are not done); not done either: the index registers, timer / counter values (RS, WS, RK, WK),
  monitoring (MC, MD, MG) and system registers.
- Devices, one area each: contacts `X`, `Y`, `R`, `L` (word in decimal and bit in hex: `R10F` is
  word 10, bit 15; up to word 999), `T`, `C` (0..9999), and data `DT`, `LD`, `FL` (0..99999).
  `WX`, `WY`, `WR`, `WL` name a word of contacts (`WR10` is R100..R10F).
- Station: the client's `unit` (default 1); the server answers its `unit` (unset: any), `EE`
  (any station) and `FF` (every station, done without an answer). The `RT` answer's model code is
  the server key `model_code` (default `20`, FP2). The RT layout (with a link byte before the error
  flags) is from the manual's field list, not checked against a real PLC.
- Errors the server gives: 40 (BCC), 41 (format: wrong length), 42 (unknown command), 61 (data:
  no such code, past the end, end before start, not a hex word).
- Requests: `{ read: DT100, count: 3 }` (RD), `{ read: R10F }` (RCS), `{ read: [R0, X1F, T5] }`
  (RCP), `{ read: WR10, count: 2 }` (RCC), `{ write: DT100, values: [1, -1] }` (WD), `{ write: R10F,
  value: 1 }` (WCS), `{ write: { R0: 1, Y5: 0 } }` (WCP), `{ write: WR10, values: [0x00FF] }` (WCC),
  `{ command: status }` (RT: model, version, capacity, mode, link, error flags, self-diagnosis), or
  `{ raw: "%01#RCSR0000**" }` (the whole frame without CR). The fault rules' `function:` names are
  the commands.
- The client ends a request as `exception` on an error answer (`expect: { exception: 0x61 }`); a wrong
  BCC, another station, another command's answer or a multi-frame answer is an `error`.
- Faults: `exception` answers `!` and the low byte of `exception_code` in hex, `wrong_unit` the next
  station, `wrong_function` another command's code (RD becomes WD), `bad_checksum` a wrong BCC.

### Yokogawa FA-M3

`protocol: fa-m3` is the Yokogawa FA-M3 personal computer link commands in ASCII, over Ethernet (TCP or
UDP, port 12289) or a serial line (`frame: serial`).

- Ethernet: a command is `0`, the CPU number and the command with its parameters, ending in CR LF
  (`01WRDD00001,02`); the answer is `1`, the CPU number, `OK` and the data (`11OK0064F0A5`), or `ER`,
  EC1 and EC2 (`11ER0300`).
- Serial: STX, the station (2 digits, key `station`, default 1), the CPU (2), the response wait (1,
  ignored), the command, the sum (with `checksum: true`), ETX and CR (`cr: false` leaves it out). The
  sum is the low byte of the sum of the characters from the station to the last parameter
  (`0101ABRDX00201,16` gives B9). The answer: STX, the station, the CPU, `OK` and the data or `ER`
  EC1 EC2, the sum, ETX, CR.
- Commands: `BRD` / `BWR` (bits from a device, 1..256), `WRD` / `WWR` (words, 1..64; on a bit device
  16 bits per word), `BRR` / `BRW` and `WRR` / `WRW` (random, 1..32). Words are 4 hex digits. Devices
  are a name and a number, written in 6 characters (`D00001`, `TP0001`; shorter numbers are read too):
  bits `X`, `Y` (unit, slot, point: X00201), `I`, `E`, `L`, `M`, `TU`, `CU` and words `D`, `B` (up to
  99999), `R`, `W`, `Z`, `V`, `TP`, `TS`, `CP`, `CS`. Each is an area from number 1 (address 0).
- Errors the server gives (EC1, EC2 is 00): 01 (CPU number not 1..4), 02 (unknown command or
  parameters that do not read), 03 (no such device, past its end, bits of a word device), 04 (data that
  does not fit), 05 (count out of range), 42 (sum). Every CPU number 1..4 answers from the same memory.
- Requests: `{ read: D00001, count: 3 }` (WRD), `{ read: X00201, count: 16 }` (BRD), `{ read: X00201,
  units: word }` (WRD of a bit device), `{ read: [D00001, TP0001] }` (WRR / BRR), `{ write: D00001,
  values: [1, 2] }` (WWR / BWR), `{ write: { D00001: 5, D00010: 6 } }` (WRW / BRW), `{ raw:
  "WRDD00001,01" }` (the command and its parameters; the frame around them is added). Client keys:
  `frame`, `station`, `cpu` (default 1), `checksum`, `cr`. The fault rules' `function:` names are the
  commands.
- The client ends a request as `exception` on `ER` (`expect: { exception: 3 }`); another CPU or station,
  a wrong sum or data of the wrong length is an `error`.
- Faults: `exception` answers `ER` and `exception_code` as EC1, `wrong_unit` the next station (serial)
  or CPU (Ethernet), `bad_checksum` a wrong sum (without a sum: one data character short).
- Checked against Yokogawa's manuals (IM 34M06P41-01E for the commands and examples, the personal
  computer link module manual for the frame and the sum). Not checked against a real CPU: the Ethernet
  error answer and EC2, and the end of an Ethernet line (CR LF). Not done: binary code, the fill,
  monitor, program and status commands.

### Omron Host Link

`protocol: omron-hostlink` is Omron's Host Link (SYSMAC WAY): C-mode commands and FINS commands in text
frames, over a serial line (or TCP / UDP through a serial gateway; the default port is 9600). Both
work on the FINS areas (`CIO`, `WR`, `HR`, `AR`, `DM`, `TIM`, `CNT`, `E0`), so a C-mode write is seen
by a FINS read.

- C-mode: `@`, the unit (2 digits, key `unit`, 0..31), the header (2 letters), the text, the FCS (XOR
  of the characters from `@`, 2 hex digits), `*` and CR (`@00RD00000002` FCS `*`). The answer has the
  header, the end code (2 hex digits, `00` normal) and the data. Word numbers and counts are 4 BCD
  digits, data 4 hex digits a word. A read answer of more than 30 words comes in frames: the first holds
  30 words and ends in FCS CR without `*`, each CR the host sends brings the next 31; the client does
  this by itself.
- C-mode headers (CS / CJ mapping): `RR` / `WR` (CIO 0..6143), `RL` / `WL` (LR 0..199 = CIO 1000..1199),
  `RH` / `WH` (HR 0..511), `RJ` / `WJ` (AR 0..959), `RD` / `WD` (DM 0..9999), `RC` / `WC` (timer present
  values, TIM 0..4095), `TS` (the text comes back). A header the server does not know gets `IC`. End
  codes the server gives: 13 (FCS), 14 (format), 15 (a number past the area or not BCD).
- FINS (header `FA`): `@`, the unit, `FA`, the response wait (1 hex digit, ignored), the FINS frame in
  hex, FCS, `*`, CR. The FINS part has the whole 10-byte header when the ICF's top bit is set, otherwise
  the short form ICF DA2 SA2 SID; the answer uses the same form (the short answer's ICF is 40) after the
  Host Link end code `00`. The FINS commands are those of `protocol: fins` (memory read / write / fill,
  multiple read, CPU unit data, status, clock). The client sends the short form.
- Requests: `{ read: DM100, count: 3 }` (C-mode, names `CIO`, `LR`, `HR`, `AR`, `DM`, `TC`), `{ write:
  DM100, values: [1, 2] }`, `{ test: "ABC" }`, `{ raw: "RD00000001" }` (the header and text; the frame
  around them is added), and `{ fins: { read: DM100, count: 3 } }` with any `protocol: fins` request
  inside. The fault rules' `function:` names are the C-mode headers and the FINS commands; `area:` and
  `address:` are the FINS areas and words (LR 0 is `area: CIO, address: 1000`).
- The client ends a request as `exception` on a C-mode end code other than 00 (`expect: { exception:
  0x15 }`) or a FINS end code (`expect: { exception: 0x1104 }`); `IC`, another unit, another header, a
  wrong FCS or data of the wrong length is an `error`.
- Faults: `exception` answers `exception_code` as the C-mode end code (FINS: the FINS end code),
  `wrong_unit` the next unit, `wrong_function` `RR` for `RD` (and the other way; FINS: the next command
  code), `bad_checksum` a wrong FCS.
- Checked against Omron's manuals (C-mode commands, end codes and answers in frames) and an exchange with
  a real PLC (FINS with the whole header). Not checked against a real PLC: C-mode, the short FINS form,
  answers in frames. Not done: the other C-mode commands (status, forced set, ...), FINS commands sent
  in frames.

### Mitsubishi MC protocol (serial)

`protocol: mc-serial` is the MC protocol of Mitsubishi Electric's serial communication modules (C24)
and computer links: the 4C, 3C, 2C and 1C frames, over a serial line (or TCP / UDP through a serial
gateway; there is no standard port, the default here is 5008). The devices and the commands are those
of `protocol: slmp` (`D`, `M`, `X`, `Y`, `W`, `B`, `TN`, ...); the same requests work.

- Format 4 (ASCII, key `format: 4`, the default): request `ENQ` head body sum `CR LF`; answer `STX`
  head data `ETX` sum `CR LF`, `ACK` head `CR LF` (no data) or `NAK` head error code `CR LF`. The sum
  (key `sum_check: on` / `off`) is the low byte of the sum of the characters from the head to the end of
  the body (answers: to `ETX`, included), as 2 hex digits.
- Heads (key `mc_frame`): 4C `F8` station network PC I/O(4) unit-station self (`F80000FF03FF0000`);
  3C `F9` station network PC self; 2C `FB` station self; 1C station PC (no frame ID). Keys `station`
  (0..31), `network` and `pc` (default 255). The 4C, 3C and 2C bodies are SLMP's in ASCII (command 4,
  subcommand 4, device code 2 and number 6, points 4, data: `04010000D*0001000002`); error codes are 4
  digits (the SLMP end code).
- 1C: the body is a command (`BR` / `BW` bits, a character a point; `WR` / `WW` words, 4 hex digits
  each), the wait (1 digit), the device in 5 characters (`D0100`, `X0040`, `TN010`) and the points (2
  hex digits, `00` = 256). Only batch read and write; only the devices that 1C names (`X`, `Y`, `M`,
  `L`, `S`, `B`, `F`, `V`, `D`, `W`, `R`, `TS`, `TC`, `TN`, `CS`, `CC`, `CN`) and numbers that fit.
  Error codes are 2 digits: 02 (sum check), 06 (anything else).
- Format 5 (binary, 4C only, `format: 5`): `DLE STX`, length (2), `F8`, route (7), body, `DLE ETX`,
  sum (2 characters). The body is SLMP's in binary; the answer's body is `FF FF`, the end code and the
  data. A byte 10H is sent twice.
- The server answers whichever frame and format a request comes in; its keys are `station` (unset:
  any) and `sum_check`. A host's `ACK` / `NAK` after a read gets no answer.
- Requests: those of `protocol: slmp` (`{ read: D100, count: 3 }`, `{ write: M10, values: [1, 0],
  units: bit }`, `read_random`, `write_random`, `command`, `raw`), and `{ text: "04010000D*0001000001" }`
  (what follows the head, as sent; the answer's data comes back as the message). A 1C client sends only
  batch reads and writes. The fault rules' `function:` names are SLMP's (`batch_read`, ...), for 1C too.
- The client ends a request as `exception` on `NAK` (`expect: { exception: 0xC051 }`, 1C: `0x06`); another
  head, a wrong sum or data of the wrong length is an `error`.
- Faults: `exception` answers `NAK` with `exception_code` (1C: its low byte), `wrong_unit` the next
  station, `bad_checksum` a wrong sum (nothing when the sum check is off).
- Checked: the format 5 example of the MELSEC Communication Protocol Reference Manual (request and its
  sum), the format 1 / 3 / 4 message layouts and the 3C / 2C routes in the manual, and the 1C frame of a
  public 1C client (`ENQ 00FF WRA D0100 01` sum `CR LF`). Not checked: the frame IDs of 3C (`F9`) and 2C
  (`FB`), that 2C takes the same bodies as 3C, the 1C error codes, and any real PLC. Formats 1, 2 and 3
  are not supported.

### Mitsubishi MC protocol 1E frame

`protocol: mc-1e` is the A-compatible 1E frame of the MC protocol on Ethernet (AJ71E71, QJ71E71,
FX3U-ENET), over TCP or UDP (no standard port; the default here is 5000). The devices are SLMP's that
1E names: `X`, `Y`, `M`, `L`, `S`, `B`, `F`, `D`, `W`, `R`, `TN`, `TS`, `CN`, `CS`.

- Binary code (key `code: binary`, the default): subheader (1), PC number (1, key `pc`, default 255),
  monitoring timer (2), then for device commands the head device (number 4, code 2: the name's
  characters, `D` = 4420), the points (1, `00` = 256) and `00`, then the data. Numbers little-endian.
  The answer is the subheader + 80, the completion code (00 normal; 5B is followed by an abnormal code)
  and the data. Bit data is 4 bits a point, the first point in the high bits.
- ASCII code (`code: ascii`): each byte as 2 hex characters, but a device is its code (4) then its
  number (8), and bit data is a character a point (`0` added to an odd count).
- Subheaders: 00 / 01 batch read (bits / words), 02 / 03 batch write, 04 / 05 test (random write), 13
  remote RUN, 14 remote STOP, 15 PC model (one byte, `F3`), 16 loopback. The server answers binary or
  ASCII code, whichever a request comes in. Completion codes the server gives: 50 (not a command), 54
  (not ASCII hex), 56 (the device or its number), 57 (the points or the data).
- Requests: those of `protocol: slmp` that 1E has (`{ read: D100, count: 3 }`, `{ write: M10, values:
  [1, 0], units: bit }`, `write_random`, `command: read_type_name`, `command: loopback`), `{ remote: run }`
  / `{ remote: stop }`, and `{ raw: "01 FF 0A 00 64 00 00 00 20 44 01 00" }` (the whole request: hex
  bytes, or the text in ASCII code). The fault rules' `function:` names are `batch_read_bits`,
  `batch_read_words`, `batch_write_bits`, `batch_write_words`, `test_bits`, `test_words`, `remote_run`,
  `remote_stop`, `read_type`, `loopback`.
- The client ends a request as `exception` on a completion code other than 00 (`expect: { exception:
  0x56 }`); another subheader or data of the wrong length is an `error`.
- Faults: `exception` answers `exception_code` as the completion code (5B adds abnormal code 10),
  `wrong_function` another subheader.
- Checked: the batch read example (M100, 12 points) of the FX3U-ENET user's manual, in binary and ASCII
  code, and its device codes. Not checked: the completion codes, the PC model code, the loopback layout,
  and any real PLC. X and Y numbers are taken as they are in the frame (FX numbers them in octal).

### Omron CompoWay/F

`protocol: compoway-f` is Omron's CompoWay/F, the protocol of its components (temperature controllers
such as the E5CN / E5AN, panel meters, ...), over a serial line (or TCP / UDP through a serial gateway;
the default port here is 2001). The server plays the component; its areas are `C0` (read-only), `C1`
and `C3`, 65536 double words each.

- Command: `STX`, node (2 decimal digits, key `node`, 0..99; `XX` broadcasts and gets no answer),
  sub-address (`00`), SID (`0`), MRC and SRC (4 hex digits), the data, `ETX`, BCC (the XOR of the bytes
  from the node to `ETX`). Answer: `STX`, node, sub-address, end code (2), MRC SRC, MRES SRES (4,
  `0000` normal), the data, `ETX`, BCC. End codes are about the frame (13 BCC, 14 format, 0F FINS
  command error); an answer with one has no MRC onwards.
- Commands: `0101` read and `0102` write the variable area (variable type 2, address 4, bit position
  `00`, count 4, data; types `C0` / `C1` / `C3` are 8 hex digits a value, `80` / `81` / `83` the same
  areas as 4 digits, the low word), `0503` controller attributes (`E5CN      00D9`), `0601` status
  (`0000`), `0801` echoback, `3005` operation command (4 hex digits, accepted, nothing done).
- Response codes the server gives: 0401 (unsupported command), 1001 / 1002 (too long / short), 1003
  (count and data differ), 1100 (parameter: a bit position other than 00, a write to C0), 1101 (variable
  type), 1104 (past the area).
- Requests: `{ read: "C1:0003", count: 2 }`, `{ write: "C1:0003", values: [250, -5] }` (values are
  signed: double words -2147483648..4294967295, words -32768..65535), `{ command: read_attributes }`,
  `{ command: read_status }`, `{ echoback: "TEXT" }`, `{ operation: "0100" }` and `{ raw:
  "0101C00000000001" }` (MRC SRC and the data). The fault rules' `function:` names are
  `read_variable`, `write_variable`, `read_attributes`, `read_status`, `echoback`, `operation`.
- The client ends a request as `exception` on an end code other than 00 (`expect: { exception: 0x14 }`)
  or a response code other than 0000 (`expect: { exception: 0x1101 }`).
- Faults: `exception` answers `exception_code` as the end code when it is 0xFF or less, otherwise as the
  response code; `wrong_unit` the next node, `wrong_function` the next SRC, `bad_checksum` a wrong BCC.
- Checked: the frame layout, BCC example, end codes and response codes of the E5AN / E5EN
  communications manual. Not checked: the layouts of 0503 / 0601 answers, which E5 parameters live at
  which address (the server holds what it is given), and any real controller.

### Allen-Bradley DF1

`protocol: df1` is Allen-Bradley (Rockwell) DF1 full duplex with PCCC commands, as an SLC 500,
MicroLogix or PLC-5 answers them, over a serial line (or TCP / UDP through a serial gateway; the
default port here is 10001, gateways differ). The server plays the processor. Its areas are its data
files: by default `O0`, `I1`, `S2`, `B3`, `T4`, `C5`, `R6`, `N7` (INT), `F8` (REAL) and `N9`, 256
elements each; the server key `files:` sets others (`files: { N7: 256, F8: 64, N10: 100, L11: 8 }`;
types O I S B T C R N F L). Timer, counter and control files take 3 words an element (`T4` index
3 × element + sub-element: control word, `.PRE`, `.ACC`).

- Link layer: a message is `DLE STX`, the application data (a 10h byte doubled), `DLE ETX` and a CRC-16
  (A001h reflected, start 0, over the data and `ETX`, low byte first), or a BCC with `check: bcc`. The
  receiver answers `DLE ACK`, or `DLE NAK` when the check fails; `DLE ENQ` asks for the last ACK / NAK
  again, and the server sends its last reply again on a `DLE NAK`.
- Application data: DST SRC CMD STS TNS (2, low byte first), then FNC and data. The reply swaps DST and
  SRC, adds 40h to CMD and keeps TNS; STS F0h is followed by EXT STS. The server answers any DST, or
  only `node:` when set.
- Commands: `0F A2` / `0F AA` protected typed logical read / write with three address fields (size,
  file, type, element, sub-element; a field of 255 and more is FFh and two bytes), `0F A1` / `0F A9` the
  same with two address fields, `0F AB` write with mask (one mask word for every word), `06 00` echo,
  `01` / `08` unprotected read / write (a byte address in file 9, as SLC processors map PLC-2 commands).
- Errors: STS 10h (illegal command or format: an odd size, an unknown FNC), F0h with EXT STS 06h (no such
  file, a file of another type, a sub-element past the element) or 07h (past the end of the file), STS
  50h (unprotected commands outside file 9).
- Requests: `{ read: "N7:0", count: 10 }`, `{ write: "N7:0", values: [1, 2] }`, `F8:0` (REAL), `L11:0`
  (DINT), `T4:2.ACC` / `.PRE`, a bit as `{ read: "B3:1/1" }` or `{ write: "B3/17", value: 1 }` (a write
  with mask), `{ echo: "TEXT" }`, `{ unprotected_read: 4, count: 2 }` / `{ unprotected_write: 4,
  values: [5] }` (word addresses of file 9) and `{ raw: "0F A2 02 07 89 00 00" }` (CMD, FNC and the
  data; the values are the bytes of the answer's data). Client keys: `node` (DST, default 1),
  `source_node` (SRC, default 0), `check`. The fault rules' `function:` names are `logical_read`,
  `logical_write`, `logical_masked_write`, `logical_read_2`, `logical_write_2`, `echo`,
  `unprotected_read`, `unprotected_write`.
- The client ends a request as `exception` on an STS other than 0 (`expect: { exception: 0x70 }`; with
  EXT STS, 0xF000 plus it: `0xF006`), and as `error` on a NAK or a wrong check.
- Faults: `exception` answers `exception_code` as STS when it is 0xFF or less, otherwise as STS F0h with
  EXT STS its low byte (`0x106` is EXT STS 06); `wrong_unit` a wrong SRC, `wrong_function` a wrong CMD,
  `wrong_transaction_id` a wrong TNS, `bad_checksum` a wrong CRC / BCC.
- Checked: the frames, CRC and DLE doubling against pydf1 (a published implementation, including the
  CRC example of the DF1 manual). Not checked: which STS / EXT STS a real SLC gives for each error,
  half duplex (not supported), duplicate message detection (not done), string and ASCII files, and any
  real processor.

### Beckhoff ADS

`protocol: ads` is Beckhoff's ADS over AMS/TCP (TCP port 48898), as a TwinCAT 2 / 3 PLC runtime answers
it. The server plays the runtime. Its symbols are the tags of the server file (`tags: { MAIN.Counter:
INT, MAIN.Levels: "DINT[10]", GVL.Message: STRING }`; types BOOL, SINT, INT, DINT, LINT, USINT / BYTE,
UINT / WORD, UDINT / DWORD, ULINT / LWORD, REAL, LREAL, STRING (STRING(80), 81 bytes); names are
matched without case), and it has the `%M`, `%I` and `%Q` memory as byte areas (`memory: { M: 4096,
I: 1024, Q: 1024 }`, 0 leaves one out). It answers any AMS NetId and port, or only `net_id:` /
`ams_port:` when set (others get the router errors 7 / 6 in the AMS header).

- Frame: AMS/TCP header (reserved 0, length), AMS header (target NetId and port, source NetId and port,
  command, state flags 4 / 5, data length, error code, invoke id), data; little-endian. The answer swaps
  target and source and keeps the command and invoke id.
- Commands: ReadDeviceInfo (`Plc30 App` 3.1.4024), Read, Write, ReadState (RUN, then what
  WriteControl set), WriteControl and ReadWrite. Notifications (6, 7, 8) are answered 0x701.
- Index groups: 4020h / 4021h `%M` bytes / bits (a bit's offset is byte × 8 + bit; each bit is a byte
  0 / 1), F020h / F021h `%I`, F030h / F031h `%Q`, 4040h the symbols' memory (each tag at its offset, in
  declaration order, aligned to its type), F003h handle by name, F004h value by name, F005h value by
  handle, F006h release a handle, F008h symbol version, F009h symbol info by name (group 4040h, offset,
  size, ADS type), F080h / F081h / F082h sum read / write / read-write. A name can be an array element
  (`MAIN.Levels[3]`). A read longer than the symbol gets the symbol (pyads reads a STRING as 1024
  bytes); a shorter write sets its start.
- Errors (the result at the start of the data; the answer keeps its fixed fields, zero): 0x701 service
  not supported, 0x702 index group, 0x703 offset (past the memory), 0x705 size, 0x710 symbol not found
  (also an unknown or released handle).
- Requests: `{ read: MAIN.Speed, type: REAL }` (ReadWrite F004h), `{ read: MAIN.Levels, type: DINT,
  count: 3 }`, `{ write: MAIN.Counter, type: INT, value: -7 }` (handle, write, release: three exchanges
  in one request), `{ read: { group: 0x4020, offset: 0 }, type: INT, count: 2 }`, `{ read: { group:
  0x4021, offset: 32 }, length: 2 }` (bytes), `{ write: { group, offset }, type, values }`, `{
  device_info: true }`, `{ read_state: true }` (values: ADS state, device state), `{ write_control: 6 }`
  and `{ raw: "04 00" }` (command id, low first, and the data). Client keys: `net_id` (the target,
  default 127.0.0.1.1.1), `ams_port` (default 851; TwinCAT 2: 801), `source_net_id` (default
  10.0.0.1.1.1), `source_port` (default 32905). The fault rules' `function:` names are
  `read_device_info`, `read`, `write`, `read_state`, `write_control`, `add_notification`,
  `delete_notification`, `notification`, `read_write`.
- The client ends a request as `exception` on an AMS error code or an ADS result other than 0
  (`expect: { exception: 0x710 }`). An answer for another invoke id is discarded.
- Faults: `exception` answers `exception_code` as the AMS error code when it is below 0x100, otherwise
  as the ADS result; `wrong_unit` a wrong source port, `wrong_function` a wrong command,
  `wrong_transaction_id` a wrong invoke id.
- Checked with pyads 3.6 (Beckhoff's ADS library, adslib): device info, state, read / write by name and
  handle, symbol info, arrays and elements, STRING, sum read / write, `%MB` / `%MX`, an unknown symbol,
  write control (`tools/interop_pyads.py`). Not checked: a real TwinCAT runtime, the symbol upload
  (F00Bh / F00Fh), notifications, the ADS discovery on UDP 48899.

### LS ELECTRIC XGT (FEnet and Cnet)

`protocol: ls-xgt` is the XGT dedicated protocol of LS ELECTRIC (formerly LSIS) XGK / XGI / XGR
CPUs and their FEnet Ethernet modules, on TCP port 2004 (UDP: 2005). A frame is a 20-byte header
(the company ID `LSIS-XGT`, the invoke ID and a BCC) and an instruction: read (54h) or write (58h)
of up to 16 named variables, a continuous read or write of up to 1400 bytes, or the CPU status
(B0h). Errors come back as a NAK code (1 too many blocks, 2 data type, 3 device, 4 out of range,
5 / 6 too long, 75h company ID, 76h length or BCC, 77h command): the client's `exception`.

Variables are written `%` device size index: `%MW100` (word 100 of M), `%DD10` (words 20 and 21 of
D, low word first), `%MB201` (the high byte of M100), `%MX1600` (bit 0 of M100). The devices are
P, M, K, F, T, C, L, N, D, R and Z, each a word area (XGK-CPUUN sizes; D: 65536 words); the other
sizes are views of the words. T and C hold the current values. `bit_index: hex` (server and client)
writes bits the XGK way, the word in decimal and the bit as the last hex digit: `%MX100F`.

```yaml
protocol: ls-xgt
cpu: xgk            # xgk (default), xgi or xgr: the CPU info and type in the answers
bit_index: decimal  # or hex
```

Client requests:

```yaml
- request: { read: "%DW0", count: 3 }                      # 3 words in a row (up to 16)
- request: { read: ["%MX160", "%MX170"] }                  # named variables, one size
- request: { write: "%DW10", values: [1, 2] }              # %DW10 and %DW11
- request: { write: ["%DD5", "%DD8"], values: [70000, 1] }
- request: { read_continuous: "%DB100", count: 20 }        # bytes (a byte variable)
- request: { write_continuous: "%DB100", values: [1, 2, 3] }
- request: { command: status }
- request: { raw: "54 00 02 00 00 00 01 00 06 00 25 4D 57 31 30 30" }  # the instruction
```

Fault rules' `function:` is read, write or status; `area:` is the device letter and `address:` its
word. `exception` answers that NAK code (a 16-bit value: real CPUs also answer codes like 1201h).
The frame format follows Wireshark's XGT dissector and the VagabondK.Protocols library; it is not
checked with a real CPU.

`protocol: ls-xgt-cnet` is the same protocol on serial lines (Cnet: XGL-C22A, XGB built-in ports),
in ASCII: `ENQ station R/W SS|SB data EOT [BCC]`, answered `ACK ... ETX [BCC]` or `NAK ... code
ETX [BCC]`. A lowercase command (`r`, `w`) carries the BCC (the sum of the bytes, 2 hex
characters); the server answers the way it was asked. The variables, devices, `bit_index` and the
requests are FEnet's, but a continuous access counts variables of any size (up to 120 bytes) and
there is no status command; `raw:` is the command, type and data as text (`"RSS0106%MW100"`).
NAK codes: 0003 too many blocks, 0004 name length, 0007 size letter, 0011 data, 1132 device,
1232 too much data, 1234 extra data, 1332 sizes differ, 1432 not hex, 7132 out of range. A frame
for another `station:` (server, 0..31; unset: any) or with a wrong BCC gets no answer.

```yaml
protocol: ls-xgt-cnet
station: 1
sum_check: on       # client: lowercase commands with the BCC (default on)
```

### FATEK FBs

`protocol: fatek` is FATEK's standard communication protocol for FBs PLCs, on a serial port or on
TCP / UDP through an FBs Ethernet module (port 500). A frame is ASCII: `STX station(2) command(2)
data checksum(2) ETX` (the checksum is the sum of the bytes from STX through the data, 2 hex
characters); the answer carries an error character after the command (`0` = fine). The server
answers commands 40h (status), 41h (RUN / STOP), 42h (disable / enable / set / reset a discrete),
43h (read the disable flags), 44h / 45h (read / write discretes), 46h / 47h (read / write
registers), 48h / 49h (mixed read / write), 4Eh (loopback) and 53h (detailed status). Errors are
2 (illegal value), 4 (illegal format) and A (illegal address); the client reports them as
`exception`. Components are written as in FATEK's manual: discretes `X10`, `Y0`, `M100`, `S5`,
`T3`, `C7`; 16-bit registers `R12`, `D100`, `RT5`, `RC5`, or 16 discretes as one word `WM8`;
32-bit `DR10`, `DD20`, `DRT5`, `DRC5`, `DWM16` (two words, the low word first). Areas: X Y M S T C
(10000 discretes each), RT RC (10000 words), R D (65536 words). Requests: `{ read: R0, count: 3 }`,
`{ write: Y10, values: [1, 0] }`, `{ read: [Y10, WM8, DR20] }` (mixed), `{ control: M5, action:
set }`, `{ read_enable: M4, count: 2 }`, `{ command: status }` (also `detail_status`, `run`,
`stop`), `{ loopback: "ABC" }` and `{ raw: "4603R00012" }` (command and data as text). A frame for
another `station:` (server, 1..254; unset: any), to station 0 or with a wrong checksum gets no
answer. Fault rules' `function:` is one of `status`, `run_stop`, `control`, `read_enable`,
`read_discretes`, `write_discretes`, `read_registers`, `write_registers`, `mixed_read`,
`mixed_write`, `loopback`, `detail_status`. The frames follow FATEK's "Communication Protocol"
appendix (its examples are in the tests); the word order of 32-bit registers and the contents of
the detailed status are assumptions, not checked with a real PLC.

```yaml
protocol: fatek
station: 1
```

### KOYO DirectNET

`protocol: koyo-directnet` is DirectNET, the serial protocol of KOYO / AutomationDirect
DirectLOGIC PLCs (DL205, DL405, DL06), on a serial port or TCP / UDP through a serial gateway
(port 10001). The server is a DirectNET slave. A transfer is a dialogue: the master's enquiry
(`N`, slave + 20h, ENQ) is answered `N`, slave + 20h, ACK; the master's header (`SOH slave R/W
type address blocks partial master ETB LRC`, 17 bytes; 18 in ASCII mode) is answered ACK; then
the data blocks (`STX data ETB|ETX LRC`, 256 bytes each) go one way and are answered ACK, and EOT
ends it (after a read the slave sends EOT, then the master). The LRC is an XOR: of the header's
14 characters, of a block's data. `mode: hex` (default) sends the data as bytes, `mode: ascii` as
hex characters (the LRC too). Words go low byte first. Data types: 31h V-memory (the address is
the octal V address + 1: V2000 is 0401h), 32h inputs by bytes (0101h X0, 0181h SP0), 33h outputs
and bits by bytes (0101h Y0, 0181h C0, 0281h S0, 0301h T0, 0321h CT0), 39h diagnostic status (read
as zeros). The server keeps one area, `V` (65535 words, keyed by the word in decimal: V2000 is
1024); X, Y, C, S, T, CT and SP are views of their V-memory words (X0..X17 in V40400), as in the
PLC. A header that does not check, is for another slave or names bytes outside the map gets NAK;
an enquiry for another `station:` (server, 1..90; unset: any) gets no answer. Requests take
DirectLOGIC addresses in octal: `{ read: V2000, count: 3 }` (words), `{ write: V2100, values:
[100, -1] }`, `{ read: X0, count: 16 }` (points), `{ write: Y10, values: [1, 0, 0, 0, 0, 0, 0, 1] }`
(points in whole bytes), `{ read_raw: { type: 0x33, address: 0x0181 }, bytes: 2 }` and
`{ write_raw: { type: 0x33, address: 0x0181 }, values: [0x0F] }`. A NAK or an EOT from the PLC is
`exception` for the client. Fault rules' `function:` is `read` or `write`, `area: V` and
`address:` the V word; `exception` answers the header NAK, `bad_checksum` spoils a read's LRC.
The frames follow AutomationDirect's DirectNET manual (its LRC examples are in the tests) and the
directNetAsyn driver; ASCII mode's block size (256 data bytes, like HEX mode) is an assumption,
and nothing is checked with a real PLC.

```yaml
protocol: koyo-directnet
station: 1
mode: hex      # or ascii
```

### SAIA S-Bus

`protocol: saia-sbus` is S-Bus, the protocol of Saia-Burgess PCD controllers. Two framings, both
served by the same server (it tells them apart by the first byte): Ether-S-Bus on UDP or TCP
(port 5050: `length(4) version protocol-type sequence(2) attribute ... CRC(2)`) and the serial
data mode (`B5h attribute ... CRC(2)`, where B5h and C5h inside the frame are sent as C5h 00h and
C5h 01h), on a serial port or through a serial gateway. The CRC is CRC-16/XMODEM over the frame
before it; numbers are big-endian. A request is `station command data` (attribute 0); the answer
is data (attribute 1) or ACK / NAK (attribute 2 and a 2-byte code: 0 ACK, 1 no reason, 2
password, 3 reduced protocol, 4 PGU port in use). The server answers read / write registers
(06h / 0Eh), timers (07h / 0Fh) and counters (00h / 0Ah), 32-bit signed, up to 32 a request;
flags (02h / 0Bh), inputs (03h) and outputs (05h / 0Dh), up to 128 bits, packed from bit 0;
the clock (04h / 0Ch, 8 BCD bytes); the PCD status (14h..1Bh, `R`) and the station number (1Dh).
Areas: F, I, O (bits), R, T, C (DINT), 65536 each. Anything else is answered NAK 1; a frame for
another `station:` (server; unset: any), for station 255 (broadcast, executed) or with a wrong CRC
gets no answer. Requests: `{ read: R100, count: 3 }`, `{ write: R200, values: [70000, -1] }`,
`{ read: F10, count: 9 }`, `{ write: O0, values: [0, 1] }`, `{ command: status }` (also `station`,
`clock`), `{ write_clock: "2026-12-17 10:20:30" }` and `{ raw: "06 02 00 64" }` (command and data;
the answer's data as values). The client's `framing:` is `ether` (default) or `serial`; a NAK is
`exception` with its code. Fault rules' `function:` is the command name (`read_registers`,
`write_flags`, ...), `area:` its letter; `wrong_transaction_id` changes Ether-S-Bus's sequence.
The frames follow Wireshark's S-Bus dissector and two open-source drivers; the data mode request
in the tests is one checked on a real meter. Not checked with a real PCD; data blocks, texts and
the multi-media command are not served.

```yaml
protocol: saia-sbus
station: 10
framing: ether   # client: ether (UDP / TCP) or serial (data mode)
```

### DL/T 645-2007

`protocol: dlt645` is DL/T 645-2007, the Chinese multi-function electricity meter protocol, on a
serial port (meters usually use 2400 bps 8E1) or through a serial gateway (TCP / UDP, port
10001). A frame is `[FE..] 68 A0..A5 68 C L DATA CS 16`: a 6-byte address (BCD, low byte first),
a control code, the data length, the data with 33h added to every byte, and a checksum (the sum
of the bytes from the first 68h). The server is a meter at `address:` (default
`000000000001`; requests to AA bytes match any digit pair, 999999999999 is a broadcast). It
answers read (11h: a 4-byte data identifier, answered with the value in BCD), read address
(13h), write (14h, checked against `password:`, 8 hex digits: level and 3 bytes), write address
(15h), freeze (16h), change baud rate (17h), change password (18h) and the clear commands
(19h..1Bh); broadcast time (08h) gets no answer and follow-up reads (12h) get error 02h. An error
answer has the control code with C0h and an error byte (01h other, 02h no data, 04h password,
...); the client sees it as `exception`. Items are named by their data identifier and have a
format like `XXXXXX.XX` (digits, a decimal point, a leading `-` for a sign bit). The server
serves energy (00010000, 00020000), phase voltages (0201xx00), currents (0202xx00), active power
(02030000), power factor (02060000) and frequency (02800002); `items:` adds or changes some.
Areas are the data identifiers, one value each. `preamble:` is the number of FEh bytes sent
before a frame (server 0, client 4). Requests: `{ read: "02010100" }` (format of a known item, or
`format:`, or the raw bytes), `{ write: "04000401", value: 12, format: XXXXXXXXXXXX }`,
`{ command: read_address }` (also `freeze`, `clear_demand`, `clear_meter`, `clear_events`),
`{ write_address: "000000000002" }` and `{ raw: "11 00 00 01 00" }` (control code and data
without 33h). The client's `address:` defaults to AAAAAAAAAAAA; its `password:` and `operator:`
go into writes. Fault rules' `function:` is the command name (`read`, `write`, ...), `area:` the
data identifier. The frames follow the standard's published layout and an open-source
implementation; not checked with a real meter.

```yaml
protocol: dlt645
address: "000000000001"
password: "02123456"
preamble: 4
items: { "04000401": XXXXXXXXXXXX }   # server
```

### BACnet/IP

`protocol: bacnet-ip` is BACnet/IP (ASHRAE 135 Annex J) on UDP port 47808. The server is a device
(`device_instance:`, default 1234; `device_name:`; `vendor_id:`, default 0) with a Device object
and the analog, binary and multi-state objects listed in `objects:`, each
`{ type: AV, instance: 1, name: Setpoint, units: degrees-celsius, value: 22 }` (type AI, AO, AV,
BI, BO, BV, MSI, MSO, MSV; instance 0..65535; multi-state objects take `states:`, a count or a
list of state texts; `commandable:` (outputs are) and `relinquish_default:`). Without `objects:`
it has AI0..3, AO0..1, AV0..3, BI0..3, BO0..1, BV0..3, MSI0, MSO0 and MSV0..1. The present values
are the areas, named by the type (AI, AO, ... REAL for analog, BOOL for binary, UINT for
multi-state) with the instance as the address. A message is BVLC (`81h function length`, an
Original-Unicast or -Broadcast NPDU, or a Forwarded NPDU) + NPDU + APDU, with BACnet's tagged
values. The server answers Who-Is (with or without a range) with an I-Am to the sender,
ReadProperty, ReadPropertyMultiple (also `all`) and WriteProperty: present value (inputs only when
out of service; commandable objects through the 16-level priority array, Null relinquishes),
out-of-service, object-name, description and relinquish-default. Properties: object identifier,
name and type, present value, status flags, event state, out of service, units, polarity, number
of states, state text, priority array, relinquish default, description and property list; the
Device object has the usual ones (object list, services and object types supported, max APDU 1476,
no segmentation, protocol revision 14, local date and time, ...). Errors are BACnet's (object:
unknown-object 31; property: unknown-property 32, write-access-denied 40, value-out-of-range 37,
invalid-data-type 9, invalid-array-index 42); other services are rejected
(unrecognized-service), segmented requests and answers too big for the client's max APDU are
aborted (segmentation-not-supported). A request through a router (SNET) is answered back through
it; one for another network (DNET) is not answered. BBMD and foreign device functions get a
BVLC-Result NAK. Requests: `{ command: who_is }` (also `low:` and `high:`; the values are the
I-Am's device instance, max APDU, segmentation and vendor), `{ read: AI0 }` (present-value),
`{ read: "AV1.object-name" }`, `{ read: "DEV1234.object-list[0]" }` (`property:` and `index:` also
work), `{ read: [AI0, AV1, "MSV0.state-text"] }` (ReadPropertyMultiple), `{ write: AV1, value:
22.5, priority: 8 }` (the type from the object: REAL, enumerated, unsigned), `{ write: AO0,
value: null, priority: 8 }`, `{ write: "AV1.description", value: text }` (`type:` null, boolean,
unsigned, signed, real, double, enumerated or string) and `{ raw: "0C 0C 00 00 00 00 19 55" }`
(confirmed service and request; the answer's data as values). Values read come back as numbers,
text, `null`, object identifiers (`AI0`) and bit strings (`"0001"`). An Error, Reject or Abort is
`exception` with the error code or reason. Fault rules' `function:` is the service
(`read_property`, `read_property_multiple`, `write_property`, `who_is`), `area:` the object type,
`address:` the instance; `exception` answers with an Error (class object for 31, property for
property codes, services otherwise), `wrong_transaction_id` changes the invoke ID,
`wrong_function` the service. Checked with bacpypes3 (`tools/interop_bacpypes3.py`), not with
other devices. Not served: COV, alarms and events, trend logs, schedules, segmentation, being a
BBMD or a router.

```yaml
protocol: bacnet-ip
device_instance: 1001
objects:
  - { type: AV, instance: 1, name: Setpoint, units: degrees-celsius, value: 22 }
  - { type: MSV, instance: 0, name: Mode, states: [Off, Auto, On] }
```

### Pro-face Memory Link

`protocol: memlink` is the Memory Link of Pro-face GP displays (GP-Pro EX's "Memory Link"
driver): a host, a PC or a controller, reads and writes the display's words (the system area and
the user area, addresses 0..9999) with ESC commands. The client is the host, for testing a display
or a program that plays one; the server plays the display (area `memory`, 10000 words), so the
host can also be tried against the built-in server. `frame: ethernet` (default; TCP or UDP, the
port set on the display, 8020 here) is binary: `'B' tc dc frame_no length(4)` then `ESC R
address count` or `ESC W address count words` (2 bytes each, big endian), answered `'b' 0 0 0
length` then `ACK`, `NAK` or `ESC A words`. `frame: serial` is the extended mode: `code: ascii`
(default; 4 hex characters a field) or `code: binary` (2 bytes a field); `checksum` (default on)
adds the sum, the low byte of the bytes from ESC (through ETX in an answer, which ends `ETX sum`);
`crlf` (default on, ASCII) ends each frame with CR LF; `station: 0..31` is the 1:n connection
(`ENQ station` before a command, the station before an answer; in binary 1:n a 05h or 02h is
sent twice; the server does station FF without answering). `mode: compatible` is the older ASCII
mode (`ESC R address count CR` -> `ESC A words CR`; `ESC W address words CR` has no answer).
Requests: `{ read: 100, count: 2 }`, `{ write: 100, values: [0x1A2C, 0x145B] }` (up to 256 words
in ASCII, 512 otherwise). For the client, ACK and the data are `ok`, NAK is `exception` (with the
error code in `exception` when 2 hex characters come between NAK and CR LF), an answer with a
wrong sum or the wrong size is `error`, and an answer from another station or a frame the display
sends by itself on Ethernet (an interrupt) is discarded. Fault rules' `function:` is `read` or
`write`, `area: memory`; `exception` answers NAK, `wrong_unit` answers as another station,
`bad_checksum` spoils the sum (on Ethernet, the length). The frames follow Pro-face's GP-Pro EX
device connection manual for the Memory Link (its write and read examples, with their sums, are
in the tests). Not checked with a real display: what comes before an answer in the 1:n connection
(the station; an STX before it is accepted), the station as 2 characters in binary, an error code
after NAK, the default port, and the Ethernet transaction marker and destination block (not
supported).

```yaml
protocol: memlink
frame: serial    # or ethernet (default)
code: ascii      # or binary
station: 1       # 1:n; leave out for 1:1
```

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

`if` makes a rule act only while another value is so. Register 101 counts until register 100 becomes 100:

```yaml
simulate:
  - { action: increment, address: 101, every_ms: 1000, if: { address: 100, not: 100 } }
  - { action: increment, address: 102, every_ms: 1000, max: 100, wrap: false }    # counts to 100 itself and stays
```

It takes `area` (`holding_registers` unless given), `address` (0), `bit` (one bit of a word) and one of
`equals`, `not`, `below`, `above` with a number (`on` / `off` for a bit). A tick while it does not hold
changes nothing; the rule goes on when it holds again.

### Values that follow another value

`links:` (next to `simulate:`) changes a value when another one changes: a coil turns on and a
register follows, as the program of a real PLC would do.

```yaml
links:
  - { when: on, from: coils, from_address: 0, action: set, address: 100, value: 1 }    # coil 0 on: register 100 = 1
  - { when: off, from: coils, from_address: 0, action: set, address: 100, value: 0 }   # and off: 0
  - { when: on, from_address: 1, action: increment, address: 101 }                     # counts how often coil 1 turned on
  - { from_address: 2, action: copy, address: 102, bit: 3 }                            # bit 3 of register 102 follows coil 2
  - { when: on, from_address: 3, action: set, area: coils, address: 3, value: 0, delay_ms: 500 }   # coil 3 turns itself off
  - { when: equals, from: holding_registers, from_address: 10, from_value: 5, action: set, address: 11, value: 1, delay_ms: 200 }
```

| `when` | starts when |
|---|---|
| `change` (default) | the source gets another value |
| `on` / `off` | it goes from 0 to not 0 / from not 0 to 0 |
| `equals` / `not` | it becomes `from_value` / stops being it |
| `above` / `below` | it becomes more / less than `from_value` (once, until it has been back) |
| `increase` / `decrease` | it gets a larger / smaller value |
| `write` | it is written, also with the same value |
| `unchanged` | it has not changed for `for_ms` (a heartbeat that stopped); once, until it changes again |
| `request` | a client's request that touches the source was carried out; only `function` if given (as in fault rules); every request without `from` |
| `connect` / `disconnect` | a client connected / its connection closed (UDP: its first datagram) |
| `start` | the server started |

`for_ms` with `on`, `off`, `equals`, `not`, `above` and `below` waits until the source has stayed so that
long; if it changes back earlier, nothing happens.

```yaml
links:
  - { when: on, from_address: 4, for_ms: 3000, action: set, address: 110, value: 1 }                         # coil 4 held on for 3 s
  - { when: unchanged, from: holding_registers, from_address: 50, for_ms: 5000, action: set, address: 111, value: 1 }  # heartbeat lost
  - { when: request, function: read_holding_registers, from: holding_registers, from_address: 60, action: set, address: 60, value: 0 }  # clear after a read
  - { when: disconnect, action: increment, address: 112 }
```

| `action` | |
|---|---|
| `set` | writes `value` |
| `copy` | writes the source's value (when it changed) |
| `increment`, `decrement`, `toggle`, `random`, `sequence` | one tick of the same `simulate:` action, with its `step`, `min`, `max`, `wrap`, `values` |

The source is `from` (`coils` unless given) at `from_address` (0); the target is `area`
(`holding_registers` unless given) at `address` (0), `count` (1) addresses. `from_bit` watches one bit
of a word (0 is the lowest; for protocols whose bits live in words, such as FINS) and `bit` changes
one bit of the target (`set`, `copy`, `toggle`). `delay_ms` (0) runs the action later. `if` is as for
`simulate:`, looked at when the source changes (not after the delay).

A link acts on a change whoever makes it (a client, the window, `simulate:`, another link); writing the
same value again is not a change (`write` is for that), and `data:` does not start links. Without a delay the target changes
within the same write, so a client that got the answer reads the new value. (A `request` link acts after
the answer is made, so a read still returns the old value.) Every start of a delayed link
runs, also when the source has changed back by then. Links may chain; a link does not start itself
again while it runs, so a circle ends (a circle with a `delay_ms` goes on).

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
  (`Memory`), and the SDK protocols are built on (`ServerBase`, `FrameCutter`, `RequestClient`).
  Adding a protocol: `python3 tools/new_protocol.py name "Title"` starts one from a working
  template (`--ascii` for a serial text protocol); [docs/adding-a-protocol.md](docs/adding-a-protocol.md)
  explains each part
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
