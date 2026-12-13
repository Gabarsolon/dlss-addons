param(
    [string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\TheEvilWithin2',
    [switch]$CoreOnly,
    [string]$ReShadeDll
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath (Join-Path $Game 'TEW2.exe'))) { throw 'Choose the folder containing TEW2.exe.' }
$build = Join-Path $PSScriptRoot '..\build\dev'
if (-not $CoreOnly) {
    if (Get-Process TEW2 -ErrorAction SilentlyContinue) { throw 'Close the game before replacing the permanent loader.' }
    if ($ReShadeDll) {
        $destination = Join-Path $Game 'dxgi.dll'
        if (Test-Path -LiteralPath $destination) { throw 'ReShade already exists; preserve the installed copy and omit -ReShadeDll.' }
        if (-not (Test-Path -LiteralPath $ReShadeDll)) { throw 'ReShade DLL source not found.' }
        Copy-Item -LiteralPath $ReShadeDll -Destination $destination
    }
    Copy-Item -LiteralPath (Join-Path $build 'tew2dlss.addon64') -Destination $Game -Force
}
Copy-Item -LiteralPath (Join-Path $build 'tew2dlss_core.dll') -Destination $Game -Force
foreach ($name in $(if ($CoreOnly) { @('tew2dlss_core.dll') } else { @('tew2dlss.addon64','tew2dlss_core.dll') })) {
    if ((Get-FileHash -LiteralPath (Join-Path $build $name)).Hash -ne (Get-FileHash -LiteralPath (Join-Path $Game $name)).Hash) {
        throw "Installed file hash mismatch: $name"
    }
}
Write-Output 'Development capture files installed and verified. Game settings preserved.'
