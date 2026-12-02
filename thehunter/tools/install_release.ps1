param([Parameter(Mandatory=$true)][string]$GameDir)
$ErrorActionPreference = 'Stop'
if (Get-Process -Name 'theHunterCotW_F' -ErrorAction SilentlyContinue) { throw 'Exit the game before replacing the loader.' }
$gamePath = (Resolve-Path -LiteralPath $GameDir).Path
if (-not (Test-Path -LiteralPath (Join-Path $gamePath 'theHunterCotW_F.exe'))) { throw 'Unexpected target directory.' }
$projectPath = Split-Path -Parent $PSScriptRoot
$binary = Join-Path $projectPath 'build/release/1.0.0/hunterdlss.addon64'
if ([Diagnostics.FileVersionInfo]::GetVersionInfo($binary).FileVersion -ne '1.0.0.0') { throw 'Unexpected release version.' }
$backup = Join-Path $projectPath ('build/release-install-backup-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Path $backup | Out-Null
foreach ($name in @('hunterdlss.addon64','hunterdlss_core.dll','hunterdlss.ini')) {
    $current = Join-Path $gamePath $name
    if (Test-Path -LiteralPath $current) { Copy-Item -LiteralPath $current -Destination (Join-Path $backup $name) }
}
$staged = Join-Path $gamePath 'hunterdlss.addon64.pending'
Copy-Item -LiteralPath $binary -Destination $staged
Move-Item -LiteralPath $staged -Destination (Join-Path $gamePath 'hunterdlss.addon64') -Force
$oldCore = Join-Path $gamePath 'hunterdlss_core.dll'
if (Test-Path -LiteralPath $oldCore) {
    if ((Get-FileHash -LiteralPath $oldCore).Hash -ne (Get-FileHash -LiteralPath (Join-Path $backup 'hunterdlss_core.dll')).Hash) { throw 'Development core backup verification failed.' }
    Remove-Item -LiteralPath $oldCore
}
if ((Get-FileHash -LiteralPath $binary).Hash -ne (Get-FileHash -LiteralPath (Join-Path $gamePath 'hunterdlss.addon64')).Hash) { throw 'Installed release hash mismatch.' }
Write-Output "Single-file release installed. Backups: $backup"
