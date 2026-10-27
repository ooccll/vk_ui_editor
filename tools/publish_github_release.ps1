param(
    [Parameter(Mandatory=$true)][string]$Version,
    [string]$NotesFile
)
$ErrorActionPreference = 'Stop'
$publishArgs = @((Join-Path $PSScriptRoot 'publish_github_release.py'), '--version', $Version)
if ($NotesFile) { $publishArgs += @('--notes-file', (Resolve-Path -LiteralPath $NotesFile).Path) }
& python @publishArgs
if ($LASTEXITCODE -ne 0) { throw "Release failed (exit $LASTEXITCODE). See output above." }
