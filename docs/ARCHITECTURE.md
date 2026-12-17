# NetPick architecture

NetPick binds individual Windows processes to a chosen network adapter. It is
three small C components plus a WPF settings app:

```
NetPick.exe ──► injects ──► NetPickHook64.dll / NetPickHook32.dll (inside target process)
   │                              │
   │                              ├─ reads Local\NetPickCfg_<pid>  (IPv4 + IPv6 of adapter)
   │                              └─ patches ws2_32 IAT + EAT, binds sockets before connect
   │
   ├─ netpick.ini   (guard rules: exe pattern = adapter)
   └─ probe64.exe / probe32.exe   (self-test clients)
```

Everything is plain C (built with `zig cc`, no MSVC needed) except the GUI,
which is .NET 8 WPF in `ui/`.

## 1. Adapter selection

`NetPick.exe` enumerates adapters with `GetAdaptersAddresses()`
(`enum_adapters` in `src/netpick.c`), skipping loopback. For each adapter it
keeps: friendly name (`Ethernet`, `Wi-Fi`), description, `IfIndex`, oper-status,
first non-link-local IPv4 and IPv6 addresses.

A user-supplied adapter spec is resolved (`resolve_from_list`) as:

1. exact friendly name (case-insensitive),
2. substring of friendly name or description,
3. numeric `ifIndex`,
4. IPv4 address match.

The resolved adapter's IPv4 and IPv6 strings are what the hook will bind to.

## 2. Injection

`inject_into_pid()` in `src/netpick.c` does:

1. `OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
   PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | PROCESS_SUSPEND_RESUME)`.
2. Pick the DLL by target bitness: `IsWow64Process` decides
   `NetPickHook32.dll` vs `NetPickHook64.dll` (`target_is_wow64`).
3. Create a 512-byte page-file mapping `Local\NetPickCfg_<pid>` and write the
   adapter addresses into it:
   - offset `0`    : `wchar_t ip4[64]`
   - offset 64 wch : `wchar_t ip6[64]`
4. `VirtualAllocEx` + `WriteProcessMemory` the full DLL path into the target.
5. Resolve `LoadLibraryW` in the target's `kernel32` (via remote export walk)
   and `CreateRemoteThread` it with the DLL path.
6. Resolve the `NetPick_Init` export of the loaded hook DLL in the target and
   `CreateRemoteThread` it, then wait.

`NetPick_Init` is the real setup: it opens the config mapping, copies the IP
strings into globals, and installs the hooks. `DllMain` only resolves the
module handle — no hooking from loader lock.

## 3. The hook DLL (`src/hook.c`)

The hook does **not** statically import `ws2_32`; it calls `LoadLibraryW` /
`GetProcAddress` at runtime so it can grab the real function pointers first.

Patched functions:

| Function   | Why |
|------------|-----|
| `connect`  | TCP connect on an already-created socket |
| `WSAConnect` | same, Winsock 2 variant |
| `sendto`   | UDP send on an unbound socket |
| `WSASendTo` | overlapped UDP send |
| `WSASendMsg` | `WSASendMsg` on an unbound socket |
| `WSAIoctl` | only when `dwIoControlCode == SIO_GET_EXTENSION_FUNCTION_POINTER` and the GUID is `WSAID_CONNECTEX` — the returned pointer is wrapped so `ConnectEx` also binds first |
| `bind`     | explicit binds are redirected to the adapter IP |

Patching is done in two places:

- **IAT** of every module currently loaded in the process (`EnumModules`-style
  walk over PEB / `GetModuleHandle` list) that imports the symbol from
  `ws2_32.dll`.
- **EAT** of `ws2_32.dll` itself, so `GetProcAddress(ws2_32, "connect")` (used
  by many runtimes) also returns the wrapper.

Each wrapper decides whether to pre-bind:

1. If the socket is already bound to a non-wildcard address, pass through.
2. If the destination is loopback (`127.0.0.0/8`, `::1`) or the socket family
   doesn't match the configured address, pass through.
3. If the adapter has no address of that family:
   - IPv6 connect while adapter is IPv4-only → return `WSAENETUNREACH` so the
     app falls back to IPv4 quickly instead of hanging.
4. Otherwise `bind()` the socket to the adapter IP (port 0) and call the real
   function.

Because Windows routes a bound socket through the interface that owns the
source address, the app's packets leave through the chosen adapter.

Debug logging is off by default. Create an empty file `%TEMP%\netpick.debug`
to enable hook logs in `%TEMP%\netpick_hook.log` (`hlog` in `hook.c`).

## 4. `run` mode — zero race

`NetPick.exe run "<adapter>" -- <exe> [args...]`:

1. `CreateProcessW` with `DEBUG_ONLY_THIS_PROCESS | CREATE_NEW_PROCESS_GROUP`.
2. Wait for the initial breakpoint, restore the original byte at the entry
   point, rewind the program counter (`RIP` on x64, `EIP` on WOW64) to the entry
   point.
