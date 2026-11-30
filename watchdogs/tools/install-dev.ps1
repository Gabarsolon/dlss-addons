param(
    [Parameter(Mandatory=$true)][string]$GameBin,
    [switch]$CoreOnly
)
$ErrorActionPreference = 'Stop'
$projectDir = Split-Path $PSScriptRoot -Parent
$gamePath = (Resolve-Path -LiteralPath $GameBin).Path
if (-not (Test-Path -LiteralPath (Join-Path $gamePath 'Watch_Dogs.exe'))) {
    throw 'GameBin must be the Watch Dogs bin folder containing Watch_Dogs.exe.'
}
$buildDir = Join-Path $projectDir 'build\dev'
$coreFile = Join-Path $buildDir 'wddlss_core.dll'
$loaderFile = Join-Path $buildDir 'wddlss.addon64'
if (-not (Test-Path -LiteralPath $coreFile)) { throw 'Run build_dev.bat first.' }
$recordPath = Join-Path $gamePath 'wddlss-development.json'
$loaderTarget = Join-Path $gamePath 'wddlss.addon64'
$coreTarget = Join-Path $gamePath 'wddlss_core.dll'
$loaderSourceHash = (Get-FileHash (Join-Path $projectDir 'src\dev_loader.cpp')).Hash
$apiSourceHash = (Get-FileHash (Join-Path $projectDir 'src\dev_api.h')).Hash
if ($CoreOnly) {
    if (-not (Test-Path -LiteralPath $recordPath)) { throw 'Install the development loader with the game closed first.' }
    $record = Get-Content -LiteralPath $recordPath -Raw | ConvertFrom-Json
    if ($record.loaderSourceHash -ne $loaderSourceHash -or $record.apiSourceHash -ne $apiSourceHash) {
        throw 'The loader or its ABI changed. Close the game and do a full development install.'
    }
    if ((Get-FileHash -LiteralPath $loaderTarget).Hash -ne $record.loaderHash) {
        throw 'The installed add-on differs from the recorded development loader.'
    }
} else {
    if (Get-Process -Name Watch_Dogs -ErrorAction SilentlyContinue) {
        throw 'Close Watch Dogs for the initial loader install. Later updates use -CoreOnly.'
    }
    if (-not (Test-Path -LiteralPath $loaderFile)) { throw 'Run the full build_dev.bat first.' }
}
$backupDir = Join-Path $gamePath ('_wddlss_dev_backups\' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $backupDir | Out-Null
foreach ($name in @('wddlss_core.dll', 'wddlss-development.json')) {
    $previous = Join-Path $gamePath $name
    if (Test-Path -LiteralPath $previous) { Copy-Item -LiteralPath $previous -Destination $backupDir }
}
if (-not $CoreOnly) {
    foreach ($name in @('wddlss.addon64', 'ReShade.ini', 'wddlss.log')) {
        $previous = Join-Path $gamePath $name
        if (Test-Path -LiteralPath $previous) { Copy-Item -LiteralPath $previous -Destination $backupDir }
    }
}
# Publish a complete file at once; the running loader uses a different copy.
$stagedCore = Join-Path $gamePath 'wddlss_core.dll.next'
Copy-Item -LiteralPath $coreFile -Destination $stagedCore
Move-Item -LiteralPath $stagedCore -Destination $coreTarget -Force
if (-not $CoreOnly) {
    Copy-Item -LiteralPath $loaderFile -Destination $loaderTarget
    $record = [ordered]@{
        mode = 'development'
        abi = 1
        installedAt = (Get-Date).ToString('o')
        backup = $backupDir
        loaderHash = (Get-FileHash -LiteralPath $loaderTarget).Hash
        loaderSourceHash = $loaderSourceHash
        apiSourceHash = $apiSourceHash
    }
    $record | ConvertTo-Json | Set-Content -LiteralPath $recordPath -Encoding utf8
}
if ((Get-FileHash -LiteralPath $coreFile).Hash -ne (Get-FileHash -LiteralPath $coreTarget).Hash) {
    throw 'Installed core hash does not match the build.'
}
if ($CoreOnly) { 'Core updated; the running loader checks for it every 30 frames.' }
else { 'Development loader and core installed. Start Watch Dogs normally.' }
"Backup: $backupDir"
