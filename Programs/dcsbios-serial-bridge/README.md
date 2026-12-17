# Hornet Link bridge (`hornet-link.exe`)

Windows GUI that connects the Hornet-native DCS exporter (`lua/HornetLinkNative.lua`)
to panels on COM ports using protocol v2.

What it does:
- Receives exporter state on UDP `127.0.0.1:42003`; sends panel inputs to `127.0.0.1:42004`
- Opens any number of COM ports (250000 8N1); asks each for a protocol v2 HELLO and
  keeps asking until a board answers
- Sends each link only the controls its nodes subscribed to
- Mode buttons: Sim, Lamp Test, Maintenance, Wiring Test
- Show Nodes lists every link and the boards behind it
- Log channels for state changes, axes, gauges and diagnostics (frame decodes)
- Export Log, capture-to-disk, self-test, F8 toggles Start/Stop, dry-run mode

## Build (Visual Studio C++ Build Tools)

From this folder:

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Or use the helper script:

```bat
build-package.cmd
```

Installer/package helper (CPack):

```bat
make-installer.cmd ZIP
```

If NSIS is installed, you can also generate a Windows installer:

```bat
make-installer.cmd NSIS
```

Optional configuration argument:

```bat
build-package.cmd Debug
```

Binary output:
- `build/Release/hornet-link.exe`
- `build/package/hornet-link-Release/hornet-link.exe`
- `dist/hornet-link-Release.zip` (from helper script)

Release package contents currently include:
- `hornet-link.exe`
- `HornetLinkNative.lua`
- `quick-start.cmd`
- `README.md`
- `LICENSE` (when available)

## Optional Dear ImGui Prototype

The current production UI is Win32. An optional Dear ImGui prototype target is
available for migration work.

```bat
setup-imgui.cmd
cmake -S . -B build -DHORNET_LINK_ENABLE_IMGUI=ON
cmake --build build --config Release --target hornet-link-imgui
```

Or via helper:

```bat
quick-start.cmd --imgui
```

ImGui prototype output:
- `build/Release/hornet-link-imgui.exe`

## Runtime defaults

- Exporter state on UDP `127.0.0.1:42003`, inputs to `127.0.0.1:42004` (loopback only)
- Serial ports are configured to `250000 8N1`, DTR/RTS off
- COM ports are remembered in `hornet-link.ini` beside the executable

## Startup flags

- `--autostart` starts bridging as soon as the window opens
- `--ports=3,4,5` preloads COM port list
- `--dry-run` receives exporter data and logs it without opening COM ports
- `--imgui` (quick-start only) builds/launches the optional Dear ImGui prototype target
- positional argument `3` is treated as legacy single COM selection compatibility
