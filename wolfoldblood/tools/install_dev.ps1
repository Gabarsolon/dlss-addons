# Copies the development build next to WolfOldBlood_x64.exe. -CoreOnly is safe while the game runs.
# A full install also puts ReShade (as opengl32.dll) and nvngx_dlss.dll there when they are missing.
# -Remove takes out what this script put there (not captures, logs or settings).
param(
    [string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\Wolfenstein The Old Blood',
    [string]$ReShade = 'C:\ProgramData\ReShade\ReShade64.dll',
    [string]$Dlss = 'C:\Program Files (x86)\Steam\steamapps\common\RE3-nonrt\nvngx_dlss.dll',
    [switch]$CoreOnly,
    [switch]$Remove
)
$ErrorActionPreference = 'Stop'
if (!(Test-Path (Join-Path $Game 'WolfOldBlood_x64.exe'))) { throw "WolfOldBlood_x64.exe not found in $Game" }
$build = Join-Path $PSScriptRoot '..\build\dev'
if (!$CoreOnly -and (Get-Process WolfOldBlood_x64 -ErrorAction SilentlyContinue)) { throw 'Close the game first, or use -CoreOnly.' }
$opengl = Join-Path $Game 'opengl32.dll'
if ((Test-Path $opengl) -and (Get-Item $opengl).VersionInfo.ProductName -ne 'ReShade') { throw 'opengl32.dll in the game folder is not ReShade; not touching it.' }
if ($Remove) {
    'opengl32.dll', 'wobdlss.addon64', 'wobdlss_core.dll', 'nvngx_dlss.dll', 'nvngx_vsr.dll' |
        ForEach-Object { Join-Path $Game $_ } | Where-Object { Test-Path $_ } | Remove-Item
    return
}
if (!$CoreOnly) {
    if (!(Test-Path $opengl)) { Copy-Item $ReShade $opengl }
    $runtime = Join-Path $Game 'nvngx_dlss.dll'
    if (!(Test-Path $runtime)) { Copy-Item $Dlss $runtime }
    Copy-Item (Join-Path $build 'wobdlss.addon64') $Game -Force
}
Copy-Item (Join-Path $build 'wobdlss_core.dll') $Game -Force
# RTX Video Super Resolution for the videos, when the SDK is there.
if ($env:RTX_VIDEO_SDK) {
    $vsr = Join-Path $Game 'nvngx_vsr.dll'
    if (!(Test-Path $vsr)) { Copy-Item (Join-Path $env:RTX_VIDEO_SDK 'bin\Windows\x64\rel\nvngx_vsr.dll') $vsr }
}
