# Making Video Files for the FreeWili Movie Player

This guide explains how to turn an ordinary video (MP4, MKV, MOV, etc.) into a
`.fwmv` file that the FreeWili movie player can play.

You do **not** need to understand the binary format to make a movie — the
`tools/convert.ps1` script does everything. The format reference at the end is
only here for the curious.

---

## What you need (one-time setup)

1. **ffmpeg** on your `PATH`.
   Check with `ffmpeg -version`. If it's missing, install it
   (e.g. `winget install Gyan.FFmpeg`) and reopen your terminal.

2. **Python 3** on your `PATH`.
   Check with `python --version`. No extra packages are required — the packer
   is pure-Python and lives in this repo under `tools/`.

3. **This repo.** Run all commands from the repo root
   (`C:\~prj\Dropbox\vibeProjects\movieplayer`) so the `tools/` Python modules
   resolve.

---

## The fastest path: convert one video

There are two ways to get a movie onto the player. Pick based on how you want
to deliver it:

| Delivery | When to use | Length limit |
|----------|-------------|--------------|
| **USB thumb drive** (recommended) | Normal use. Drop files on a drive, plug it in. | ~no practical limit — it streams |
| **Flashed into the device** | One built-in movie, no thumb drive needed | **15 MB** (gets auto-trimmed) |

### A. Thumb drive (recommended)

This produces a full-length `clip.fwmv` with no size trimming.

```powershell
# From the repo root
.\tools\convert.ps1 -In "C:\path\to\your\video.mp4" -MaxBytes 0
```

`-MaxBytes 0` means "don't trim to the flash budget" — use it for thumb-drive
movies so the whole video is kept.

The result lands at `C:/buildfiles/movie/clip.fwmv`. Then:

1. Format a USB thumb drive as **FAT/FAT32**.
2. Copy your `.fwmv` file(s) into the **root** of the drive.
3. Rename them however you like — they play in **alphabetical order**.
   (e.g. `01-intro.fwmv`, `02-main.fwmv`).
4. Plug the drive into the player. It finds every `*.fwmv` in the root, plays
   them alphabetically, and loops the playlist forever.

**Playlist rules:** up to **32 files**, root directory only, name-sorted,
looped. Subfolders are ignored. No drive (or no `.fwmv` files) shows a wait
screen and the player hot-plugs when you insert one.

### B. Flashed into the device

This trims the movie to fit the 15 MB on-device flash region.

```powershell
# From the repo root — default 15 MB budget, also writes a UF2
.\tools\convert.ps1 -In "C:\path\to\your\video.mp4"
```

This writes `C:/buildfiles/movie/clip.fwmv` (auto-trimmed to 15 MB) plus
`clip_flash.uf2`. Flash it with:

```powershell
.\tools\flash_movie.ps1
```

(Or drop `clip_flash.uf2` onto the BOOTSEL drive.) A flashed movie survives
firmware updates and plays when no thumb drive is present.

---

## Tuning the conversion

