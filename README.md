# Hornet Link

A Windows GUI application that connects DCS World to Arduino-based cockpit panels over serial COM ports, using its own DCS exporter (`HornetLinkNative.lua`) and protocol (v2). DCS-BIOS is not needed. Designed to integrate custom F/A-18C Hornet cockpit systems with DCS World.

## License

This project is licensed under **Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (CC BY-NC-SA 4.0)**.

- **You are free to:** Use, modify, and distribute this software
- **Under these conditions:**
  - **Attribution:** Credit must be given to Hornet Link
  - **Non-Commercial:** Cannot be used for commercial purposes without explicit written permission
  - **ShareAlike:** Any derivatives must be licensed under the same CC BY-NC-SA 4.0 license

For full license details, see [LICENSE](LICENSE) or visit http://creativecommons.org/licenses/by-nc-sa/4.0/

### Commercial Use

To request commercial licensing or alternative terms, please contact the project maintainers.

## OpenHornet Compatibility & Integration

Hornet Link is designed to work seamlessly with [OpenHornet](https://www.openhornet.com/) F/A-18C simulator projects. It provides the critical software bridge between the OpenHornet physical cockpit hardware and DCS World.

**OpenHornet © 2015-2026** is licensed under CC BY-NC-SA 4.0. See https://www.openhornet.com/ for details.

When using Hornet Link with OpenHornet hardware or design elements, ensure compliance with OpenHornet's CC BY-NC-SA 4.0 license terms.

## Features

- **Hornet-native exporter:** `HornetLinkNative.lua` sends named cockpit controls straight to the bridge (UDP `127.0.0.1:42003`) and applies panel inputs it receives on `127.0.0.1:42004`. No DCS-BIOS.
- **Protocol v2 to panels:** COBS framing with CRC-16, typed records, ACK/NACK with retries. Each board says who it is (HELLO) and which controls it wants (SUBSCRIBE); it only receives those.
- **USB panels and RS-485 buses:** a COM port can be one panel or an RS-485 bus master with slave panels behind it.
- **Multi-port:** any number of COM ports at once.
- **Modes:** Sim, Lamp Test, Maintenance and Wiring Test (each input is logged by name, nothing is sent to DCS).
- **Catalogue check:** boards and the exporter carry a hash of the control catalogue; a mismatch is reported.
- **Dry-run, logging, capture-to-disk, startup flags** for testing and automation.

## Quick Start

### Build Requirements

- Windows 10 or later
- Visual Studio C++ Build Tools (or full Visual Studio)
- CMake 3.20+

### Build Instructions

```powershell
cd Programs/dcsbios-serial-bridge
cmake -S . -B build
cmake --build build --config Release
```

Or use the helper script:

```batch
build-package.cmd
```

For local development and first-run setup, use the one-command bootstrap launcher:

```batch
quick-start.cmd --autostart --dry-run
```

Located at `Programs/dcsbios-serial-bridge/quick-start.cmd`.
It configures/builds the bridge if needed, then launches `hornet-link.exe`.

Binary output:
- `build/Release/hornet-link.exe`
- `build/package/hornet-link-Release/` (with `HornetLinkNative.lua`)
- `dist/hornet-link-Release.zip` (release package)

## GitHub Releases

Tagging a version (for example `v0.1.0`) now triggers automated release packaging
through GitHub Actions.

Published assets include:
- `hornet-link-Release.zip`
- `hornet-link-<version>-Windows.zip` (CPack ZIP)
- `SHA256SUMS.txt`

See `docs/RELEASE_PROCESS.md` for the exact tagging and publishing flow.

### Usage

```powershell
hornet-link.exe [options]

Options:
  --autostart              Start bridging immediately on launch
  --ports=3,4,5            Preload COM ports (space, comma, or semicolon separated)
  --dry-run                Receive exporter data but don't open COM ports
```

### Setup

1. Copy `HornetLinkNative.lua` to `Saved Games\DCS\Scripts\` and add the two
   `dofile` lines from the top of that file to the end of `Export.lua`.
2. Flash your panels with a sketch that uses `Hornet.h` (see
   [docs/FIRST_PANEL.md](docs/FIRST_PANEL.md) and `sketches/v2_*`).
3. Start `hornet-link.exe`, pick the COM ports and press **Start**. Each port is
   asked for a HELLO; the log says `protocol v2 link up` when a board answers.
   **Show Nodes** lists every board behind each port.

### Configuration

- **Exporter state:** UDP `127.0.0.1:42003` (loopback only)
- **Inputs to DCS:** UDP `127.0.0.1:42004`
- **Serial speed:** 250000 baud 8N1 (the `Hornet.h` default)
- **Saved settings:** `hornet-link.ini` beside the executable (COM ports)

## Architecture

- **UI thread:** Windows message loop and user interaction.
- **Source thread:** receives exporter datagrams, updates the catalogue state and
  sends changed controls to every link.
- **One read thread per COM port:** feeds the protocol v2 session, which
  acknowledges inputs and forwards them to DCS.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Developer & Contributor Documentation

- **Master Reference & Inventory:** [REFERENCE.md](REFERENCE.md) contains an exhaustive file-by-file directory breakdown, repository condensation history, and a complete catalog of all Arduino library functions.
- **Human Contributors:** See [CONTRIBUTING.md](CONTRIBUTING.md) for contribution workflow, local build commands, and coding standards.
- **AI Agents:** See [AGENTS.md](AGENTS.md) for agent operational constraints, AVR portability rules, and CI check requirements.
- **Engineering Roadmap:** See [docs/DEVELOPER_GUIDE.md](docs/DEVELOPER_GUIDE.md) for current implementation status and prioritized backlog.
- **Protocol Reference:** See [docs/PROTOCOL_V2.md](docs/PROTOCOL_V2.md) and [docs/PROTOCOL_V2_MESSAGES.md](docs/PROTOCOL_V2_MESSAGES.md) for the Hornet-native COBS protocol.
- **Beginner Panel Tutorial:** See [docs/FIRST_PANEL.md](docs/FIRST_PANEL.md) to build your first cockpit panel with `Hornet.h`.
- **F/A-18C Control Reference:** See [docs/F18C_CONTROL_REFERENCE.md](docs/F18C_CONTROL_REFERENCE.md) for all named controls and positions.

## Known Limitations

- Windows-only (uses Windows API for COM ports and sockets)
- Single DCS instance per bridge instance
- F/A-18C only (the control catalogue in `catalog/fa18c.json`)
- The DCS device/argument data in the catalogue is still copied from DCS-BIOS
  and marked temporary; see [docs/DCS_DATA_PROVENANCE.md](docs/DCS_DATA_PROVENANCE.md)
- Not yet verified end to end on real panels against DCS

## Contributing

Contributions are welcome under the CC BY-NC-SA 4.0 license. See
[CONTRIBUTING.md](CONTRIBUTING.md) for the workflow and local checks, and
[SECURITY.md](SECURITY.md) to report vulnerabilities privately. Notable changes
are recorded in [CHANGELOG.md](CHANGELOG.md).

## Acknowledgments

- **DCS-BIOS:** Temporary source of the catalogue's DCS device and argument data (MIT license)
- **OpenHornet:** Panel designs and test platform
- **DCS Community:** Feedback, testing, and collaborative development

## Disclaimer

This software is provided "AS IS" without warranty. Users assume all responsibility for:
- Hardware compatibility and proper operation
- Safe integration with physical cockpit systems
- Compliance with all applicable licenses when used with third-party projects

Always test thoroughly in a safe environment before operational use.

---

**Hornet Link** — Bridging the gap between your cockpit and the sky.
