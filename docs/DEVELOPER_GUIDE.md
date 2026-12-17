# Hornet Link — Development Guide

This is the authoritative guide to the project's current development status,
supported workflows, known constraints, and future work. It replaces the
older status and incomplete-items inventories. Protocol details and API
contracts remain in the linked reference documents.

## Project at a glance

Hornet Link is a Windows C++ application and Arduino library that carry DCS
cockpit data to physical panels. The generated Lua exporter
(`HornetLinkNative.lua`) sends cockpit values keyed by catalogue id to the PC
bridge, which sends each panel the controls it subscribed to using protocol v2.
Panel inputs travel back the same way and are applied in DCS by the exporter.
A COM port can carry one USB panel or an RS-485 bus master with slaves.

The repository contains:

- `Programs/dcsbios-serial-bridge/` — Windows GUI bridge and simulator sources.
- `libraries/HornetLink/` and `sketches/` — Arduino library and example firmware.
- `Programs/dcsbios-serial-bridge/lua/` — the generated Hornet-native exporter, plus
  read-only capture and verification scripts.
- `catalog/` — the F/A-18C control catalogue and protocol v2 spec (sources of truth
  for generated code and docs).
- `tests/` — C++ protocol, library and bridge unit tests, fuzz targets, plus a manual integration plan.
- `docs/` — architecture, protocol, API, firmware, and release references.

For component relationships and data flow, see [ARCHITECTURE.md](ARCHITECTURE.md).
Wire formats are described in [PROTOCOL_V2.md](PROTOCOL_V2.md).

## Current implementation

The following capabilities are present in the repository:

- Windows bridge running the Hornet-native path: UDP exporter source, one
  protocol v2 session per COM port, Sim / Lamp Test / Maintenance / Wiring Test
  modes, a node list (Show Nodes), and catalogue-mismatch warnings.
- COM-port preferences persisted beside the executable.
- Runtime log-channel controls, bounded UI/log buffers, capture-to-disk, dry-run
  mode, startup options, and operator diagnostics (including per-frame decodes).
- **Hornet-native path (protocol v2).** No DCS-BIOS needed at run time:
  - `catalog/fa18c.json` holds every F/A-18C control once, with stable IDs, types,
    position names and DCS data. `Programs/tools/generate_hornet_catalog.py`
    generates the Arduino header, `HnSpec.h`, the native Lua exporter
    (`lua/HornetLinkNative.lua`) and the reference docs from it, plus a
    catalogue hash.
  - Portable protocol core in `libraries/HornetLink/src/protocol/`: COBS
    framing, typed records, node and polled bus master.
  - Arduino API (`Hornet.h`): named elements, IO sources (pins, 74HC165/595,
    MCP23017, matrix, CD4067), filters, ASCII debug mode, five example sketches.
  - Bridge-side logic in `src/HornetNative.hpp`: exporter parser, input
    validation, DCS-is-truth sync tracker, frame decoder, `LinkSession`.
  - Unit tests include a simulated three-slave bus, plus fuzz targets.
  - Docs: [PROTOCOL_V2.md](PROTOCOL_V2.md) and [FIRST_PANEL.md](FIRST_PANEL.md).
  - `main.cpp` uses it with `HornetNativeSource` (UDP) and one
    `NativeLinkNegotiator` per COM port.
- The DCS-BIOS-based v1 path (bridge sources, handshake, RS-485 v1 firmware,
  v1 sketches, `ProfileStore`) was removed in December 2026.
