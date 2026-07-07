# tools/convert.ps1 - source video -> letterboxed JPEG frames + 16 kHz mono PCM
# -> FWMV (auto-trimmed to the flash budget) -> flash UF2.
param(
    [string]$In       = "assets/GiveYouUp.mp4",
    # NOT under C:/buildfiles/movieplayer: build.ps1 -Clean wipes that tree
    # and repeatedly destroyed converted movies (Stage 4 lesson).
    [string]$OutDir   = "C:/buildfiles/movie",
    [int]$Width       = 480,
    [int]$Height      = 270,
    [int]$Fps         = 15,
    [int]$Quality     = 10,       # ffmpeg mjpeg -q:v (2=best .. 31=worst); quality floor
    [string]$Start    = "0",      # -ss
    [string]$Duration = "",       # -t seconds; empty = whole source (packer trims to budget)
    [int]$AudioRate   = 16000,
    [int]$MaxBytes    = 15728640  # 15MB movie region (16MB flash minus 1MB program)
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path "$OutDir/frames" | Out-Null
Remove-Item -Force "$OutDir/frames/frame*.jpg" -ErrorAction SilentlyContinue

$durArgs = @()
if ($Duration -ne "") { $durArgs = @("-t", $Duration) }

$vf = "scale=${Width}:${Height}:force_original_aspect_ratio=decrease," +
      "pad=${Width}:${Height}:(ow-iw)/2:(oh-ih)/2,fps=${Fps}"
ffmpeg -y -ss $Start @durArgs -i $In -vf $vf -q:v $Quality `
    "$OutDir/frames/frame%05d.jpg"
if ($LASTEXITCODE -ne 0) { throw "ffmpeg video failed (exit $LASTEXITCODE)" }

ffmpeg -y -ss $Start @durArgs -i $In -vn -ac 1 -ar $AudioRate -f s16le `
    "$OutDir/audio.pcm"
if ($LASTEXITCODE -ne 0) { throw "ffmpeg audio failed (exit $LASTEXITCODE)" }

python -m tools.pack_fwmv --frames-dir "$OutDir/frames" --out "$OutDir/clip.fwmv" `
    --width $Width --height $Height --fps-num $Fps --fps-den 1 --codec 1 `
    --audio "$OutDir/audio.pcm" --audio-rate $AudioRate --max-bytes $MaxBytes
if ($LASTEXITCODE -ne 0) { throw "pack_fwmv failed (exit $LASTEXITCODE)" }

$bytes = (Get-Item "$OutDir/clip.fwmv").Length
Write-Host "clip.fwmv = $bytes bytes (budget $MaxBytes)"
if ($MaxBytes -gt 0 -and $bytes -gt $MaxBytes) { throw "FWMV exceeds movie region - packer budget bug?" }

if ($MaxBytes -gt 0) {
    python -m tools.make_flash_uf2 --in "$OutDir/clip.fwmv" --out "$OutDir/clip_flash.uf2"
}
Write-Host "Wrote $OutDir/clip.fwmv (flash with tools/flash_movie.ps1; UF2 kept for BOOTSEL use)."
