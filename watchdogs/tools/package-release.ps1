param(
    [ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version = '1.2.4',
    [string]$RenoDxBinary
)
$ErrorActionPreference = 'Stop'
$gameDir = Split-Path $PSScriptRoot -Parent
$repoDir = Split-Path $gameDir -Parent
$binary = Join-Path $gameDir 'build\wddlss.addon64'
if (-not (Test-Path -LiteralPath $binary)) { throw 'Run build.bat first.' }
if ([Diagnostics.FileVersionInfo]::GetVersionInfo($binary).FileVersion -ne "$Version.0") {
    throw 'The built add-on version does not match the requested package.'
}
$contents = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($binary))
foreach ($marker in @('wd_get_core_api', 'Development loader;', 'wddlss-sequence-capture')) {
    if ($contents.Contains($marker)) { throw "Development code found in release binary: $marker" }
}
$outDir = Join-Path $gameDir "build\release\$Version"
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

function Write-Package([string]$Destination, [Collections.IDictionary]$Files) {
    foreach ($source in $Files.Values) {
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Missing package input: $source" }
    }
    $stream = [IO.File]::Open($Destination, [IO.FileMode]::Create)
    $archive = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($entry in $Files.Keys) {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $Files[$entry], $entry,
                [IO.Compression.CompressionLevel]::Optimal) | Out-Null
        }
    } finally {
        $archive.Dispose()
        $stream.Dispose()
    }
}

$main = [ordered]@{
    'wddlss.addon64' = $binary
    'INSTALL.txt' = Join-Path $gameDir 'INSTALL.txt'
    'README.md' = Join-Path $gameDir 'README.md'
    'CHANGELOG.md' = Join-Path $gameDir 'CHANGELOG.md'
    'LICENSE' = Join-Path $repoDir 'LICENSE'
    'tools/prepare-headlight-shadows.py' = Join-Path $PSScriptRoot 'prepare-headlight-shadows.py'
}
$mainZip = Join-Path $outDir "WatchDogsDLSS-$Version.zip"
Write-Package $mainZip $main
$standalone = Join-Path $outDir 'wddlss.addon64'
Copy-Item -LiteralPath $binary -Destination $standalone
$artifacts = @($mainZip, $standalone)
if ($RenoDxBinary) {
    $compatDir = Join-Path $gameDir 'renodx-compat'
    $compat = [ordered]@{
        'renodx-watchdogs.addon64' = (Resolve-Path -LiteralPath $RenoDxBinary).Path
        'README.md' = Join-Path $compatDir 'README.md'
        'LICENSE' = Join-Path $compatDir 'LICENSE'
        'source/windy-city-ii.patch' = Join-Path $compatDir 'windy-city-ii.patch'
    }
    $compatZip = Join-Path $outDir "RenoDX-WindyCityII-$Version.zip"
    Write-Package $compatZip $compat
    $artifacts += $compatZip
}
& python (Join-Path $PSScriptRoot 'check-release-imports.py') @artifacts
if ($LASTEXITCODE -ne 0) { throw 'Release dependency check failed.' }
$checksums = foreach ($file in $artifacts) {
    '{0} *{1}' -f (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant(), (Split-Path $file -Leaf)
}
$checksums | Set-Content -LiteralPath (Join-Path $outDir 'SHA256SUMS.txt') -Encoding ascii
$artifacts | ForEach-Object { Get-Item -LiteralPath $_ | Select-Object Name, Length, FullName }
"Checksums: $(Join-Path $outDir 'SHA256SUMS.txt')"
