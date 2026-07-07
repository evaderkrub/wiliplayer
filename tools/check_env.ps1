# tools/check_env.ps1 - verifies prerequisites for building the movie player.
$ErrorActionPreference = 'Stop'
$ok = $true

function Need($name, $test, $hint) {
    if (& $test) { Write-Host "[ok]  $name" }
    else { Write-Host "[MISSING] $name -> $hint"; $script:ok = $false }
}

Need "PICO_SDK_PATH set + exists" { $env:PICO_SDK_PATH -and (Test-Path $env:PICO_SDK_PATH) } `
    "Set `$env:PICO_SDK_PATH to your pico-sdk checkout (must support RP2350)."
Need "arm-none-eabi-gcc" { (Get-Command arm-none-eabi-gcc -ErrorAction SilentlyContinue) } `
    "Install the Arm GNU toolchain and add to PATH."
Need "cmake" { (Get-Command cmake -ErrorAction SilentlyContinue) } "Install CMake."
Need "ninja" { (Get-Command ninja -ErrorAction SilentlyContinue) } "Install Ninja."
Need "picotool" { (Get-Command picotool -ErrorAction SilentlyContinue) } "Build/install picotool."
Need "ffmpeg" { (Get-Command ffmpeg -ErrorAction SilentlyContinue) } "Install ffmpeg."
Need "python" { (Get-Command python -ErrorAction SilentlyContinue) } "Install Python 3."

if (-not $ok) { throw "Environment incomplete -- fix the [MISSING] items above." }
Write-Host "All prerequisites present."
