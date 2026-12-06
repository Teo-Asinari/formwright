[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",

    # Leave the Start-menu launcher on whatever build it already has. Off by
    # default: a build nobody can launch from the Start menu is the state this
    # script used to leave behind, and it was never the intended one.
    [switch]$SkipStartMenu,

    # Throw the staging folder away and build from nothing: configure, every
    # object, every test.
    [switch]$Clean,

    # Keep ordinary validation builds from modifying the tracked release
    # directory. Pass this explicitly for a release staging run.
    [switch]$StageArtifacts,

    # Leave out the perf-labelled frame-budget tests. They time sculpt dabs
    # against a frame budget, and a laptop still hot from the build can miss
    # it by a millisecond or two without anything being wrong.
    [switch]$SkipPerf,

    # Two installed builds: "stable", a pinned commit that is known to work,
    # and "experimental", whatever main is now. Each has its own staging
    # folder and its own launcher folder, so building one never disturbs the
    # other. Stable builds from -Source (a worktree of the stable tag) and
    # never touches dist\windows-release.
    [ValidateSet("experimental", "stable")]
    [string]$Channel = "experimental",
    [string]$Source = "",

    # Shown in the window title and status bar; experimental builds pass
    # "EXPERIMENTAL <commit>". Stable builds are always unlabelled.
    [string]$Label = "EXPERIMENTAL",

    # Cores the compile and the tests may use; 0 means all of them. A full
    # build on every core makes the machine unusable for minutes, so pass a
    # few (-Jobs 4) when building while someone is working.
    [ValidateRange(0, 256)]
    [int]$Jobs = 0
)
if ($Channel -eq "stable") {
    if (-not $Source) { throw "-Channel stable needs -Source (a worktree of the stable tag)" }
    $Label = ""
}

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$total = [Diagnostics.Stopwatch]::StartNew()
$phases = [ordered]@{}

$programFilesX86 = [Environment]::GetFolderPath("ProgramFilesX86")
$vswhere = Join-Path $programFilesX86 "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "Visual Studio Installer was not found."
}

$visualStudio = & $vswhere -latest `
    -products Microsoft.VisualStudio.Product.Community `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath
if (-not $visualStudio) {
    throw "Visual Studio Community with the MSVC x64 toolchain was not found."
}

$vcpkgRoot = [Environment]::GetEnvironmentVariable("VCPKG_ROOT", "User")
if (-not $vcpkgRoot) {
    $vcpkgRoot = $env:VCPKG_ROOT
}
if (-not (Test-Path (Join-Path $vcpkgRoot "vcpkg.exe"))) {
    throw "VCPKG_ROOT does not identify a bootstrapped vcpkg installation."
}

# Builds used to go to a new timestamped folder under %TEMP% every run, so
# every run compiled everything from nothing. Those folders are only ever
# leftovers now.
Get-ChildItem (Join-Path $env:LOCALAPPDATA "Temp") -Directory -Filter "agent-native-dcc-*" `
    -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue

# One staging folder, kept between runs. Robocopy copies only files whose size
# or time differ and gives each copy its source's time, so an unchanged file
# keeps its old time in the stage and Ninja leaves its object alone. /MIR also
# deletes files that were deleted from the source; the excluded build folder is
# never touched by it.
$sourceRoot = if ($Source) { $Source } else { Split-Path $PSScriptRoot -Parent }
# A build from some other tree (a branch worktree) that installs nothing gets
# a staging folder of its own. Sharing the experimental one would replace its
# sources: a fresh worktree's timestamps make every file look changed, so it
# would rebuild everything, and so would the next experimental build after it.
$stageName = if ($Channel -eq "stable") {
    "build-stage-stable"
} elseif ($Source -and -not $StageArtifacts) {
    "build-stage-" + ((Split-Path $Source -Leaf) -replace '[^A-Za-z0-9._-]', '_')
} else {
    "build-stage"
}
$stageRoot = Join-Path $env:LOCALAPPDATA "Formwright\$stageName"
if ($Clean -and (Test-Path $stageRoot)) {
    Remove-Item $stageRoot -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $stageRoot | Out-Null

$step = [Diagnostics.Stopwatch]::StartNew()
Write-Host "Mirroring sources to $stageRoot"
& robocopy.exe $sourceRoot $stageRoot /MIR /XD .git build "build-*" dist /XF *.user /NFL /NDL /NJH /NJS /NP
if ($LASTEXITCODE -gt 7) {
    throw "robocopy failed (exit $LASTEXITCODE)"
}
$phases["sync"] = $step.Elapsed.TotalSeconds

# The compiler environment, taken from vcvars64 once and applied here, so each
# step below runs -- and is timed -- on its own.
$step.Restart()
$vcvars = Join-Path $visualStudio "VC\Auxiliary\Build\vcvars64.bat"
$environment = & cmd.exe /d /s /c "`"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) {
    throw "vcvars64 failed (exit $LASTEXITCODE)"
}
foreach ($line in $environment) {
    $split = $line.IndexOf("=")
    if ($split -gt 0) {
        [Environment]::SetEnvironmentVariable($line.Substring(0, $split), $line.Substring($split + 1))
    }
}
$env:VCPKG_ROOT = $vcpkgRoot
$phases["environment"] = $step.Elapsed.TotalSeconds

