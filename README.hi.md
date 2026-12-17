# NetPick — per-app network adapter binding (Windows)

Ek app ka traffic Wi-Fi se, doosri app ka Ethernet se — ek hi time par, bina
global route badle.

Andar aise kaam karta hai: jo app aapne chuni, usme ek chhoti hook DLL inject
hoti hai. Wo us app ke sockets ko chune hue adapter ke IP par bind kar deti
hai. Windows phir us app ka data usi adapter se bhejta hai.

## Kya-kya hai

- `NetPickUI.exe` — GUI (double-click karo, sab kuch isi se set hota hai)
- `NetPick.exe` — CLI engine (`list`, `run`, `inject`, `guard`, startup)
- `NetPickHook64.dll`, `NetPickHook32.dll` — hook DLLs (64-bit / 32-bit apps)
- `probe64.exe`, `probe32.exe` — self-test
- `netpick.ini` — rules file

**Download:** [Releases page](https://github.com/ayank009/NetPick/releases/latest)
se zip lo. Agar .NET 8 Desktop Runtime nahi hai to
`NetPickUI-<version>-win64-selfcontained.zip` wala asset use karo (usme GUI ka
self-contained exe hai).

> Admin se chalao — elevated / doosre user ke processes me inject karne ke liye.

## GUI — 30 second me

1. Zip extract karo, saari files ek hi folder me rakho.
2. `NetPickUI.exe` chalao (title bar me `Run as Admin` dikhe to dabao).
3. **Adapters** (left): adapter list, IP, up/down. Kisi ko chun ke
   **Test Selected** dabao — `probe64` + `probe32` se binding check hoti hai.
4. **Rules** (right): `+ Add Rule` → checkbox (ON/OFF), exe name (ya Browse),
   adapter dropdown. Badlav khud `netpick.ini` me save hote hain.
5. **Start Guard** dabao. Ab jo bhi matching app chalega, wo apne adapter par
   bind hoga. **Activity Log** me sab dikhta rahega.
6. **Startup: ON/OFF** se Windows login par guard auto-start.
   Guard chalte waqt window band (X) karoge to tray me chala jayega — band
   karne ke liye tray icon par right-click → Exit.

## CLI — chhote commands

```
NetPick.exe list
    Saare adapters + IP + ifIndex.

NetPick.exe run "Wi-Fi" -- "C:\Path\app.exe" --arg
    App ko chune hue adapter par bind karke start karo (koi race nahi).

NetPick.exe inject "Ethernet" 1234
    Pehle se chal rahi process (pid) ko bind karo.

NetPick.exe guard
NetPick.exe guard --config "D:\my\netpick.ini"
    netpick.ini ki rules ke hisaab se naye processes ko bind karta rahega.
    File save karte hi rules khud reload ho jaate hain.

NetPick.exe install-startup
NetPick.exe uninstall-startup
    Guard ko Windows startup me daalo / hatao.
```

Adapter ka naam (`Ethernet`, `Wi-Fi`), naam ka koi part, `ifIndex` number, ya
uska IP — koi bhi likh sakte ho.

## Rules file — `netpick.ini`

```ini
chrome.exe = Wi-Fi
game*.exe = Ethernet
HD-Player.exe = 10.217.241.32

#! msedge.exe = Ethernet      ← disabled rule (GUI me checkbox untick)
```

- Left: exe ka naam, `*` wildcard chalta hai, case ka farak nahi.
- Right: adapter ka naam / ifIndex / IP.
- `#` ya `;` = comment. `#!` = rule OFF.
- Pehli match hone wali rule lagti hai.

## Self-test

```
NetPick.exe run "Ethernet" -- .\probe64.exe <adapter-ka-IP> 1.1.1.1 80
NetPick.exe run "Ethernet" -- .\probe32.exe <adapter-ka-IP> 1.1.1.1 80
```

5 tarike test hote hain: normal `connect`, `GetProcAddress("connect")`,
`ConnectEx`, UDP `sendto`, `bind` + `connect`. Sab bind hue to
`RESULT: ALL PASS` aata hai. GUI me **Test Selected** yahi karta hai.

## Source se build karo

Chahiye: [Zig 0.17.x](https://ziglang.org/download/) aur (sirf GUI ke liye)
[.NET 8 SDK](https://dotnet.microsoft.com/download/dotnet/8.0).

```powershell
.\scripts\build.ps1 -ZigPath C:\tools\zig\zig.exe
.\scripts\package.ps1 -Version 1.0.0
```

- `scripts\build.ps1` sab kuch `dist\` me banata hai.
- `-SelfContainedGui` lagao to GUI bina .NET ke chalta hai (~150 MB).
- Manual `zig cc` commands aur poora structure [README.md](README.md) me hai.

## Folder structure

```
src\       C source (netpick.c, hook.c, probe.c)
ui\        WPF GUI ka C# + XAML source
examples\  sample netpick.ini
scripts\   build.ps1, package.ps1, demo.cmd
docs\      ARCHITECTURE.md, screenshots
.github\   CI workflow (build + release on tag)
```

Repo me sirf source hai. Ready-made exe/dll **Releases** se milte hain.

## Dhyan rakho

- Elevated processes ke liye Admin chahiye.
- `guard` har ~150 ms scan karta hai — naye process ki pehli connection
  kabhi-kabhi nikal sakti hai. Zero-race ke liye `run` use karo.
- Sirf Winsock (`ws2_32`) hook hota hai. Raw sockets / apna network stack
  wale apps cover nahi hote.
- Injection `CreateRemoteThread(LoadLibraryW)` se hoti hai — kuch
  anti-cheat/antivirus isko flag kar sakte hain. Ye networking tool hai,
  stealth injector nahi.
- Debug logs: `NETPICK_DEBUG=1` (engine), ya `%TEMP%\netpick.debug` file
  banao (hook log `%TEMP%\netpick_hook.log`).

## License

[MIT](LICENSE) © 2026 ayank009

---

[English README →](README.md)
