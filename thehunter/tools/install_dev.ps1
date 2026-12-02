param(
    [Parameter(Mandatory=$true)][string]$GameDir,
    [switch]$CoreOnly,
    [string]$ReShadeSetup,
    [string]$DlssDll
)
$ErrorActionPreference = 'Stop'
$gamePath = (Resolve-Path -LiteralPath $GameDir).Path
$projectPath = Split-Path -Parent $PSScriptRoot
$buildPath = Join-Path $projectPath 'build/dev'
if (-not (Test-Path -LiteralPath (Join-Path $gamePath 'theHunterCotW_F.exe'))) {
    throw 'The target is not the expected theHunter game directory.'
}
if (-not $CoreOnly -and (Get-Process -Name 'theHunterCotW_F' -ErrorAction SilentlyContinue)) {
    throw 'Exit the game before installing the loader. Rendering-core updates use -CoreOnly.'
}
$backupPath = Join-Path $projectPath ('build/install-backup-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Path $backupPath -Force | Out-Null
function Install-File([string]$Source, [string]$Name) {
    $target = Join-Path $gamePath $Name
    if (Test-Path -LiteralPath $target) { Copy-Item -LiteralPath $target -Destination (Join-Path $backupPath $Name) }
    $staged = Join-Path $gamePath ($Name + '.pending')
    Copy-Item -LiteralPath $Source -Destination $staged
    Move-Item -LiteralPath $staged -Destination $target -Force
}
if (-not $CoreOnly) {
    if ($ReShadeSetup) {
        $extracted = Join-Path $backupPath 'ReShade64.dll'
        python (Join-Path $PSScriptRoot 'extract_reshade.py') $ReShadeSetup $extracted
        if ($LASTEXITCODE -ne 0) { throw 'Could not extract the x64 ReShade runtime.' }
        Install-File $extracted 'dxgi.dll'
    }
    if ($DlssDll) { Install-File $DlssDll 'nvngx_dlss.dll' }
    Install-File (Join-Path $buildPath 'hunterdlss.addon64') 'hunterdlss.addon64'
    $config = Join-Path $gamePath 'ReShade.ini'
    if (-not (Test-Path -LiteralPath $config)) {
        "[OVERLAY]`r`nTutorialProgress=4`r`n`r`n[INPUT]`r`nKeyOverlay=36,0,0,0`r`n" | Set-Content -LiteralPath $config -Encoding ascii
    }
}
Install-File (Join-Path $buildPath 'hunterdlss_core.dll') 'hunterdlss_core.dll'
Write-Output "Installed to $gamePath"
Write-Output "Replaced-file backups: $backupPath"
Get-FileHash -LiteralPath (Join-Path $gamePath 'hunterdlss_core.dll') -Algorithm SHA256