function Invoke-Step([string]$Name, [string[]]$Arguments) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    & $Arguments[0] $Arguments[1..($Arguments.Length - 1)]
    if ($LASTEXITCODE -ne 0) {
        throw "$Name failed (exit $LASTEXITCODE)"
    }
    $script:phases[$Name] = $timer.Elapsed.TotalSeconds
}

$preset = if ($Configuration -eq "Release") { "windows-release" } else { "windows-dev" }
$buildRoot = Join-Path $stageRoot "build\$preset"

# Configure only when there is no build tree yet, or when something the build
# tree was generated from changed in a way Ninja cannot notice. Ninja reruns
# CMake by itself when a CMakeLists.txt changes; it does not watch the presets,
# the vcpkg manifest or which vcpkg is in use.
$configureInputs = @("CMakeLists.txt", "CMakePresets.json", "vcpkg.json") |
    ForEach-Object { (Get-FileHash (Join-Path $stageRoot $_) -Algorithm SHA256).Hash }
$configureStamp = (@($preset, $vcpkgRoot) + $configureInputs) -join "`n"
$stampPath = Join-Path $buildRoot "formwright-configure.stamp"
$configured = (Test-Path (Join-Path $buildRoot "CMakeCache.txt")) -and
    (Test-Path $stampPath) -and ((Get-Content $stampPath -Raw) -eq $configureStamp)

Push-Location $stageRoot
try {
    if (-not $configured) {
        Invoke-Step "configure" @("cmake", "--preset", $preset)
        Set-Content -Path $stampPath -Value $configureStamp -NoNewline
    }
    # The channel label is a cache variable; reconfigure only when it moved.
    $labelPath = Join-Path $buildRoot "formwright-label.stamp"
    if (-not (Test-Path $labelPath) -or (Get-Content $labelPath -Raw) -ne "[$Label]") {
        Invoke-Step "label" @("cmake", "-S", ".", "-B", $buildRoot, "-DFORMWRIGHT_BUILD_LABEL=$Label")
        Set-Content -Path $labelPath -Value "[$Label]" -NoNewline
    }
    $cores = if ($Jobs -gt 0) { $Jobs } else { [Environment]::ProcessorCount }
    Invoke-Step "build" @("cmake", "--build", "--preset", $preset, "--parallel", "$cores")
    # Tests run in parallel; the perf-labelled ones are RUN_SERIAL in
    # CMakeLists.txt, so ctest runs each of them with nothing beside it.
    $testArgs = @("ctest", "--preset", $preset, "--parallel", "$cores")
    if ($SkipPerf) { $testArgs += @("-LE", "perf") }
    # Skip the tests when nothing they run has changed since they last all
    # passed: every built program except the viewport (which only the label
    # may have touched), the test list, and the scripts and materials the
    # Python tests read. An install of an already-tested commit then costs a
    # relink, not a full test run.
    $fingerprintFiles = @(
        Get-ChildItem -Path $buildRoot -Recurse -File -Include *.exe, *.dll |
            Where-Object { $_.BaseName -ne "formwright_viewport" }
        Get-ChildItem -Path $buildRoot -Recurse -File -Filter CTestTestfile.cmake
        Get-ChildItem -Path (Join-Path $stageRoot "tests") -File -Filter *.py
        Get-ChildItem -Path (Join-Path $stageRoot "resources\materials") -Recurse -File
    ) | Sort-Object FullName
    $fingerprint = ($fingerprintFiles | ForEach-Object {
            $_.FullName + "=" + (Get-FileHash $_.FullName -Algorithm SHA256).Hash
        }) -join "`n"
    $fingerprint += "`nargs=" + ($testArgs -join " ")
    $testedPath = Join-Path $buildRoot "formwright-tested.stamp"
    if ((Test-Path $testedPath) -and ((Get-Content $testedPath -Raw) -eq $fingerprint)) {
        Write-Host "Tests skipped: nothing they run changed since they last passed"
    } else {
        if (Test-Path $testedPath) { Remove-Item $testedPath -Force }
        Invoke-Step "test" $testArgs
        Set-Content -Path $testedPath -Value $fingerprint -NoNewline
    }
}
finally {
    Pop-Location
}

