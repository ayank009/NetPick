# Changelog

All notable changes to NetPick are documented in this file.
The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project uses [Semantic Versioning](https://semver.org/).

## [1.0.0] - 2026-12-17

First public release.

### Added

- **Core engine (`NetPick.exe`)**
  - `list` — enumerate network adapters (friendly name, state, IPv4/IPv6, ifIndex).
  - `run <adapter> -- <exe> [args...]` — start an app bound to a chosen adapter.
    Uses a debugger entry-point breakpoint to inject before the app's first
    socket call (no race), then detaches and keeps injecting child processes.
  - `inject <adapter> <pid>` — bind an already running process.
  - `guard [--config path]` — background watcher that matches running and new
    processes against `netpick.ini` rules (supports `*` wildcards), re-binds
    when the adapter IP changes, and hot-reloads the config on file change.
  - `install-startup` / `uninstall-startup` — Startup-folder entry for guard.
- **Hook DLLs (`NetPickHook64.dll`, `NetPickHook32.dll`)**
  - Binds sockets to the selected adapter's IPv4/IPv6 address before
    `connect`, `WSAConnect`, `sendto`, `WSASendTo`, `WSASendMsg`, `WSAIoctl`
    (ConnectEx) and `bind`, by patching `ws2_32` IAT and EAT entries.
  - Loopback traffic is left untouched.
  - IPv6 connections on an IPv4-only adapter fail fast with `WSAENETUNREACH`
    so the app falls back to IPv4.
  - Works for both x64 and 32-bit (WOW64) processes.
- **GUI (`NetPickUI.exe`)** — dark-themed WPF settings app:
  - Adapter list with state, IPv4/IPv6 and ifIndex; one-click self-test.
  - Rules editor (enable/disable checkbox, exe name or browse, adapter
    dropdown, delete), auto-saved to `netpick.ini` with live guard reload.
  - Start/Stop guard with live log output.
  - Startup toggle, tray icon (close hides to tray while guard runs),
    "Run as Admin" button when not elevated.
- **Self-test probes (`probe64.exe`, `probe32.exe`)** — verify five binding
  paths (connect, GetProcAddress connect, ConnectEx, UDP sendto, bind+connect).
- **Build tooling** — `scripts/build.ps1`, `scripts/package.ps1`,
  GitHub Actions workflow (build + release on tags), lightweight release zip
  plus a self-contained GUI zip (no .NET runtime required).

[1.0.0]: https://github.com/ayank009/NetPick/releases/tag/v1.0.0
