@echo off
setlocal
cd /d "%~dp0.."
title NetPick Demo
echo ============================================
echo  NetPick - per-app adapter binding demo
echo ============================================
echo.
echo [1/3] Adapters:
NetPick.exe list
echo.
set "NPIP="
for /f "usebackq delims=" %%i in (`powershell -NoProfile -Command "$a = Get-NetIPAddress -InterfaceAlias 'Ethernet' -AddressFamily IPv4 -ErrorAction SilentlyContinue | Where-Object { $_.IPAddress -notlike '169.254.*' } | Select-Object -First 1; if ($a) { $a.IPAddress }"`) do set "NPIP=%%i"
if "%NPIP%"=="" (
  echo [2/3] No IPv4 on the "Ethernet" adapter - skipping self-test.
  goto :guard
)
echo [2/3] Self-test: probe64 bound to Ethernet (%NPIP%) - 5 checks
NetPick.exe run "Ethernet" -- probe64.exe %NPIP% 1.1.1.1 80
echo.
:guard
echo [3/3] Guard - binds new processes according to netpick.ini rules
echo       Press Ctrl+C or close this window to stop.
echo.
NetPick.exe guard
echo.
pause
