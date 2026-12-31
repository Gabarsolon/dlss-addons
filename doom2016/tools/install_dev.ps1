# Copies the development build next to DOOMx64.exe. -CoreOnly is safe while the game runs.
# -Remove takes out everything this script put there (not captures or logs).
param(
    [string]$Game = 'Y:\.local\share\Steam\steamapps\common\DOOM',
    [string]$ReShade = 'C:\ProgramData\ReShade\ReShade64.dll',
    [switch]$CoreOnly,
    [switch]$Remove
)
$ErrorActionPreference = 'Stop'
if (!(Test-Path (Join-Path $Game 'DOOMx64.exe'))) { throw "DOOMx64.exe not found in $Game" }
$build = Join-Path $PSScriptRoot '..\build\dev'
# Set-Content on the sshfs drive creates an empty file and then fails; copying works.
function Copy-Text([string]$Text, [string]$To) {
    $temp = New-TemporaryFile
    try { [IO.File]::WriteAllText($temp, $Text); Copy-Item $temp $To -Force } finally { Remove-Item $temp }
}
if (!$CoreOnly -and (Get-Process DOOMx64, DOOMx64vk -ErrorAction SilentlyContinue)) { throw 'Close the game first, or use -CoreOnly.' }

$opengl = Join-Path $Game 'opengl32.dll'
if ((Test-Path $opengl) -and (Get-Item $opengl).VersionInfo.ProductName -ne 'ReShade') { throw 'opengl32.dll in the game folder is not ReShade; not touching it.' }

if ($Remove) {
    'opengl32.dll', 'doomdlss.addon64', 'doomdlss_core.dll', 'doomdlss_layer.json', 'DOOM Vulkan DLSS.bat', 'steam_appid.txt' |
        ForEach-Object { Join-Path $Game $_ } | Where-Object { Test-Path $_ } | Remove-Item
    return
}
if (!$CoreOnly) {
    Copy-Item $ReShade $opengl -Force
    Copy-Item (Join-Path $build 'doomdlss.addon64') $Game -Force
    # Development builds before 0.1.0 needed these for Vulkan.
    'doomdlss_layer.json', 'DOOM Vulkan DLSS.bat' | ForEach-Object { Join-Path $Game $_ } | Where-Object { Test-Path $_ } | Remove-Item
    # The game is not in a Steam library of this PC; without this Steam would offer to install it.
    Copy-Text '379720' (Join-Path $Game 'steam_appid.txt')
    $ini = Join-Path $Game 'ReShade.ini'
    # No effect or texture folders: the game folder is on a network drive.
    if (!(Test-Path $ini)) { Copy-Text "[GENERAL]`r`nEffectSearchPaths=`r`nTextureSearchPaths=`r`n[OVERLAY]`r`nTutorialProgress=4`r`n" $ini }
}
Copy-Item (Join-Path $build 'doomdlss_core.dll') $Game -Force
