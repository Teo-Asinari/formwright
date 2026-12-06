# Times the viewport on this machine's own GPU: runs a formwright_viewport.exe
# with FORMWRIGHT_BENCH set (src/viewport.cpp) on a copy of a project, once per
# shading mode, and prints each run's still and orbiting frame times.
#
#   powershell -File scripts\bench_windows.ps1 -Exe <formwright_viewport.exe>
#       -Project <file.andcc> [-Shades 1,4] [-Label name] [-Shot] [-NoCull] [-NoVsync] [-NoSceneCache] [-Lookdev n] [-Render pass] [-Background] [-Camera] [-WorldEditor frame] [-Memory]
#
# The project is copied first, so the run can never write to the original.
# The window opens and closes by itself; each run takes 15-60 s.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Exe,
    [Parameter(Mandatory)][string]$Project,
    # Comma-separated: powershell -File passes "1,4" as one string.
    [string]$Shades = "1,4",
    [string]$Label = "bench",
    # A theme folder to use instead of the usual one (FORMWRIGHT_THEME_DIR).
    [string]$ThemeDir = "",
    # Also save each run's last still frame as <Label>-shade<N>.png.
    [switch]$Shot,
    # Draw Solid's back faces (FORMWRIGHT_NO_CULL), to A/B the culling.
    [switch]$NoCull,
    # Vsync off (FORMWRIGHT_BENCH_NOVSYNC): each frame's full-speed cost,
    # instead of the frames as they are seen.
    [switch]$NoVsync,
    # Draw every still frame afresh (FORMWRIGHT_NO_SCENE_CACHE).
    [switch]$NoSceneCache,
    # Open Lookdev on this element (its index in the Tab order) for the run.
    [int]$Lookdev = -1,
    # Open the F12 render view on this pass (0 combined .. 3 depth, 4 the
    # compositor's result).
    [int]$Render = -1,
    # Show the world behind the scene (FORMWRIGHT_BENCH_BACKGROUND).
    [switch]$Background,
    # Look through the scene camera (FORMWRIGHT_BENCH_CAMERA).
    [switch]$Camera,
    # Open the World editor (FORMWRIGHT_BENCH_WORLD_EDITOR).
    [int]$WorldEditor = -1,
    # Show the outliner's memory breakdown (FORMWRIGHT_BENCH_MEMORY).
    [switch]$Memory
)
$ErrorActionPreference = "Stop"
$root = Join-Path $env:LOCALAPPDATA "Formwright\bench"
New-Item -ItemType Directory -Force -Path $root | Out-Null
$copy = Join-Path $root ("project" + [IO.Path]::GetExtension($Project))
if (-not (Test-Path $copy) -or
    (Get-Item $copy).Length -ne (Get-Item $Project).Length) {
    Copy-Item $Project $copy -Force
}
$names = @("wireframe", "solid", "material", "rendered", "path traced")
foreach ($shade in ($Shades -split "," | ForEach-Object { [int]$_ })) {
    $out = Join-Path $root "$Label-shade$shade.txt"
    Remove-Item $out -ErrorAction SilentlyContinue
    $env:FORMWRIGHT_BENCH = $out
    $env:FORMWRIGHT_BENCH_SHADE = "$shade"
    if ($ThemeDir) { $env:FORMWRIGHT_THEME_DIR = $ThemeDir }
    if ($Shot) { $env:FORMWRIGHT_BENCH_SHOT = Join-Path $root "$Label-shade$shade.png" }
    if ($NoCull) { $env:FORMWRIGHT_NO_CULL = "1" }
    if ($NoVsync) { $env:FORMWRIGHT_BENCH_NOVSYNC = "1" }
    if ($NoSceneCache) { $env:FORMWRIGHT_NO_SCENE_CACHE = "1" }
    if ($Lookdev -ge 0) { $env:FORMWRIGHT_BENCH_LOOKDEV = "$Lookdev" }
    if ($Render -ge 0) { $env:FORMWRIGHT_BENCH_RENDER = "$Render" }
    if ($Background) { $env:FORMWRIGHT_BENCH_BACKGROUND = "1" }
    if ($Camera) { $env:FORMWRIGHT_BENCH_CAMERA = "1" }
    if ($WorldEditor -ge 0) { $env:FORMWRIGHT_BENCH_WORLD_EDITOR = "$WorldEditor" }
    if ($Memory) { $env:FORMWRIGHT_BENCH_MEMORY = "1" }
    $process = Start-Process -FilePath $Exe -ArgumentList "`"$copy`"" `
        -WorkingDirectory (Split-Path $Exe) -PassThru
    if (-not $process.WaitForExit(600000)) {
        $process.Kill()
        Write-Host "$Label $($names[$shade]): timed out"
        continue
    }
    if (Test-Path $out) {
        Get-Content $out -TotalCount 5 | Where-Object { $_ -notmatch "^[0-9.e+-]+$" } |
            ForEach-Object { Write-Host "$Label $($names[$shade]): $_" }
    } else {
        Write-Host "$Label $($names[$shade]): no result (exit $($process.ExitCode))"
    }
}
Remove-Item Env:FORMWRIGHT_BENCH, Env:FORMWRIGHT_BENCH_SHADE
if ($ThemeDir) { Remove-Item Env:FORMWRIGHT_THEME_DIR }
if ($Shot) { Remove-Item Env:FORMWRIGHT_BENCH_SHOT }
if ($NoCull) { Remove-Item Env:FORMWRIGHT_NO_CULL }
if ($NoVsync) { Remove-Item Env:FORMWRIGHT_BENCH_NOVSYNC }
if ($NoSceneCache) { Remove-Item Env:FORMWRIGHT_NO_SCENE_CACHE }
if ($Lookdev -ge 0) { Remove-Item Env:FORMWRIGHT_BENCH_LOOKDEV }
if ($Render -ge 0) { Remove-Item Env:FORMWRIGHT_BENCH_RENDER }
if ($Background) { Remove-Item Env:FORMWRIGHT_BENCH_BACKGROUND }
if ($Camera) { Remove-Item Env:FORMWRIGHT_BENCH_CAMERA }
if ($WorldEditor -ge 0) { Remove-Item Env:FORMWRIGHT_BENCH_WORLD_EDITOR }
if ($Memory) { Remove-Item Env:FORMWRIGHT_BENCH_MEMORY }
