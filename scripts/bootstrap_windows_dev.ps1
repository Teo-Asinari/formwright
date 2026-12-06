[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

function Test-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = [Security.Principal.WindowsPrincipal]::new($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

if (-not (Test-Administrator)) {
    $arguments = @(
        "-NoProfile"
        "-ExecutionPolicy", "Bypass"
        "-File", ('"{0}"' -f $PSCommandPath)
    )
    $process = Start-Process powershell.exe -Verb RunAs -ArgumentList $arguments -Wait -PassThru
    exit $process.ExitCode
}

function Install-WingetPackage {
    param(
        [Parameter(Mandatory = $true)][string]$Id,
        [string]$Override = ""
    )

    $arguments = @(
        "install", "--exact", "--id", $Id,
        "--accept-package-agreements", "--accept-source-agreements",
        "--disable-interactivity"
    )
    if ($Override) {
        $arguments += @("--override", $Override)
    }
    & winget.exe @arguments
    if ($LASTEXITCODE -ne 0) {
        throw "winget failed to install $Id (exit $LASTEXITCODE)"
    }
}

$programFilesX86 = [Environment]::GetFolderPath("ProgramFilesX86")
$vswhere = Join-Path $programFilesX86 "Microsoft Visual Studio\Installer\vswhere.exe"
$visualStudioPath = $null
if (Test-Path $vswhere) {
    $visualStudioPath = & $vswhere -latest `
        -products Microsoft.VisualStudio.Product.Community `
        -property installationPath
}

if ($visualStudioPath) {
    Write-Host "Adding the C++ desktop workload to Visual Studio at $visualStudioPath..."
    $setup = Join-Path $programFilesX86 "Microsoft Visual Studio\Installer\setup.exe"
    & $setup modify --installPath $visualStudioPath `
        --add Microsoft.VisualStudio.Workload.NativeDesktop `
        --includeRecommended --passive --norestart
    if ($LASTEXITCODE -notin @(0, 3010)) {
        throw "Visual Studio Installer failed (exit $LASTEXITCODE)"
    }
} else {
    Write-Host "Installing Visual Studio and the C++ desktop workload..."
    Install-WingetPackage -Id "Microsoft.VisualStudio.2022.Community" -Override "--wait --passive --norestart --add Microsoft.VisualStudio.Workload.NativeDesktop --includeRecommended"
}

if (-not (Get-Command git.exe -ErrorAction SilentlyContinue)) {
    Write-Host "Installing Git..."
    Install-WingetPackage -Id "Git.Git"
}

Write-Host "Installing Python..."
Install-WingetPackage -Id "Python.Python.3.12"

$vcpkgRoot = "C:\src\vcpkg"
if (-not (Test-Path "$vcpkgRoot\.git")) {
    New-Item -ItemType Directory -Force -Path (Split-Path $vcpkgRoot) | Out-Null
    & git.exe clone https://github.com/microsoft/vcpkg.git $vcpkgRoot
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to clone vcpkg (exit $LASTEXITCODE)"
    }
} else {
    Write-Host "Using existing vcpkg checkout at $vcpkgRoot"
}

Write-Host "Bootstrapping vcpkg..."
& "$vcpkgRoot\bootstrap-vcpkg.bat" -disableMetrics
if ($LASTEXITCODE -ne 0) {
    throw "Failed to bootstrap vcpkg (exit $LASTEXITCODE)"
}

[Environment]::SetEnvironmentVariable("VCPKG_ROOT", $vcpkgRoot, "User")
$env:VCPKG_ROOT = $vcpkgRoot

Write-Host ""
Write-Host "Windows C++ development prerequisites are installed."
Write-Host "VCPKG_ROOT=$vcpkgRoot"
Write-Host "Open a new x64 Native Tools Command Prompt before building."
