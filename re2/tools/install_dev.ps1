# Copies the development build next to re2.exe. -CoreOnly is safe while the game runs.
param(
    [string]$Game = 'D:\SteamLibrary\steamapps\common\RESIDENT EVIL 2  BIOHAZARD RE2',
    [switch]$CoreOnly
)
$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot '..\build\dev'
if (!$CoreOnly) {
    if (Get-Process re2 -ErrorAction SilentlyContinue) { throw 'Close the game first, or use -CoreOnly.' }
    Copy-Item (Join-Path $build 're2dlaa.addon64') $Game -Force
}
Copy-Item (Join-Path $build 're2dlaa_core.dll') $Game -Force
$autorun = Join-Path $Game 'reframework\autorun'
New-Item -ItemType Directory -Force $autorun, (Join-Path $Game 'reframework\data') | Out-Null
Copy-Item (Join-Path $PSScriptRoot '..\reframework\autorun\re2dlaa.lua') $autorun -Force
