# Hornet Link — API Reference

Bridge-side C++ types (`Programs/dcsbios-serial-bridge/src/`). The Arduino API
(`Hornet.h`) is covered in [FIRST_PANEL.md](FIRST_PANEL.md) and in the
function catalogue in [REFERENCE.md](../REFERENCE.md). Wire formats are in
[PROTOCOL_V2.md](PROTOCOL_V2.md).

---

## `HornetNative.hpp` (namespace `hornet_native`)

Portable C++17, no Windows dependency; unit-tested and fuzzed on Linux.

| Type / function | Purpose |
|---|---|
| `CatalogState` | Sim state keyed by catalogue id. `set()` marks ids dirty; `takeDirty()` returns and clears them; `allIds()` for a full refresh. |
| `Value` | One control's value: `kind` (`hn::VALUE_*`), `number`, `text`. |
| `parseExporterDatagram(data, state, header, stats)` | Parses one `HornetLinkNative.lua` datagram into `state`. Returns `ParseResult::Ok`, `NotHornetLink` or `BadHeader`. Unknown ids and bad lines are counted in `ParseStats` and skipped. |
| `DatagramHeader` | `catalogHash`, `aircraft`, `active`, `full` from the datagram's first line. |
| `validateInput(record)` | Checks an `hn::InputRecord` against the catalogue; returns 0 or an `hn::NACK_*` reason. |
| `formatExporterInput(record)` | The exporter line for an input, e.g. `0101 SET 1`. |
| `describeInput(record)` | Readable form, e.g. `MASTER_ARM.MASTER_ARM=ARM`. |
| `controlName(id)`, `valueText(id, value)` | Catalogue names for logs. |
| `buildStateFrames(state, ids, dst, seq)` | Encodes ids as STATE frames, split at the payload limit. |
| `decodeFrame(header, payload, len)` | One-line decode of any v2 frame for logs. |
| `SyncTracker` | Cockpit positions vs DCS state; `discrepancies()` and `overlayText()`. |
| `LinkSession` | Host side of one v2 link (see below). |

### `LinkSession`

One COM port: a USB panel, or a bus master and its slaves. Not thread-safe;
the caller serialises all calls.

| Member | Purpose |
|---|---|
| `write` | Callback: bytes to send to the COM port. |
| `onInput(src, record)` | Callback: a validated, de-duplicated input in Sim mode. |
| `log` | Callback: frame decodes, catalogue-mismatch warnings (`WARNING ...`), wiring-test lines (`WIRING ...`). |
| `sync` | Optional `SyncTracker*` fed from inputs and SYNC_REPORT. |
| `start()` | Broadcasts `HELLO_REQUEST`. |
| `feed(data, n)` | Bytes read from the COM port. Answers INPUT with ACK/NACK. |
| `sendState(state, ids)` | Sends the ids some online node subscribed to. |
| `takeFullStateDue()` | True once after a node joined or the mode changed. |
| `setMode(mode)` | Broadcasts MODE; inputs are only forwarded in `MODE_SIM`. |
| `nodes()`, `counters()`, `v2Confirmed()` | Node table, decoder counters, whether any v2 frame arrived. |
| `reset()` | Clears per-connection state, keeps callbacks. |

## `HornetNativeLink.hpp`

| Type | Purpose |
|---|---|
| `NativeLinkNegotiator` | Wraps a `LinkSession`. `start()` sends HELLO_REQUEST; `poll()` returns true once (and calls `onHelloTimeout`) if no v2 frame arrived within `helloWindow` (default 2 s). |
| `NativeBridgeRuntime` | One negotiator plus a `CatalogState`; `ingestDatagram()` parses and dispatches. Used by tests as a single-link model of the bridge. |

## `HornetNativeSource.hpp` (Windows)

`HornetNativeSource` binds `127.0.0.1:42003`, parses each datagram on its own
thread into `state()` and calls `onFrameSync(header, dirtyIds)`. `sendInput()`
sends an exporter line to `127.0.0.1:42004`. `connect()` / `disconnect()`
start and join the thread.

## `main.cpp`

### `BridgeController`

| Method | Purpose |
|---|---|
| `Start(config)` | Opens the COM ports (one `NativeLinkNegotiator` and read thread each) and the UDP source. |
| `Stop()` | Joins every thread, then closes ports and sockets. |
| `SetMode(mode)` | Sends MODE to every link; also sets the mode for the next `Start()`. |
| `SetLoggingFlags(...)` | State changes, axes, gauges, diagnostics (frame decodes). |
| `LogNodeSummary()` | Logs each link and the nodes behind it (Show Nodes button). |
| `RunSelfTest()` | Parses a synthetic datagram, round-trips a STATE frame, checks input validation. |
| `GetDispatchMetrics()` | Datagram interval and serial write timings for the status bar. |

### `BridgeConfig`

`initialMode`, `dryRun` (no COM ports opened), `logStateChanges`,
`logRawKnobsDials` (axes), `logRawGauges`, `logDiagnostics`, `comPorts`.

### `BridgeMode`

`Sim`, `LampTest`, `Maintenance`, `WiringTest`: the protocol's `MODE_*` values.
