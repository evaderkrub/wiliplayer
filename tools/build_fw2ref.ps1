# tools/build_fw2ref.ps1 — build the vendored known-good display test (experiments/fw2ref)
# with the Pico VS Code extension's toolchain. No global env changes.
#
# Usage:
#   powershell -File tools/build_fw2ref.ps1            # incremental build
#   powershell -File tools/build_fw2ref.ps1 -Clean     # wipe build dir first
param(
    [string]$BuildDir = "C:/buildfiles/fw2ref",
    [switch]$Clean
)
$ErrorActionPreference = 'Stop'

# --- Locate the extension-installed toolchain (versions discovered 2026-06) ---
$PicoRoot    = "$env:USERPROFILE/.pico-sdk"
$SdkPath     = "$PicoRoot/sdk/2.2.0"
$Toolchain   = "$PicoRoot/toolchain/14_2_Rel1"
$NinjaDir    = "$PicoRoot/ninja/v1.12.1"
$CMakeBin    = "$PicoRoot/cmake/v3.31.5/bin"
$PicotoolDir = "$PicoRoot/picotool/2.2.0-a4/picotool"

foreach ($p in @($SdkPath, $Toolchain, $NinjaDir, $CMakeBin, $PicotoolDir)) {
    if (-not (Test-Path $p)) { throw "Missing Pico tool path: $p (check .pico-sdk versions)" }
}

$RepoRoot = Split-Path -Parent $PSScriptRoot
$SrcDir   = "$RepoRoot/experiments/fw2ref/testprojects/display"

$env:Path = "$CMakeBin;$NinjaDir;$Toolchain/bin;$PicotoolDir;$env:Path"
$env:PICO_SDK_PATH = $SdkPath
$env:PICO_TOOLCHAIN_PATH = $Toolchain

if ($Clean -and (Test-Path $BuildDir)) { Remove-Item -Recurse -Force $BuildDir }

cmake -G Ninja -B $BuildDir -S $SrcDir `
    -DCMAKE_BUILD_TYPE=Release `
    -DPICO_SDK_PATH="$SdkPath" `
    -DPICO_TOOLCHAIN_PATH="$Toolchain" `
    -DPICO_PLATFORM=rp2350 `
    -DPICO_BOARD=pico2 `
    -Dpicotool_DIR="$PicotoolDir"
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($LASTEXITCODE)" }

cmake --build $BuildDir
if ($LASTEXITCODE -ne 0) { throw "cmake build failed ($LASTEXITCODE)" }

Write-Host "Build OK -> $BuildDir/display.elf"
