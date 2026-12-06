[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Binary
)
$ErrorActionPreference = "Stop"
python.exe (Join-Path $PSScriptRoot "smoke_cli.py") $Binary
if ($LASTEXITCODE -ne 0) { throw "Formwright CLI smoke checks failed" }