# OpenImageDenoise is opened at run time from beside the executable (see
# src/path_trace_oidn.cpp), so it only has to land in the runtime folder.
# Intel's official release, pinned by the SHA-256 GitHub publishes for it,
# downloaded once and kept. Only the CPU device is taken: the GPU plugins are
# most of the archive and the renderer does not use them.
$step.Restart()
$oidnVersion = "2.5.1"
$oidnSha256 = "F11F91BC072A5E3A564515724CB72AB8FCFBC445C84A84C197FF9B16CC01396F"
$oidnName = "oidn-$oidnVersion.x64.windows"
$depsRoot = Join-Path $env:LOCALAPPDATA "Formwright\deps"
$oidnRoot = Join-Path $depsRoot $oidnName
if (-not (Test-Path (Join-Path $oidnRoot "bin\OpenImageDenoise.dll"))) {
    New-Item -ItemType Directory -Force -Path $depsRoot | Out-Null
    $zip = Join-Path $depsRoot "$oidnName.zip"
    $url = "https://github.com/RenderKit/oidn/releases/download/v$oidnVersion/$oidnName.zip"
    Write-Host "Downloading OpenImageDenoise $oidnVersion"
    Invoke-WebRequest -Uri $url -OutFile $zip
    $hash = (Get-FileHash $zip -Algorithm SHA256).Hash
    if ($hash -ne $oidnSha256) {
        Remove-Item $zip -Force
        throw "OpenImageDenoise archive hash $hash does not match $oidnSha256"
    }
    Expand-Archive -Path $zip -DestinationPath $depsRoot -Force
    Remove-Item $zip -Force
}
$runtimeRoot = Join-Path $buildRoot $Configuration
foreach ($dll in @("OpenImageDenoise.dll", "OpenImageDenoise_core.dll",
                   "OpenImageDenoise_device_cpu.dll", "tbb12.dll")) {
    Copy-Item (Join-Path $oidnRoot "bin\$dll") $runtimeRoot -Force
}
$phases["oidn"] = $step.Elapsed.TotalSeconds

# A viewport left open holds its exe and DLLs, and Windows will not overwrite a
# running image -- but it will rename one. The running copy moves aside to
# .old and keeps running; the next copy that finds the file free deletes it.
function Copy-Artifact([string]$Source, [string]$Directory) {
    $target = Join-Path $Directory (Split-Path $Source -Leaf)
    $aside = "$target.old"
    if (Test-Path $aside) {
        Remove-Item $aside -Force -ErrorAction SilentlyContinue
        # Another running instance may still hold the previous backup.
        # Keep it and give this running image its own name instead.
        if (Test-Path $aside) {
            $aside = "$target.old.$([Guid]::NewGuid().ToString('N').Substring(0, 8))"
        }
    }
    try {
        Copy-Item $Source $target -Force
    }
    catch [System.IO.IOException] {
        Move-Item $target $aside -Force
        Copy-Item $Source $target -Force
        Write-Host "  $target was in use; the running copy is now $aside"
    }
}

