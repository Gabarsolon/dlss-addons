# The same renderer linked into one DLL, without the hot-reload callback gate.
param([string]$Game = 'C:\Program Files (x86)\Steam\steamapps\common\TheEvilWithin', [switch]$Diagnostic, [switch]$NativeDiagnostic)
$ErrorActionPreference = 'Stop'
if (Get-Process EvilWithin -ErrorAction SilentlyContinue) { throw 'Close the game first. The permanent loader cannot be replaced live.' }
if ($Diagnostic -and $NativeDiagnostic) { throw 'Choose either -Diagnostic or -NativeDiagnostic.' }
$buildFlavor = if ($NativeDiagnostic) { 'memory-native' } elseif ($Diagnostic) { 'memory-diagnostic' } else { 'standalone' }
Copy-Item -LiteralPath (Join-Path $PSScriptRoot "..\build\$buildFlavor\tewdlss.addon64") -Destination $Game -Force
