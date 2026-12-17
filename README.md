# NetPick

**Per-app network adapter binding for Windows.** Send one app out of Wi-Fi,
another out of Ethernet (or a VPN tunnel, or a hotspot) — at the same time,
without touching global routes or a VM.

![NetPick GUI](docs/screenshot.png)

[![Build](https://github.com/ayank009/NetPick/actions/workflows/build.yml/badge.svg)](https://github.com/ayank009/NetPick/actions/workflows/build.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
![Platform: Windows 10/11](https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-blue)

NetPick injects a tiny hook DLL into the process you choose. The hook binds
that process's sockets to the IP address of the adapter you picked before
every `connect` / `sendto`. Windows then routes those packets out through that
adapter, while every other app keeps using the default route.

---

## Features

- **GUI (`NetPickUI.exe`)** — dark WPF app: adapter list with live state,
  rules editor with enable/disable checkboxes, one-click self-test, start/stop
  guard with live log, tray icon, startup toggle, "Run as Admin" button.
- **CLI (`NetPick.exe`)** — `list`, `run`, `inject`, `guard`,
  `install-startup` / `uninstall-startup`.
- **Zero-race `run` mode** — the target is started under a debugger, hooked at
  its entry point before the first socket call, then the debugger detaches.
  Child processes spawned by the target are picked up too.
- **Rule-based `guard` mode** — watches running and new processes against
  `netpick.ini` (with `*` wildcards), re-binds when the adapter's IP changes,
  and hot-reloads the config file on save.
- **64-bit and 32-bit** — `NetPickHook64.dll` and `NetPickHook32.dll`; both
  x64 and WOW64 processes are handled automatically.
- **Covers the common Winsock paths** — `connect`, `WSAConnect`, `sendto`,
  `WSASendTo`, `WSASendMsg`, `ConnectEx` (via `WSAIoctl`) and `bind`, patched
  in both the IAT of loaded modules and the `ws2_32` export table.
- **Loopback is left alone**, and IPv6 on an IPv4-only adapter fails fast with
  `WSAENETUNREACH` so apps fall back to IPv4 instead of hanging.
- **Self-test probes** (`probe64.exe`, `probe32.exe`) prove the binding on
  five different socket paths.
- **No runtime dependencies** for the C parts (statically linked, built with
  Zig). No MSVC required to build from source.

## Download

Grab the latest release from the
[**Releases page**](https://github.com/ayank009/NetPick/releases/latest):

| Asset | What it is |
|-------|------------|
| `NetPick-<version>-win64.zip` | Full package: engine, hook DLLs, probes, GUI, sample `netpick.ini`, README, LICENSE |
| `NetPickUI-<version>-win64-selfcontained.zip` | The GUI as one self-contained exe — no .NET runtime needed (~58 MB zip) |

The `NetPickUI.exe` inside the zip is framework-dependent (~230 KB) and needs
the [.NET 8 Desktop Runtime](https://dotnet.microsoft.com/download/dotnet/8.0)
(x64). If you don't want to install .NET, use the `selfcontained` exe instead.
The CLI (`NetPick.exe`) and hook DLLs have no dependencies at all.

> Run as **Administrator** to bind elevated or other-user processes.

## Quick start — GUI

1. Extract the zip to a folder (keep all files together).
2. Run `NetPickUI.exe` (click **Run as Admin** in the title bar if it appears).
3. **Adapters** (left): your network adapters with state, IPv4/IPv6 and
   ifIndex. Select one and press **Test Selected** to verify binding with
   `probe64` + `probe32`.
4. **Rules** (right): add a row per app —
   checkbox (rule ON/OFF), exe name (or **Browse**), adapter dropdown.
   Changes are saved to `netpick.ini` automatically.
5. Press **Start Guard**. Every matching process, now or later, is bound to
   its adapter. Activity Log shows what happened.
6. **Startup: ON/OFF** adds/removes the guard from Windows startup.
   Closing the window while guard runs hides it to the tray; exit from the
   tray menu.

![Self-test](docs/screenshot-selftest.png)

## Quick start — CLI

```powershell
# List adapters (name, state, IPv4, IPv6, ifIndex)
NetPick.exe list

# Start an app bound to one adapter (zero race)
NetPick.exe run "Wi-Fi" -- "C:\Path\To\app.exe" --some-arg

# Bind an already-running process
NetPick.exe inject "Ethernet" 1234

# Run the rule-based guard
NetPick.exe guard
NetPick.exe guard --config "D:\my\netpick.ini"

# Add / remove guard from Windows startup
NetPick.exe install-startup
NetPick.exe uninstall-startup
```

An adapter can be referenced by friendly name (`Ethernet`, `Wi-Fi`), a
substring of the name/description, its `ifIndex` number, or its IPv4 address.

## Rules — `netpick.ini`

`netpick.ini` lives next to `NetPick.exe` (see
[`examples/netpick.ini`](examples/netpick.ini)):

```ini
# <exe name or wildcard> = <adapter name | ifIndex | IP>
chrome.exe = Wi-Fi
game*.exe = Ethernet
HD-Player.exe = 10.217.241.32

#! msedge.exe = Ethernet      ← disabled rule (unticked in the GUI)
```

- Left side matches the process image name, case-insensitive; `*` is a
  wildcard.
- Right side is resolved against the adapter list (name, substring, ifIndex,
  IP).
- `#` and `;` start comments. `#!` marks a disabled rule — the GUI writes it
  when you untick a checkbox, so the rule text is kept.
- First matching rule wins.

## Self-test

```powershell
NetPick.exe run "Ethernet" -- .\probe64.exe <expected-adapter-ip> 1.1.1.1 80
NetPick.exe run "Ethernet" -- .\probe32.exe <expected-adapter-ip> 1.1.1.1 80
```

`probe` tries five socket paths (direct `connect`, `GetProcAddress("connect")`,
`ConnectEx`, UDP `sendto`, `bind` + `connect`) and checks `getsockname()`
after each. It prints `RESULT: ALL PASS` when every path bound to the expected
IP. The GUI does this for you with **Test Selected**.

## Build from source

Requirements:

- [Zig](https://ziglang.org/download/) **0.17.x** (provides `zig cc` — no MSVC
  needed)
- [.NET 8 SDK](https://dotnet.microsoft.com/download/dotnet/8.0) (GUI only)

```powershell
# One-shot build: dist\ gets all binaries + sample config + docs
.\scripts\build.ps1 -ZigPath C:\tools\zig\zig.exe

# Optional: self-contained GUI (no .NET needed on target, ~150 MB)
.\scripts\build.ps1 -ZigPath C:\tools\zig\zig.exe -SelfContainedGui

# Zip dist\ into release\NetPick-<version>-win64.zip
.\scripts\package.ps1 -Version 1.0.0
```

Or compile by hand:

```powershell
zig cc -target x86_64-windows-gnu -O2 -shared -o NetPickHook64.dll src\hook.c
zig cc -target x86-windows-gnu    -O2 -shared -o NetPickHook32.dll src\hook.c
zig cc -target x86_64-windows-gnu -O2 -o NetPick.exe src\netpick.c -lws2_32 -liphlpapi -lshell32 -ladvapi32
zig cc -target x86_64-windows-gnu -O2 -o probe64.exe src\probe.c -lws2_32
zig cc -target x86-windows-gnu    -O2 -o probe32.exe src\probe.c -lws2_32

dotnet publish ui -c Release -r win-x64 --self-contained false -p:PublishSingleFile=true -o dist
```

CI: [`.github/workflows/build.yml`](.github/workflows/build.yml) builds on
`windows-latest` for every push/PR and publishes a GitHub Release when a `v*`
tag is pushed.

## Project structure

```
NetPick/
├─ src/                  C sources
│  ├─ netpick.c          engine: list / run / inject / guard / startup
│  ├─ hook.c             injected DLL: ws2_32 IAT+EAT hooks, socket binding
│  └─ probe.c            self-test client (x64 + x86)
├─ ui/                   WPF GUI (.NET 8, C# + XAML)
├─ examples/netpick.ini  sample rules file
├─ scripts/
│  ├─ build.ps1          build everything into dist/
│  ├─ package.ps1        zip dist/ into release/
│  └─ demo.cmd           quick local demo (list + self-test + guard)
├─ docs/
│  ├─ ARCHITECTURE.md    how injection, hooking and guard work
│  ├─ screenshot.png
│  └─ screenshot-selftest.png
├─ .github/workflows/build.yml
├─ CHANGELOG.md
├─ README.hi.md          Hinglish quick guide
└─ LICENSE               MIT
```

Binaries are **not** committed — download them from Releases or build them.

## How it works (short)

1. `NetPick.exe` finds the adapter's IPv4/IPv6 and writes them into a named
   shared memory section `Local\NetPickCfg_<pid>`.
2. It injects `NetPickHook64.dll` (or `32`) into the target with
   `CreateRemoteThread(LoadLibraryW)` and calls its `NetPick_Init` export.
3. The hook patches `ws2_32` imports (IAT of every loaded module + the
   `ws2_32` export table). Before `connect` / `sendto` / `ConnectEx` it binds
   an unbound socket to the adapter's IP; the OS then routes it through that
   adapter.

Full details, including the `run` debugger trick and the guard loop, are in
[`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).

## Notes & limitations

- Administrator is required to inject into elevated processes.
- `guard` scans every ~150 ms; a process that connects within that window can
  slip one connection out. Use `run` for zero-race startup.
- Only Winsock (`ws2_32`) is intercepted — raw sockets, apps with their own
  network stack, or proxies are not covered.
- `CreateRemoteThread(LoadLibraryW)` is a normal, visible injection technique.
  Some anti-cheat / anti-malware products will flag or block it; NetPick is a
  networking tool, not a stealth injector.
- Debug logs: set `NETPICK_DEBUG=1` for engine logs, or create an empty file
  `%TEMP%\netpick.debug` to make the hook log to `%TEMP%\netpick_hook.log`.

## Contributing

Issues and pull requests are welcome. Keep changes buildable with
`scripts\build.ps1` and include a note on how you verified the change (probe
output, adapter setup, Windows version).

## License

[MIT](LICENSE) © 2026 ayank009

---

[Hinglish guide →](README.hi.md)
