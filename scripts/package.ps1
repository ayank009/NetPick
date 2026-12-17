#requires -Version 5.1
<#
.SYNOPSIS
  Zips the build output into release\NetPick-<Version>-win64.zip.

.EXAMPLE
  .\scripts\package.ps1 -Version 1.0.0
#>
param(
    [string]$DistDir = (Join-Path $PSScriptRoot '..\dist'),
    [string]$Version = '0.0.0',
    [string]$OutDir = (Join-Path $PSScriptRoot '..\release')
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$dist = (Resolve-Path -LiteralPath $DistDir).Path
$out = if ([System.IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $root $OutDir }
New-Item -ItemType Directory -Force -Path $out | Out-Null

$zip = Join-Path $out "NetPick-$Version-win64.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }

$files = Get-ChildItem -LiteralPath $dist -File |
    Where-Object { $_.Extension -notin '.zip', '.pdb', '.lib', '.obj' }
if (-not $files) { throw "No files found in $dist - run scripts\build.ps1 first." }

Compress-Archive -Path ($files | ForEach-Object { $_.FullName }) -DestinationPath $zip -CompressionLevel Optimal
$size = [math]::Round((Get-Item -LiteralPath $zip).Length / 1MB, 2)
Write-Host "[package] $zip ($size MB)"
