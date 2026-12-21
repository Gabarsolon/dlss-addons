# Copies the development build next to WolfNewOrder_x64.exe. -CoreOnly is safe while the game runs.
param(
    [string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\Wolfenstein.The.New.Order',
    [switch]$CoreOnly
)
$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot '..\build\dev'
if (!$CoreOnly) {
    if (Get-Process WolfNewOrder_x64 -ErrorAction SilentlyContinue) { throw 'Close the game first, or use -CoreOnly.' }
    Copy-Item (Join-Path $build 'wnodlss.addon64') $Game -Force
    Remove-Item (Join-Path $Game 'wnoprobe.addon64') -ErrorAction SilentlyContinue
}
Copy-Item (Join-Path $build 'wnodlss_core.dll') $Game -Force
