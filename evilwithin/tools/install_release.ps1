# Install only the release binary, preserving the user's settings and dependencies.
param([string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\TheEvilWithin')
$ErrorActionPreference = 'Stop'
if (Get-Process EvilWithin -ErrorAction SilentlyContinue) {
    throw 'Close the game first. The permanent loader cannot be replaced live.'
}
if (-not (Test-Path -LiteralPath (Join-Path $Game 'EvilWithin.exe'))) {
    throw 'Choose the folder containing EvilWithin.exe.'
}
$source = Join-Path $PSScriptRoot '..\build\release\tewdlss.addon64'
$destination = Join-Path $Game 'tewdlss.addon64'
Copy-Item -LiteralPath $source -Destination $destination -Force
if ((Get-FileHash -LiteralPath $source).Hash -ne (Get-FileHash -LiteralPath $destination).Hash) {
    throw 'Installed binary hash mismatch.'
}
Write-Output 'Release binary installed and verified. Existing settings preserved.'
