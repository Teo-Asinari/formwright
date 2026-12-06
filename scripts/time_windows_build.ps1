[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",

    # The files each edit scenario touches, relative to the repository root.
    [string]$LibrarySource = "src\surface_mesh.cpp",
    [string]$ViewportSource = "src\viewport_ui.cpp",
    [string]$Header = "include\dcc\surface_sculpt.hpp",

    # Also write the results as a Markdown table to this file.
    [string]$Report
)

# Times build_windows_native.ps1 -- build and tests -- in the situations an edit
# loop actually meets: from nothing, with nothing changed, and after a one-line
# change to a library source, a viewport source and a header.
#
# An edit is a comment line appended to the file. The file is then put back
# byte for byte and given its old timestamp, so the next scenario starts from a
# stage that is already up to date. If the timestamp does not take, an untimed
# build settles the stage first, so no scenario pays for the one before it.

$ErrorActionPreference = "Stop"
$sourceRoot = Split-Path $PSScriptRoot -Parent
$buildScript = Join-Path $PSScriptRoot "build_windows_native.ps1"
$logRoot = Join-Path $env:LOCALAPPDATA "Formwright\build-timing"
New-Item -ItemType Directory -Force -Path $logRoot | Out-Null
$results = [System.Collections.Generic.List[object]]::new()

function Invoke-Build([string]$Name, [string[]]$Extra) {
    $log = Join-Path $logRoot "$Name.log"
    $timer = [Diagnostics.Stopwatch]::StartNew()
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $buildScript `
        -Configuration $Configuration -SkipStartMenu @Extra *> $log
    $seconds = $timer.Elapsed.TotalSeconds
    if ($LASTEXITCODE -ne 0) {
        Get-Content $log -Tail 40 | Write-Host
        throw "$Name failed (exit $LASTEXITCODE); log: $log"
    }
    $phases = (Select-String -Path $log -Pattern "^Build timing: .*\((.*)\)$" |
        Select-Object -Last 1).Matches.Groups[1].Value
    return [pscustomobject]@{ Seconds = $seconds; Phases = $phases }
}

function Measure-Scenario([string]$Label, [string]$Name, [string[]]$Extra) {
    Write-Host "== $Label"
    $run = Invoke-Build $Name $Extra
    Write-Host ("   {0:N1} s  ({1})" -f $run.Seconds, $run.Phases)
    $results.Add([pscustomobject]@{ Scenario = $Label; Seconds = $run.Seconds; Phases = $run.Phases })
}

function Measure-Edit([string]$Label, [string]$Name, [string]$RelativePath) {
    $path = Join-Path $sourceRoot $RelativePath
    $bytes = [System.IO.File]::ReadAllBytes($path)
    $stamp = (Get-Item $path).LastWriteTimeUtc
    try {
        Add-Content -Path $path -Value "// build timing probe $(Get-Date -Format o)"
        Measure-Scenario $Label $Name @()
    }
    finally {
        [System.IO.File]::WriteAllBytes($path, $bytes)
        (Get-Item $path).LastWriteTimeUtc = $stamp
    }
    if ((Get-Item $path).LastWriteTimeUtc -ne $stamp) {
        Write-Host "   (timestamp not restored; settling the stage untimed)"
        Invoke-Build "$Name-settle" @() | Out-Null
    }
}

Measure-Scenario "Clean build" "clean" @("-Clean")
Measure-Scenario "Rerun, nothing changed" "nochange" @()
Measure-Edit "One line in a library source ($LibrarySource)" "library" $LibrarySource
Measure-Edit "One line in a viewport source ($ViewportSource)" "viewport" $ViewportSource
Measure-Edit "One line in a header ($Header)" "header" $Header

Write-Host ""
$results | Format-Table -AutoSize Scenario, @{ Label = "Seconds"; Expression = { "{0:N1}" -f $_.Seconds } }, Phases |
    Out-String | Write-Host

if ($Report) {
    $lines = @("| scenario | seconds | phases |", "| --- | --- | --- |")
    foreach ($r in $results) {
        $lines += "| {0} | {1:N1} | {2} |" -f $r.Scenario, $r.Seconds, $r.Phases
    }
    Set-Content -Path $Report -Value $lines
    Write-Host "Report written to $Report"
}
