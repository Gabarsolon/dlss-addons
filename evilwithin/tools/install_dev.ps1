# Copies the development build next to EvilWithin.exe. -CoreOnly is safe while the game runs.
param(
    [string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\TheEvilWithin',
    [switch]$CoreOnly
)
$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot '..\build\dev'
if (!$CoreOnly) {
    if (Get-Process EvilWithin -ErrorAction SilentlyContinue) { throw 'Close the game first, or use -CoreOnly.' }
    Copy-Item (Join-Path $build 'tewdlss.addon64') $Game -Force
}
Copy-Item (Join-Path $build 'tewdlss_core.dll') $Game -Force
