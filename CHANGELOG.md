# Changelog

All notable changes to this project are documented here. The format is based on
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the bridge follows
[Semantic Versioning](https://semver.org/). The bridge version is set in
`Programs/dcsbios-serial-bridge/CMakeLists.txt`; the Arduino library version is
in `libraries/HornetLink/library.properties`.

## [Unreleased]

### Changed — the bridge runs on protocol v2; v1 removed
- `hornet-link.exe` now runs the Hornet-native path: exporter state on UDP
  `127.0.0.1:42003`, panel inputs to `127.0.0.1:42004`, one protocol v2 session
  per COM port. Ports that don't answer HELLO are reported once and asked again
  every 2 s.
- Mode buttons are the v2 modes: Sim, Lamp Test, Maintenance, Wiring Test.
  New **Show Nodes** button lists each link and the boards behind it.
- `NativeLinkNegotiator::fallbackToV1` is now `onHelloTimeout` (default 2 s).
- Library: `Hc165::bit()` / `Hc595::bit()` renamed to `pin()`. The old name
  clashed with the Arduino `bit()` macro and broke every AVR sketch build
  (CI red since 30 Sep 2026). The test Arduino stub now defines the `bit*`
  macros so this is caught by the unit tests.
- Test `main()` and suite registry moved to `tests/test_runner.cpp`.

### Removed
- The Dear ImGui UI prototype (`main_imgui.cpp`, `setup-imgui.cmd`, the
  `HORNET_LINK_ENABLE_IMGUI` option and `quick-start.cmd --imgui`).
- CI jobs that could not fail or duplicated another: clang-tidy (advisory),
  Doxygen (output was discarded, `Doxyfile` removed), the MinGW compile check
  (replaced by `/WX` on the MSVC app build) and the separate Windows unit-test
  job (now the first steps of the Windows build job).
- Protocol v1 and everything DCS-BIOS-based at run time: the DCS-BIOS UDP/TCP,
  Lua-direct (42002), replay and MSFS-stub sources, the v1 handshake, delta
  frames and import lines, the control database, `ProfileStore` with
  `device_profiles.json` and `templates/panels.json`, `RS485ProtocolSpec.hpp`,
  `HornetLinkExport.lua`, the v1 firmware (`HornetLink.h` and
  `HornetLink*.h`), the three v1 sketches, their tests and fuzzers,
  `connect-logger.py`, `test-virtual-com.cmd`, `docs/PROTOCOL_REFERENCE.md`
  and `docs/FIRMWARE_GUIDE.md`.
- Startup flags `--udp` and `--tcp`.

### Added — Hornet-native protocol v2 (stage 1)
- F/A-18C control catalogue (`catalog/fa18c.json`) with stable IDs, readable
  names, types and position names. The generator
  (`Programs/tools/generate_hornet_catalog.py`) turns it into the Arduino
  header, the protocol constants, the native Lua exporter, the reference docs
  and a catalogue hash.
- Protocol v2: COBS framing with CRC-16, a polled RS-485 bus (no collisions),
  one STATE broadcast for all slaves, typed inputs with ACK/NACK reasons,
  duplicate detection and retry, SYNC, DIAG, CONFIG, fixed addresses with
  optional discovery. See `docs/PROTOCOL_V2.md`.
- Arduino API `Hornet.h`:
  - Named elements: Switch, Selector, Button, Pot, Encoder, Lamp, Gauge,
    TextDisplay. A wrong binding fails at compile time.
  - IO sources: pins, 74HC165/595, MCP23017, matrix, CD4067.
  - Built-in debounce, pot and encoder filters.
  - USB, RS-485 and ASCII debug transports.
  - Lamp test and wiring test.
  - Five example sketches (`sketches/v2_*`).
- `HornetLinkNative.lua` exporter. It doesn't need DCS-BIOS, works only in the
  F/A-18C, and can be pasted into Export.lua.
- Bridge-side v2 logic (`HornetNative.hpp`): exporter parser, input
  validation, DCS-is-truth sync tracker with an optional overlay, readable
  frame decoder, `LinkSession`.
- Tests: a v2 unit suite including a simulated 3-slave bus, three fuzz
  targets, a CI generator check, and v2 sketch builds for Leonardo, Mega,
  ESP32 and Arduino Giga.

### Added
- Full 505-control DCS-BIOS baseline crosswalk and per-control native-evidence
  checklist generator, preserving installed-reference version differences,
  distinguishing external from cockpit arguments, and reporting conservative
  native static matches without marking controls verified. Follow-up parsing
  handles multi-command readbacks and classifies acquisition gaps and manual
  test conditions without generating input commands.
- Broad read-only native DCS recorder (`HornetLinkCapture.lua`) for cockpit
  argument slots, raw indication text, and 38 own-aircraft telemetry APIs, with
  exact-repeat suppression, error reporting, and numbered chunked transport.
  Follow-up streams add 17 explicit external-aircraft argument candidates and
  raw COMM1/COMM2 radio frequencies, kept separate in readable reports and the
  full inventory crosswalk.
  The crosswalk also decodes captured COMM channel glyphs against the installed
  reference's literal map, reports unresolved display states without fabricated
  channel values, and resolves native combined selector/pull helper components
  separately while retaining unverified input/identity flags.
  An optional pinned-release module fills identifiers missing from the installed
  module without overriding it, restoring the launch-bar argument 85 candidate
  and HUD NWS field linkage with source hashes and native HUD declarations.
- Native capture decoder (`Programs/tools/decode_native_capture.py`) producing
  a compact summary, human-readable change timeline, raw JSONL, and automated
  catalogue evidence coverage without claiming input-command verification.
  A live cold-start sweep is documented with remaining state and text-size gaps.
- Read-only native DCS Master Arm argument capture (`HornetLinkVerify.lua`),
  regression tests, and a staged verification procedure against DCS 2.9.30.28738.
  Live capture correlates Master Arm, A/A and A/G button outputs and their mode
  lamps; other panel outputs and native command actuation remain unverified.
- Singular master reference document (`REFERENCE.md`) containing a complete file-by-file directory breakdown, cleanup register, and full Arduino library function catalog.
- Agent operational reference (`AGENTS.md`) documenting architectural constraints, C++11 AVR portability rules, and CI check commands.

### Changed
- Condensed and consolidated `RS485_PROTOCOL.md` into `docs/PROTOCOL_REFERENCE.md` (Section 5), creating a single authoritative protocol reference.
- Enhanced `CONTRIBUTING.md` with comprehensive local setup instructions, cross-platform build commands, and coding standards.
- Updated `README.md` and `docs/DEVELOPER_GUIDE.md` references.

### Removed
- Removed redundant root and docs stubs: `DEVELOPMENT.md`, `docs/INCOMPLETE_ITEMS.md`, and `docs/RESUME_GUIDE.md`.
- Removed root `RS485_PROTOCOL.md` (consolidated into `docs/PROTOCOL_REFERENCE.md`).
- Removed obsolete socat batch scripts in `Programs/`: `connect-serial-port.cmd`, `ensure-socat.cmd`, `multicast-console.cmd`, and `multiple-com-ports.cmd`.
- The hand-written `lua/modules/FA-18C.lua` address map. It was inconsistent
  with DCS-BIOS and unused; `catalog/fa18c.json` replaces it.

### Fixed
- Export records near the end of the 64 KiB address space no longer write past
  the state map (network input).
- Wire-format log lines no longer crash on long control names.
- RS-485 master handshake: firmware now sends the slave list required by the
  protocol, and the bridge parses zero-subscription masters and slaves
  correctly (previously masters fell back to Legacy mode).
- Profile JSON parser no longer hangs on malformed input; profile saves are
  escaped and written atomically.
- Log messages are no longer leaked when the window is closing.
- Import lines that are overlong or contain invalid characters are rejected
  instead of being truncated and forwarded.
- UI strings containing non-ASCII characters are compiled as UTF-8 on MSVC.
- `library.properties` is now in the `key=value` format the Arduino tooling
  expects, with the correct repository URL.
  `HornetLink.h` moved into `src/` so the library installs and resolves as a
  standard Arduino 1.5 library; CI no longer injects include paths manually.

### Added
- Unit tests run in CI on Windows (MSVC) and Linux (GCC with ASan/UBSan) and
  gate the Windows build; the previous placeholder tests were replaced.
- libFuzzer targets for the export, handshake, import, RS-485 and profile
  parsers, with a short CI run.
- MinGW-w64 cross-compile check, luacheck for the Lua exporter, `.clang-tidy`.
- Version metadata: CMake project version drives the window title, the
  Windows VERSIONINFO resource and package names; releases check the tag.
- MSVC hardening flags (`/sdl`, `/guard:cf`, `/CETCOMPAT`).
- `SECURITY.md`, `CONTRIBUTING.md`, PR template, `.editorconfig`,
  `.clang-format`, Dependabot for GitHub Actions (actions pinned by SHA).