3. Inject the hook (same `inject_into_pid` path) while the process is still at
   its entry point — before any socket call can happen.
4. Detach the debugger (`DebugActiveProcessStop`) and keep the process running.

After detaching, the engine polls the process tree every ~120 ms
(`CreateToolhelp32Snapshot`, parent PID chain) and injects any new child
process the target spawns, so emulator front-ends that launch the real player
as a child are covered too.

## 5. `guard` mode — rule driven

`NetPick.exe guard [--config path]` runs a loop every ~150 ms:

1. Enumerate processes (`CreateToolhelp32Snapshot`).
2. For each process, match its image name against rules loaded from
   `netpick.ini` (`wild_match`: `*` wildcard, case-insensitive). First match
   wins.
3. Skip processes already injected with the current adapter config.
4. Resolve the rule's adapter (name / ifIndex / IP) to a current IP pair; if
   the adapter's IP changed since the last injection, re-inject so the hook
   picks up the new address.
5. Hot-reload: `netpick.ini` modification time is checked each loop; when it
   changes, rules are re-read and the tracked set is reset so new rules apply
   immediately.

Rules format (`examples/netpick.ini`):

```ini
chrome.exe = Wi-Fi
game*.exe = Ethernet
HD-Player.exe = 10.217.241.32
#! msedge.exe = Ethernet     ← disabled rule (GUI writes '#!' for unticked rows)
```

`#` and `;` start comments. `#!` is a disabled rule. A rule is written by the
GUI as `#!` when its checkbox is unticked, so toggling never loses the text.

## 6. Self-test (`src/probe.c`)

`probe64.exe <expected_local_ip> <dest_ip> <dest_port>` opens a socket five
different ways and checks `getsockname()` after each attempt:

1. direct `connect`
2. `GetProcAddress("connect")` (EAT path)
3. `ConnectEx` via `WSAIoctl`
4. UDP `sendto`
5. `bind` + `connect`

It prints PASS/FAIL per test and `RESULT: ALL PASS` only if all five bound to
the expected IP. `probe32.exe` is the same source compiled for x86 to exercise
WOW64 injection.

## 7. GUI (`ui/`)

`NetPickUI.exe` is a .NET 8 WPF app (`net8.0-windows`, WPF + WinForms for the
tray icon). It is a settings shell around the engine:

- Lists adapters with `System.Net.NetworkInformation.NetworkInterface`
  (`GetAllNetworkInterfaces`), skipping loopback.
- Reads/writes `netpick.ini` next to itself (600 ms debounce on edits; unticked
  rows are written as `#! name = adapter`).
- Starts/stops `NetPick.exe guard --config <path>` as a child process and
  streams its stdout into the Activity Log.
- Runs the self-test by invoking
  `NetPick.exe run <adapter> -- probe64.exe <adapter-ip> 1.1.1.1 80` and the
  same with `probe32.exe`.
- Startup toggle calls `NetPick.exe install-startup` / `uninstall-startup`
  (Startup-folder `NetPick Guard.cmd`).
- Close button hides to tray while guard is running; tray menu has
  Show / Exit.
- Shows a "Run as Admin" button when the process is not elevated.

## 8. Build

```
scripts\build.ps1   [-ZigPath <zig.exe>] [-OutDir dist] [-SelfContainedGui]
scripts\package.ps1 [-Version 1.0.0] [-DistDir dist] [-OutDir release]
```

`build.ps1` produces in `dist/`:

- `NetPick.exe`
- `NetPickHook64.dll`, `NetPickHook32.dll`
- `probe64.exe`, `probe32.exe`
- `NetPickUI.exe` (framework-dependent single file, ~230 KB; needs .NET 8
  Desktop Runtime) — or a self-contained single file (~150 MB) with
  `-SelfContainedGui`
- `netpick.ini` (copy of `examples/netpick.ini`), `README.md`, `LICENSE`

GitHub Actions (`.github/workflows/build.yml`) does the same on
`windows-latest`, uploads the `dist/` folder as an artifact, and on any tag
`v*` creates a GitHub Release with two assets:
`NetPick-<ver>-win64.zip` (full lightweight package) and
`NetPickUI-<ver>-win64-selfcontained.zip` (GUI single-file, no .NET runtime
needed).

## 9. Known limits

- Requires Administrator for processes owned by other users / elevated apps.
- `guard` scans every ~150 ms; a brand-new process can slip one connection out
  before injection. Use `run` for zero-race startup.
- Only Winsock (`ws2_32`) is intercepted. Apps using raw sockets, WinHTTP with
  a proxy, or their own user-mode network stack (some VPN clients) are not
  covered.
- IPv6: the hook binds to the adapter's IPv6 if it has one; on IPv4-only
  adapters IPv6 connects fail fast with `WSAENETUNREACH` so apps fall back to
  IPv4.
- The DLL is injected with `CreateRemoteThread(LoadLibraryW)` — some anti-cheat
  / anti-malware products will flag or block that. This is a networking tool,
  not a stealth injector.