$outputRoot = Join-Path $sourceRoot "dist\windows-release"
if ($StageArtifacts -and $Channel -eq "stable") {
    Write-Host "Stable build: dist\windows-release left alone."
} elseif ($StageArtifacts) {
    New-Item -ItemType Directory -Force -Path $outputRoot | Out-Null
    Copy-Artifact (Join-Path $runtimeRoot "formwright_viewport.exe") $outputRoot
    $render = Join-Path $runtimeRoot "formwright_render.exe"
    if (Test-Path $render) { Copy-Artifact $render $outputRoot }
    $splash = Join-Path $sourceRoot "resources\formwright_splash.png"
    Copy-Artifact $splash $outputRoot
    Get-ChildItem $runtimeRoot -Filter "*.dll" | ForEach-Object { Copy-Artifact $_.FullName $outputRoot }
    Copy-Item (Join-Path $sourceRoot "third_party\earcut\LICENSE") (Join-Path $outputRoot "earcut-LICENSE.txt") -Force
    Write-Host "Native viewport artifacts copied to $outputRoot"
} else {
    Write-Host "Validation build complete; release artifacts were not staged."
}

# The Start-menu entry does not run the artifacts above. It runs
# %USERPROFILE%\Formwright\formwright-run.bat, which launches the copy staged in
# that folder's .\bin -- so without this step the shortcut goes on running the
# previous build. It is not merely stale: formwright-run.bat compares its staged
# binary against the source tree and, finding it older, starts a second full
# rebuild over the UNC path -- repeating the work this script has just done.
# Staging here is what makes the shortcut mean "the build I just ran".
if ($StageArtifacts -and -not $SkipStartMenu) {
    $launcherRoot = Join-Path $env:USERPROFILE "Formwright"
    $launcherBin = if ($Channel -eq "stable") { Join-Path $launcherRoot "stable\bin" } else { Join-Path $launcherRoot "bin" }
    $splash = Join-Path $sourceRoot "resources\formwright_splash.png"
    if (Test-Path $launcherRoot) {
        New-Item -ItemType Directory -Force -Path $launcherBin | Out-Null
        Copy-Artifact (Join-Path $runtimeRoot "formwright_viewport.exe") $launcherBin
        $render = Join-Path $runtimeRoot "formwright_render.exe"
        if (Test-Path $render) { Copy-Artifact $render $launcherBin }
        Copy-Artifact $splash $launcherBin
        Copy-Item (Join-Path $sourceRoot "third_party\earcut\LICENSE") (Join-Path $launcherBin "earcut-LICENSE.txt") -Force
        # The World editor's preset skies.
        $worlds = Join-Path $launcherBin "worlds"
        New-Item -ItemType Directory -Force -Path $worlds | Out-Null
        Copy-Item (Join-Path $sourceRoot "resources\worlds\*.json") $worlds -Force
        # The Debug configuration links the debug CRT and wants SDL2d.dll /
        # glew32d.dll; copying every DLL beside the exe covers both
        # configurations without the script having to know which is which.
        Get-ChildItem $runtimeRoot -Filter "*.dll" | ForEach-Object { Copy-Artifact $_.FullName $launcherBin }
        Write-Host "Start-menu launcher updated: $launcherBin ($Channel, $Configuration build)"
        # Build the RTX tracer's pipeline into its cache now, so the first
        # Path Traced view after an install does not wait on the driver's
        # compile (formwright_viewport --warm-rtx; seconds when nothing changed,
        # longer after a driver or tracer change). Below normal priority,
        # and a failure here never fails the install.
        try {
            $warm = Start-Process -FilePath (Join-Path $launcherBin "formwright_viewport.exe") `
                -ArgumentList "--warm-rtx" -WorkingDirectory $launcherBin -PassThru -WindowStyle Hidden
            try { $warm.PriorityClass = "BelowNormal" } catch {}
            if ($warm.WaitForExit(600000)) {
                $log = Join-Path $env:LOCALAPPDATA "Formwright\rtx_pipeline.log"
                Write-Host "RTX pipeline: $(Get-Content $log -ErrorAction SilentlyContinue)"
            } else {
                $warm.Kill()
                Write-Host "RTX pipeline: still compiling after 10 minutes; left to the first Path Traced view"
            }
        } catch {
            Write-Host "RTX pipeline: not warmed ($($_.Exception.Message))"
        }
    }
    else {
        Write-Warning "No Start-menu launcher at $launcherRoot; skipped updating it."
    }
}

$summary = ($phases.GetEnumerator() | ForEach-Object { "{0} {1:N1} s" -f $_.Key, $_.Value }) -join ", "
Write-Host ("Build timing: total {0:N1} s ({1})" -f $total.Elapsed.TotalSeconds, $summary)
