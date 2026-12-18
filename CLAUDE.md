# sekimori

FA communication protocol test tool. Windows only. C++20 core (standalone asio, no GUI library),
`sekimori.exe` (the UI in a WebView2 window, webview/webview) and `sekimori-cli.exe` (runs scenarios;
`serve` for UI development). Reference projects (read only): bamchoh/karakuri (Go PLC
simulator), bamchoh/tsukuraku.

Talk to the user in Japanese. Commits, PRs and code comments in English.

## Build and test

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
./build/tests/sekimori_tests
./build/tests/sekimori_template_tests
./build/tests/sekimori_template_ascii_tests
for f in examples/*-builtin.yaml examples/*-network.yaml; do ./build/src/sekimori-cli run "$f"; done
(cd web && npx vitest run)
python3 tools/check_i18n.py
```

The CMake build runs `npm ci` and `npm run build` in `web/` (needs Node.js 20+).

CI (`.github/workflows/ci.yml`): Windows MSVC with downloaded libraries (tests, examples, and
`sekimori.exe --smoke-test` opens the window and checks the page loads). Linux only builds the core
and sekimori-cli with ASan/UBSan to run the tests (the window, `src/app/gui_main.cpp`, is not built
there). The user decided: no Linux support for users, no opening from a browser.

To write a test scenario (YAML) for a user, follow the skill `.claude/skills/sekimori-scenario/SKILL.md`.

## Rules

- `src/core` never depends on the UI. Everything the UI does goes through `src/core/http/api.*`.
- Transports (`src/core/transport`) know nothing about protocols. Protocols cut frames themselves
  (`modbus::Framer`).
- Protocols implement `protocol::Protocol` (`src/core/protocol/protocol.hpp`) and are listed in the
  registry (`src/core/protocol/protocol.cpp`). Nothing outside a protocol's folder names a protocol:
  scenarios, the server host, the API and the UI use only the interface and `/api/protocols`.
  How to add one: `python3 tools/new_protocol.py [--ascii] name "Title"` copies a working template
  (`tools/protocol_template`, binary; `tools/protocol_template_ascii`, serial text; built and tested as
  `sekimori_template_tests` / `sekimori_template_ascii_tests`); `docs/adding-a-protocol.md`.
- Servers derive from `protocol::ServerBase` and use the SDK (`FrameCutter`, `Delimited`,
  `ResponseFaults`, `byte_order.hpp`, `hex_text.hpp`, `checksum.hpp`); clients cut with
  `RequestClient::frames`; server tests use `tests/server_kit.hpp`. Do not copy session, log or
  fault code into a protocol, and do not write local be16/le16/put16, hex digit, sum/XOR/CRC or
  line-cutting helpers.
- A channel belongs to one io_context; its handlers run on that thread.
- Fault behaviour and the client's end states (ok / exception / timeout / error) are documented in
  README.md. Change the README when they change.
- The UI (`web/`, React + TypeScript + Vite) is built into one file, `web/dist/index.html`, which is
  embedded in the program (`cmake/WebUi.cmake`, `cmake/EmbedFile.cmake`): no external files at run time.
- Messages are written in English through `tr("... {0}", arg)` (`src/core/i18n.hpp`). Every template
  needs its Japanese in `src/core/i18n_ja.cpp` (`tools/check_i18n.py` checks). UI words are in
  `web/src/i18n.ts`, both languages.
- The form edits the same shape as the YAML (`web/src/model.ts`); only comments are lost.
- The UI's HTTP API listens on 127.0.0.1 only (free port in sekimori.exe). No authentication
  (the user decided: internal use).
