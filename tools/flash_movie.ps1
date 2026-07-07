# tools/flash_movie.ps1 — program the FWMV movie blob into flash at 0x10100000
# (1MB reserved for the firmware at 0x10000000) over the debug probe via OpenOCD.
#
# Usage: powershell -File tools/flash_movie.ps1 [-Fwmv path]
param(
    [string]$Fwmv      = "C:/buildfiles/movie/clip.fwmv",
    [string]$Offset    = "0x10100000",
    [int]$AdapterKHz   = 5000
)
$ErrorActionPreference = 'Stop'

$PicoRoot   = "$env:USERPROFILE/.pico-sdk"
$OpenOcd    = "$PicoRoot/openocd/0.12.0+dev/openocd.exe"
$OcdScripts = "$PicoRoot/openocd/0.12.0+dev/scripts"
foreach ($p in @($OpenOcd, $OcdScripts)) { if (-not (Test-Path $p)) { throw "Missing: $p" } }
if (-not (Test-Path $Fwmv)) { throw "FWMV not found: $Fwmv (run tools/convert.ps1 first)" }

$fwd = $Fwmv -replace '\\','/'
& $OpenOcd -s $OcdScripts `
    -f "interface/cmsis-dap.cfg" `
    -c "adapter speed $AdapterKHz" `
    -f "target/rp2350.cfg" `
    -c "program {$fwd} $Offset verify reset exit"
if ($LASTEXITCODE -ne 0) { throw "openocd movie program failed ($LASTEXITCODE)" }
Write-Host "Movie flashed at $Offset -> $Fwmv"
