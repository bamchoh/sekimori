# sekimori

FA communication protocol test tool. C++20 core (standalone asio, no GUI library), a CLI, and a
browser UI served by the program itself. Reference projects (read only): bamchoh/karakuri (Go PLC
simulator), bamchoh/tsukuraku.

Talk to the user in Japanese. Commits, PRs and code comments in English.

## Build and test

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
./build/tests/sekimori_tests
for f in examples/modbus-*.yaml; do ./build/src/sekimori run "$f"; done
```

CI (`.github/workflows/ci.yml`): Linux with ASan/UBSan and system libraries, Windows MSVC with
downloaded libraries. Both run the tests and the example scenarios.

## Rules

- `src/core` never depends on the UI. Everything the UI does goes through `src/core/http/api.*`.
- Transports (`src/core/transport`) know nothing about protocols. Protocols cut frames themselves
  (`modbus::Framer`).
- A channel belongs to one io_context; its handlers run on that thread.
- Fault behaviour and the client's end states (ok / exception / timeout / error) are documented in
  README.md. Change the README when they change.
- `web/index.html` is built into the program (`cmake/EmbedFile.cmake`): no external files at run time.
- Default listen address of the UI is 127.0.0.1. No authentication (the user decided: internal use).