- CMake-based C++ unit tests, libFuzzer targets for the untrusted-input
  parsers, and the CI jobs listed under [Continuous integration](#continuous-integration).

These are implementation facts, not a claim that every hardware combination
or long-running workload has been validated. The test plan includes manual
simulator and hardware scenarios; consult CI and run the relevant hardware
checks before treating a change as release-ready.

## Constraints and known issues

- The bridge is Windows-only and depends on Windows APIs for its GUI, sockets,
  and serial ports.
- The exporter and bridge talk over loopback UDP only (42003/42004). Input is
  bounds-checked; see [SECURITY.md](../SECURITY.md).
- The bridge has not yet been run end to end against DCS with real panels
  (future work item 1).
- **DCS data in the catalogue is temporarily taken from DCS-BIOS.** Every
  catalogue entry's DCS device ID, argument, command code and indication field
  is marked `"source": "dcsbios"`. [DCS_DATA_PROVENANCE.md](DCS_DATA_PROVENANCE.md)
  lists every occurrence. Replace them with data read from a DCS install; see
  future work item 2. [Native verification](NATIVE_DCS_VERIFICATION.md) records the
  initial Master Arm static check, broad read-only cockpit capture, automated
  catalogue evidence reports, and live sweep results. Observed output changes
  are not native input-command verification.
- Boards are listed by their HELLO name. Stable board identity, reconnect
  tracking across COM-port renumbering, and a board-to-panel assignment
  workflow are not implemented.
- A UI status-text flicker under high log throughput is listed in
  `Programs/dcsbios-serial-bridge/known-bugs.md`. Reproduce and verify it before
  treating the report as a current regression.

## Build and test

### Requirements

- Windows 10 or later
- Visual Studio 2022 / MSVC C++ build tools
- CMake 3.20 or later

### Build the bridge

From `Programs/dcsbios-serial-bridge/`:

```powershell
cmake -S . -B build
cmake --build build --config Release
```

The executable is `build/Release/hornet-link.exe`. The optional ImGui prototype
is not the production UI and requires the separately provisioned ImGui source.

### Build and run C++ tests

From the repository root:

```powershell
cmake -S tests -B tests/build
cmake --build tests/build --config Release
ctest --test-dir tests/build -C Release --output-on-failure
```

The test executable (`tests/test_runner.cpp` plus `tests/test_hornet_v2.cpp`)
covers protocol v2 framing and records, the catalogue, the library's filters
and elements, the exporter parser and input validation, `LinkSession`, a USB
panel against the bridge, and a simulated RS-485 bus with three slaves. The
headers are portable, so the same suite also builds on Linux:

```bash
cmake -S tests -B build-tests -DHORNET_LINK_SANITIZE=ON   # ASan + UBSan
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

Fuzz targets live in `tests/fuzz/` and require Clang:

```bash
cmake -S tests -B build-fuzz -DCMAKE_CXX_COMPILER=clang++ -DHORNET_LINK_FUZZ=ON
cmake --build build-fuzz
./build-fuzz/fuzz/fuzz_hn_frame -max_total_time=60
```

Hardware and simulator integration scenarios are described in
`tests/test-plan.yaml` and require their listed prerequisites.

### Continuous integration

`.github/workflows/ci.yml` runs on changes to sources, tests, docs, and CI
configuration:

| Job | Purpose | Blocking |
|---|---|---|
| `unit-tests` | Tests on Windows / MSVC | Yes |
| `unit-tests-linux` | Tests on Linux / GCC with ASan + UBSan | Yes |
| `fuzz` | Each libFuzzer target for 60 s; crash inputs uploaded as artifacts | Yes |
| `build-mingw` | MinGW-w64 cross-compile of the bridge with `-Werror` | Yes |
| `lua-lint` | `luacheck` on the Lua exporter (`lua/.luacheckrc`) | Yes |
| `build-windows` | MSVC Release build and artifact; needs both test jobs | Yes |
| `static-analysis` | `clang-tidy` with the root `.clang-tidy` | Advisory |
| `arduino-build` | `sketches/v2_*` for Leonardo, Mega 2560, ESP32 and Giga R1 | Yes |
| `docs` | Doxygen from the root `Doxyfile`; warning count reported | Advisory |

Third-party actions are pinned by commit SHA and kept current by Dependabot.

### Versioning

The bridge version is `project(hornet_link VERSION x.y.z)` in
`Programs/dcsbios-serial-bridge/CMakeLists.txt`. It feeds the window title, the
Windows VERSIONINFO resource, and CPack package names; the release workflow
fails if the pushed tag is not `v<version>`. The Arduino library is versioned
separately in `libraries/HornetLink/library.properties`.

### Arduino checks

CI compiles the protocol v2 sketches (`sketches/v2_*`) with `arduino-cli` for
Leonardo/Pro Micro, Mega 2560, ESP32 and Arduino Giga R1. The Arduino cores
define `bit()`, `bitRead()` and similar as macros, and so does the test stub
(`tests/arduino_stub/Arduino.h`), so do not name a library member after one. The `catalog`
job runs `python3 Programs/tools/generate_hornet_catalog.py --check`; re-run the
generator without `--check` after editing anything in `catalog/`. When changing shared firmware code, run those board builds
or verify the corresponding CI job. The exact CI commands and board targets are
in `.github/workflows/ci.yml`.

## Support matrix

| Component | Supported | Verified in CI |
|---|---|---|
| Bridge OS | Windows 10/11 x64 | Build only (MSVC, MinGW) |
| Bridge toolchain | MSVC 2022 (VS 17), CMake ≥ 3.20 | Yes |
| Core headers / tests | MSVC, GCC, Clang (C++17) | Yes |
| Firmware boards | Arduino Mega 2560, Pro Micro (Leonardo), ESP32, Arduino Giga R1 | Compile only |
| v2 library RAM budget | Pro Micro (2.5 KB RAM) is the smallest panel target; a bus master needs a Mega/ESP32/Giga | Compile only |
| Lua exporter | DCS World export environment (Lua 5.1) | Lint only |

## Working on the project

- Keep the UI, source/transport, protocol, and firmware responsibilities clear;
  use [ARCHITECTURE.md](ARCHITECTURE.md) before changing cross-component flow.
- Preserve existing wire formats unless a protocol change is intentional.
  Update `catalog/protocol_v2.json`, [PROTOCOL_V2.md](PROTOCOL_V2.md), firmware,
  and tests together when changing one.
- Add or update automated tests for protocol and state-processing behavior.
  Mark hardware-only verification explicitly rather than implying it is covered
  by unit tests.
- Keep operator-facing setup and release instructions aligned with
  [README.md](../README.md) and [RELEASE_PROCESS.md](RELEASE_PROCESS.md).

## Future work

This is the single prioritized backlog. Items are proposals, not commitments or
release dates; adjust priority when requirements or hardware evidence change.

### 1. Prove the Hornet-native path on real hardware (stage 2)

The bridge now runs only the native path: the exporter source, one v2 session
per COM port, the v2 modes, a node list and the catalogue-mismatch warning.
What's left:

- Run a USB panel and a bus master with slaves against DCS and fix what breaks.
- UI: a decoder view (today frame decodes go to the log when Log Diagnostics is
  on), DESCRIBE and DIAG requests, and the sync overlay on/off setting.
- In-game discrepancy overlay: a `Scripts/Hooks` GUI script that shows
  `SyncTracker::overlayText()`.
- Pass HELLO board IDs to item 4 (board identity).

**Done when:** a USB panel and a bus master with slaves run through the bridge
against DCS using only `HornetLinkNative.lua`. The hardware-only scenarios in
`tests/test-plan.yaml` (HN-*) pass.

### 2. Replace DCS-BIOS-derived DCS data in the catalogue

Every `dcs` block in `catalog/fa18c.json` is currently copied from DCS-BIOS
(`"source": "dcsbios"`). The register is
[DCS_DATA_PROVENANCE.md](DCS_DATA_PROVENANCE.md). Extract the device IDs,
argument numbers, command codes and indication fields from the DCS install
(`Mods/aircraft/FA-18C/Cockpit/Scripts/clickabledata.lua`, `devices.lua`,
`command_defs.lua`, and the display indication scripts). Check each value in
the cockpit, set `"source": "dcs"`, and regenerate.

**Done when:** no catalogue entry has `"source": "dcsbios"` and the provenance
register is empty.

### 3. Validate long-session behavior and UI status reporting

The code already has log-channel controls, bounded buffers, capture-to-disk,
and runtime metrics. The remaining task is to validate them under representative
loads and resolve the reported status-text flicker if it is reproducible.

**Done when:** idle, switch-heavy, knob-heavy, and gauge-heavy sessions complete
without UI freezes or unbounded queue growth; dropped lines and capture output
are understood; any confirmed flicker has a regression check or documented
resolution.

### 4. Add stable board identity and explicit panel assignment

`ProfileStore` (name-to-DCS-BIOS-address templates) was removed with v1;
nodes now subscribe themselves. Then define which identity fields are available
and reliable, track reconnects and port renumbering, and provide user
confirmation when a board-to-panel match is ambiguous. Keep profile-by-name
lookup in mind as a fallback. Protocol v2 HELLO already carries an 8-byte board ID,
firmware version and catalogue hash, and DESCRIBE lists the controls each
board owns. Use these as the identity fields.

**Done when:** users can review and persist board-to-panel assignments, restore
them after reconnects or port changes when identity is reliable, and resolve
uncertain matches explicitly without silent remapping.

### 5. Decide and implement an MSFS integration

Choose an integration API and establish how MSFS variables map to catalogue
ids, subscriptions and inputs before implementing a source. The earlier
`MsfsSource` stub was removed with v1.

**Done when:** the chosen API, SDK/dependency requirements, mapping model, and
supported variables are documented; the source reports connection failures
clearly, updates state through the bridge, and has tests for both state and
import paths.

### 6. Reassess hardware abstraction

After board identity and panel assignment requirements are understood, decide
whether configurable serial framing or support for additional hardware is
needed. Avoid adding speculative transports or configuration layers before
there is a concrete device requirement.

**Done when:** supported hardware and compatibility behavior are documented,
and each added adapter has a testable contract and appropriate hardware checks.

## Related references

- [API_REFERENCE.md](API_REFERENCE.md) — public C++ types and interfaces.
- [FIRST_PANEL.md](FIRST_PANEL.md) — Arduino library and sketches.
- [RELEASE_PROCESS.md](RELEASE_PROCESS.md) — packaging and publishing.
- [REFERENCE.md](../REFERENCE.md) — master repository reference, file directory breakdown, and Arduino function catalog.
