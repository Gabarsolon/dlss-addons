# Copies the development build next to re3.exe. -CoreOnly is safe while the game runs.
param(
    [string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\RE3',
    [switch]$CoreOnly
)
$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot '..\build\dev'
if (!$CoreOnly) {
    if (Get-Process re3 -ErrorAction SilentlyContinue) { throw 'Close the game first, or use -CoreOnly.' }
    Copy-Item (Join-Path $build 're3dlaa.addon64') $Game -Force
}
Copy-Item (Join-Path $build 're3dlaa_core.dll') $Game -Force
$autorun = Join-Path $Game 'reframework\autorun'
New-Item -ItemType Directory -Force $autorun, (Join-Path $Game 'reframework\data') | Out-Null
Copy-Item (Join-Path $PSScriptRoot '..\reframework\autorun\re3dlaa.lua') $autorun -Force