`convert.ps1` parameters (all optional except you'll usually set `-In`):

| Parameter | Default | Meaning |
|-----------|---------|---------|
| `-In` | `assets/GiveYouUp.mp4` | Source video file |
| `-OutDir` | `C:/buildfiles/movie` | Where frames/audio/`clip.fwmv` are written |
| `-Width` | `480` | Output width (player panel is 480×270) |
| `-Height` | `270` | Output height |
| `-Fps` | `15` | Output frame rate |
| `-Quality` | `10` | JPEG quality, **2 = best … 31 = worst**. Lower = bigger files |
| `-Start` | `0` | Start time (seconds or `hh:mm:ss`), like ffmpeg `-ss` |
| `-Duration` | `""` (whole video) | Seconds to encode, like ffmpeg `-t` |
| `-AudioRate` | `16000` | Audio sample rate in Hz |
| `-MaxBytes` | `15728640` (15 MB) | Size budget. **Use `0` for thumb drive** (no trim) |

### Common recipes

**A 30-second clip starting at the 1-minute mark, for a thumb drive:**
```powershell
.\tools\convert.ps1 -In "video.mp4" -Start 60 -Duration 30 -MaxBytes 0
```

**Smaller file, lower quality (fit more on flash):**
```powershell
.\tools\convert.ps1 -In "video.mp4" -Quality 18
```

**Smoother motion (24 fps) for a thumb drive:**
```powershell
.\tools\convert.ps1 -In "video.mp4" -Fps 24 -MaxBytes 0
```

> Keep the resolution at **480×270** unless you know what you're doing — that's
> the player's panel size. Other sizes will scale/letterbox at runtime or may
> not display correctly.

### How sizing works

- Video is scaled to fit **480×270 while preserving aspect ratio**, then
  letterboxed (black bars) to fill the frame. A 4:3 source gets side bars; a
  21:9 source gets top/bottom bars.
- Audio is downmixed to **mono** at the chosen sample rate.
- For flashed movies, if the encoded file would exceed `-MaxBytes`, the packer
  **trims whole frames from the end** until it fits. The console prints the
  final byte size — watch for "exceeds movie region" (that's a bug, not normal).

---

## What the script actually does (under the hood)

`convert.ps1` runs three steps; you can run them by hand if you need to:

1. **Extract + letterbox frames** with ffmpeg → numbered JPEGs:
   ```powershell
   ffmpeg -y -ss 0 -i video.mp4 `
     -vf "scale=480:270:force_original_aspect_ratio=decrease,pad=480:270:(ow-iw)/2:(oh-ih)/2,fps=15" `
     -q:v 10 "C:/buildfiles/movie/frames/frame%05d.jpg"
   ```

2. **Extract audio** as 16 kHz mono signed-16-bit PCM:
   ```powershell
   ffmpeg -y -ss 0 -i video.mp4 -vn -ac 1 -ar 16000 -f s16le "C:/buildfiles/movie/audio.pcm"
   ```

3. **Pack into `.fwmv`** (interleaves video + ADPCM audio, builds the seek
   index):
   ```powershell
   python -m tools.pack_fwmv --frames-dir "C:/buildfiles/movie/frames" `
     --out "C:/buildfiles/movie/clip.fwmv" `
     --width 480 --height 270 --fps-num 15 --fps-den 1 --codec 1 `
     --audio "C:/buildfiles/movie/audio.pcm" --audio-rate 16000 --max-bytes 0
   ```
   (`--max-bytes 0` or omitting it means no trimming.)

---

## Troubleshooting

| Symptom | Likely cause / fix |
|---------|--------------------|
| `ffmpeg: command not found` | ffmpeg isn't on PATH. Install it and reopen the terminal. |
| `pack_fwmv failed` / `ModuleNotFoundError` | Run from the **repo root** so `python -m tools.pack_fwmv` resolves. |
| `not even one frame fits in N bytes` | Budget too small for one frame. Lower `-Quality` (higher number) or raise `-MaxBytes`. |
| Movie is cut short on the device | Flash budget trimmed it. Use the thumb-drive path with `-MaxBytes 0`. |
| Thumb drive ignored | Must be **FAT/FAT32**, files in the **root**, extension `.fwmv`, ≤ 32 files. |
| No audio | Source had no audio track, or it failed to extract. Check the ffmpeg audio step output. |
| Black bars look wrong | Source aspect ratio differs from 16:9 — this is expected letterboxing. |

---

## Format reference (for the curious)

You don't need this to make movies, but here's what a `.fwmv` file is.

**Container:** 64-byte header (magic `"FWMV"`, version 2) followed by a stream of
8-byte-headed records (video / audio / end), then a seek index (`"FWIX"`).

| Property | Value |
|----------|-------|
| Video codec | MJPEG (each frame is a complete JPEG) |
| Pixel target | RGB565, 480×270 panel |
| Default frame rate | 15 fps (configurable) |
| Audio codec | IMA-ADPCM, 4-bit, **mono** |
| Default audio rate | 16,000 Hz |
| Interleave | 1 second of audio lead-in, then alternating video/audio records |
| Seek index | up to 600 entries, spaced ~2 s apart, with ADPCM decoder state for clean seeking |
| Flash budget | 15 MB movie region (`0x10100000`); thumb-drive files have no such limit |

Authoritative definitions live in:
- `src/video/fwmv.h` — header and record layout
- `tools/fwmv_format.py` — the same layout in Python
- `tools/pack_fwmv.py` — the packer
- `tools/adpcm.py` / `src/audio/adpcm.c` — matching ADPCM encoder/decoder
