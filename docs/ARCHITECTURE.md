# Hornet Link — Architecture Overview

## What Is Hornet Link?

**Hornet Link** (`hornet-link.exe`) is a Windows PC application that connects
the DCS World flight simulator to Open-Hornet physical cockpit panels. Panels
are Arduino-based boards connected over USB serial, either one panel per port
or an RS-485 bus master with slave panels behind it.

Both ends are built from one control catalogue (`catalog/fa18c.json`):

- **Exporter** — `HornetLinkNative.lua` (generated) runs inside DCS, reads the
  cockpit and sends values keyed by catalogue id. DCS-BIOS is not used.
- **Protocol v2** — COBS + CRC-16 frames between the bridge and the boards.
  Boards identify themselves (HELLO), subscribe to the controls they need, and
  send typed inputs that the bridge acknowledges.
- **Modes** — Sim / Lamp Test / Maintenance / Wiring Test, broadcast to every
  link.

---

## High-Level Component Diagram

```
┌───────────────────────────────────────────────────────────────────────┐
│                         DCS World (PC game)                           │
│  Export.lua ── dofile ──> HornetLinkNative.lua                        │
│        state → UDP 127.0.0.1:42003      inputs ← UDP 127.0.0.1:42004  │
└──────────────────────┬───────────────────────────────▲────────────────┘
                       │                               │
               ┌───────▼───────────────────────────────┴───────────────┐
               │              hornet-link.exe  (Win32 UI)              │
               │  HornetNativeSource ──> CatalogState (by catalogue id)│
               │          │ onFrameSync(header, dirty ids)             │
               │  BridgeController                                     │
               │          │ per COM port:                              │
               │  NativeLinkNegotiator → LinkSession                   │
               │     HELLO / SUBSCRIBE / STATE / INPUT / ACK / MODE    │
               └──────────┬────────────────────────────────────────────┘
                          │ Serial 250 000 baud (Win32)
        ┌─────────────────┼───────────────────────────────┐
        │  USB panel      │  Bus master (Hornet::BusMaster)│
        │  (Hornet::Panel)│    RS-485 → slave panels       │
        └─────────────────┴───────────────────────────────┘
```

---

## Source File Map

### PC Bridge (`Programs/dcsbios-serial-bridge/src/`)

| File | Purpose |
|------|---------|
| `main.cpp` | Win32 window, `BridgeController`, `UiState`, entry point |
| `HornetNative.hpp` | Portable bridge logic: exporter datagram parser, `CatalogState`, input validation, sync tracker, frame decoder, `LinkSession` |
| `HornetNativeLink.hpp` | `NativeLinkNegotiator` (HELLO request and timeout) and `NativeBridgeRuntime` |
| `HornetNativeSource.hpp` | UDP transport for the exporter (42003 in, 42004 out) |
| `LogPost.hpp`, `TextConv.hpp` | Thread-safe log posting to the UI, UTF-8 to UTF-16 |
| `main_imgui.cpp` | Optional Dear ImGui UI prototype (off by default) |

### Firmware (`libraries/HornetLink/src/`)

| File | Purpose |
|------|---------|
| `Hornet.h` | The include for sketches |
| `HornetPanel.h` | `Panel` (USB or RS-485 slave) and `BusMaster` |
| `HornetElements.h` | Named elements: switches, selectors, buttons, pots, encoders, lamps, gauges, text |
| `HornetIO.h`, `HornetMcp23017.h` | IO sources: pins, 74HC165/595, MCP23017, matrix, CD4067 |
| `HornetFilters.h` | Debounce, pot filtering, encoder decoding, curves |
| `HornetCatalog.h`, `generated/HornetF18C.h` | Control catalogue lookups and named ids (generated) |
| `protocol/` | Portable v2 core: `HnSpec.h` (generated), `HnFrame.h`, `HnRecords.h`, `HnNode.h`, `HnMaster.h` |

### Catalogue and generator

| File | Purpose |
|------|---------|
| `catalog/fa18c.json` | F/A-18C control catalogue: IDs, names, types, positions and DCS data |
| `catalog/protocol_v2.json` | Machine-readable protocol v2 spec (messages, codes, timing) |
| `Programs/tools/generate_hornet_catalog.py` | Generates the header, `HnSpec.h`, the exporter and reference docs (`--check` in CI) |

### Lua (`lua/`)

| File | Purpose |
|------|---------|
| `HornetLinkNative.lua` | Native exporter (generated), UDP 42003 out / 42004 in |
| `HornetLinkCapture.lua`, `HornetLinkVerify.lua` | Read-only capture and verification scripts for checking catalogue DCS data |

---

## Threading Model

```
UI thread (Win32 message loop)
  ├── Creates BridgeController; Start() opens COM ports and the UDP source
  ├── Mode buttons → SetMode() → MODE frame on every link
  └── Handles log messages posted from the worker threads

HornetNativeSource worker (one)
  └── recv() on 42003 → parseExporterDatagram() → CatalogState
        → BridgeController::OnFrameSync(header, dirty)
            └── for each link that answered HELLO:
                  LinkSession::sendState(dirty, or all ids after a join / mode change)

ReadPortThread (one per COM port)
  └── ReadFile() → LinkSession::feed()
        ├── HELLO / SUBSCRIBE / BUS_EVENT update the node table
        ├── INPUT → validate → ACK or NACK → onInput → UDP 42004
        └── no v2 reply within 2 s → log once, ask again
```

A `LinkSession` is not thread-safe, so each port has a mutex held for every call
into its session (from the source thread, its read thread and the UI thread).
The `CatalogState` is only touched on the source thread. `Stop()` joins the read
threads and the source thread before freeing either side.

---

## Data Flow Summary

1. `HornetLinkNative.lua` sends changed values (and a full refresh every second)
   to `127.0.0.1:42003`.
2. `HornetNativeSource` parses the datagram into `CatalogState` and reports the
   changed ids.
3. `BridgeController::OnFrameSync` sends each link the ids some node behind it
   subscribed to, as STATE frames.
4. A board (or bus master, which forwards on RS-485) updates its outputs.
5. A board sends INPUT frames when a control moves. `LinkSession` checks each
   input against the catalogue, answers ACK or NACK, and drops retries it has
   already seen.
6. In Sim mode the input becomes an exporter line (`0101 SET 1`) sent to
   `127.0.0.1:42004`, and the exporter applies it in the cockpit.

See [PROTOCOL_V2.md](PROTOCOL_V2.md) for the wire format.

---

## Build System

CMake 3.20+. Target `hornet-link` (executable), Windows-only, links `ws2_32`.

```sh
cd Programs/dcsbios-serial-bridge
cmake -S . -B build
cmake --build build --config Release
# Output: build/Release/hornet-link.exe
```
