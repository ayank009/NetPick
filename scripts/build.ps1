#requires -Version 5.1
<#
.SYNOPSIS
  Builds NetPick: C engine + hook DLLs + probes (Zig) and the WPF GUI (.NET 8).

.DESCRIPTION
  Requirements:
    - Zig 0.17.x  (for the C parts)  -> pass -ZigPath, set $env:ZIG, or have zig.exe on PATH
    - .NET 8 SDK  (for the GUI)      -> https://dotnet.microsoft.com/download

  Output goes to -OutDir (default: <repo>\dist).

.PARAMETER SelfContainedGui
  Publish NetPickUI.exe as a self-contained single file (no .NET runtime
  needed on the target machine, ~150 MB). Default is framework-dependent
  (~230 KB, needs .NET 8 Desktop Runtime).

.EXAMPLE
  .\scripts\build.ps1 -ZigPath C:\tools\zig\zig.exe
#>
param(
    [string]$ZigPath = $env:ZIG,
    [string]$OutDir = (Join-Path $PSScriptRoot '..\dist'),
    [switch]$SelfContainedGui,
    [string]$Configuration = 'Release'
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

function Find-Zig {
    param([string]$Hint)
    if ($Hint) {
        if (Test-Path -LiteralPath $Hint -PathType Leaf) { return (Resolve-Path -LiteralPath $Hint).Path }
        $candidate = Join-Path $Hint 'zig.exe'
        if (Test-Path -LiteralPath $candidate) { return (Resolve-Path -LiteralPath $candidate).Path }
        throw "Zig not found at -ZigPath / `$env:ZIG: $Hint"
    }
    $cmd = Get-Command zig.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw 'zig.exe not found. Install Zig 0.17.x and pass -ZigPath <path\to\zig.exe> or set $env:ZIG.'
}

$zig = Find-Zig $ZigPath
$zigVersion = & $zig version
Write-Host "[build] zig: $zig ($zigVersion)"

if (-not (Get-Command dotnet -ErrorAction SilentlyContinue)) {
    throw 'dotnet not found. Install the .NET 8 SDK to build the GUI (ui/).'
}

$out = if ([System.IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $root $OutDir }
New-Item -ItemType Directory -Force -Path $out | Out-Null

function Invoke-Step {
    param([string]$Label, [string]$Exe, [string[]]$Arguments)
    Write-Host "[build] $Label"
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Label failed (exit $LASTEXITCODE)" }
}

$src = Join-Path $root 'src'

Invoke-Step 'NetPickHook64.dll' $zig @(
    'cc', '-target', 'x86_64-windows-gnu', '-O2', '-shared',
    '-o', (Join-Path $out 'NetPickHook64.dll'), (Join-Path $src 'hook.c'))

Invoke-Step 'NetPickHook32.dll' $zig @(
    'cc', '-target', 'x86-windows-gnu', '-O2', '-shared',
    '-o', (Join-Path $out 'NetPickHook32.dll'), (Join-Path $src 'hook.c'))

Invoke-Step 'NetPick.exe' $zig @(
    'cc', '-target', 'x86_64-windows-gnu', '-O2',
    '-o', (Join-Path $out 'NetPick.exe'), (Join-Path $src 'netpick.c'),
    '-lws2_32', '-liphlpapi', '-lshell32', '-ladvapi32')

Invoke-Step 'probe64.exe' $zig @(
    'cc', '-target', 'x86_64-windows-gnu', '-O2',
    '-o', (Join-Path $out 'probe64.exe'), (Join-Path $src 'probe.c'), '-lws2_32')

Invoke-Step 'probe32.exe' $zig @(
    'cc', '-target', 'x86-windows-gnu', '-O2',
    '-o', (Join-Path $out 'probe32.exe'), (Join-Path $src 'probe.c'), '-lws2_32')

$selfContained = if ($SelfContainedGui) { 'true' } else { 'false' }
Write-Host "[build] NetPickUI.exe (self-contained=$selfContained)"
& dotnet publish (Join-Path $root 'ui') -c $Configuration -r win-x64 `
    --self-contained $selfContained -p:PublishSingleFile=true -o $out --nologo
if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed (exit $LASTEXITCODE)" }

# zig cc leaves .pdb debug files and an import .lib for the hook DLLs - drop them.
Get-ChildItem -LiteralPath $out -File |
    Where-Object { $_.Extension -in '.pdb', '.lib', '.obj' } |
    Remove-Item -Force

Copy-Item (Join-Path $root 'examples\netpick.ini') (Join-Path $out 'netpick.ini') -Force
Copy-Item (Join-Path $root 'README.md') (Join-Path $out 'README.md') -Force
Copy-Item (Join-Path $root 'LICENSE') (Join-Path $out 'LICENSE') -Force

Write-Host "[build] done -> $out"
Get-ChildItem $out -File | Select-Object Name, Length | Format-Table -AutoSize
