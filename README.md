# KaiTube

<p align="center"><img src="resources/icon/icon.jpg" width="160" alt="KaiTube"></p>

Native YouTube client for **Nintendo Switch 2**, by **Sank-kab**. Based on [switch-newpipe](https://github.com/mirusu400/switch-newpipe) and built on the official Switch 2 `[ounce]` SDK (`libounce`, `OunceVK`, `libkaihen`, `devkitA64 r30` / GCC 16.1).

## Download & Install

Download the latest **`KaiTube-*.nro`** (and optional `SHA256SUMS`) from the **[GitHub Releases page](https://github.com/Sank-kab/KaiTube/releases/latest)**.

1. Copy the `.nro` file to `/switch/` on your Nintendo Switch 2 microSD card.
2. Launch KaiTube via **Title Override** (hold `R` while opening a game) for full memory and socket availability.
3. Future updates can be downloaded and installed directly inside the app via **Settings → Advanced → App updates**.

Existing settings and session paths are preserved across updates.

## Status

Version **1.1.0**, statically linked against `libounce 20261127-1`, `ouncevk 20261123.1-1`, `libkaihen 20261201.1-1`, `FFmpeg 7.1.6` (with `libdav1d 1.5.0`), and `libwebp 1.0.2` (with dead `libmpv` completely removed). Static linking (`-DOUNCE_SHARED=OFF`) is kept as the default so `KaiTube-1.1.0.nro` runs safely across kaiHEN versions without `/kaihen/lib` shared-library ABI mismatch errors (`2346-0200`). Exact binary checksum, secret-hygiene scan, and static inspection details are documented in [BINARY-AUDIT.md](BINARY-AUDIT.md).

## Features

- **In-App Update Checker & Safe `.nro` Self-Updater**: automatically checks `Sank-kab/KaiTube` GitHub Releases on startup (configurable in **Settings → Advanced**), displays a clickable update badge, and downloads + verifies SHA-256 + `NRO0`/`ASET` headers before atomically replacing the running `.nro` (with `.bak` rollback on error and instant relaunch via `envSetNextLoad`).
- **In-App YouTube TV Login (QR / Code) + Account Actions**: sign in directly via **Settings → Account → YouTube account → Sign in with YouTube TV (QR / Code)** (zero hardcoded OAuth secrets — runtime discovery or optional `/switch/kaitube_oauth_client.json`), or import SD cookies (`/switch/kaitube_native_auth.txt`). Supports **Like / Unlike**, **Subscribe / Unsubscribe**, **Add to Watch Later**, and Home **"Not Interested" / "Don't Recommend Channel"** feedback (`R`) under both TV OAuth and Cookie sessions.
- **Modern Dark & Light Themes + 5 Accent Colors**: switch between **Dark** and **Light** modes and 5 accents (**Coral**, **Blue**, **Emerald**, **Amber**, **Violet**) across the entire Borealis UI and native player HUD. Includes SVG sidebar navigation with **`ZL`/`ZR`** quick tab switching, rounded video cards, detail thumbnails, **Search Filters** (`R`: sort, upload date, duration, type) & suggestions (`LB`), incremental **Load More** pagination, and a **Persistent 64 MiB LRU SD Disk Cache** (with one-click **Clear SD cache** in Settings).
- **High-Speed Switch 2 Native Player**:
  - Automatic hardware decoding for **H.264, VP9, and AV1** (`<switch2/video/decoder.h>`, zero-copy pitch-linear NV12 upload, silent automatic 4-thread FFmpeg + `dav1d` SW fallback).
  - **Per-video dynamic quality list** (only offers resolutions actually available for the current video, up to **1440p / 4K 2160p**; **Auto** targets `1080p` handheld / `4K` docked).
  - **Chapters on Timeline** (boundary ticks, current/preview chapter titles, `Up/Down` chapter jump while scrubbing) and lazy **Storyboard Scrubbing Previews**.
  - **Multi-Language Audio Track Switcher** (HLS + adaptive tracks), **Loop (`Ripeti`)**, **"Up Next" Countdown Card** (with *Play Now* / *Cancel*), **Screen-Off / Music Mode** (OLED-friendly pure black, wake on any input), **Read-Only Live Chat Overlay** on live streams, glitch-free `0.5x`–`2.0x` 48 kHz coalesced audio ring, **SponsorBlock** auto-skip, configurable **Subtitle Size & Background Opacity**, visual volume overlay, and dynamic Docked/Handheld resize.
- **Complete 7-Language Localization**: English, Italian, French, German, Spanish, Portuguese, and Korean.

## Build

On Linux or Windows (with Docker and Python 3), clone this repository and run:

```bash
bash build.sh
```

No external SDK tarball is required — `scripts/Dockerfile.native` automatically installs `devkitA64 r30` (GCC 16.1) and the official Switch 2 `[ounce]` pacman packages (`https://pkg.ouncebrew.org`) and builds FFmpeg 7.1.6. Running `bash scripts/download-sdk.sh` remains supported and validates `sdk/build-sdk.json`. Automated Switch 2 NRO CI builds also run in `.github/workflows/build-nro.yml`.

Output: `output/KaiTube-1.1.0.nro`. Build log: `output/logs/build-native.log`. The `--public` argument remains compatible and requires no bundled OAuth credentials. The build verifies the `[ounce]` SDK packages, all 7 translation files (including every C++ `ui()` / `tr()` call), Switch 2 static linkage (no `libnx`, no Switch 1 GPU libs, no `libmpv`), zero embedded Google OAuth secrets, icon, author, and NACP version `1.1.0`.

Copy `output/KaiTube-1.1.0.nro` to `/switch/` on your SD card. Launch via Title Override (hold `R` while launching a game) for full memory and socket availability. Existing settings and session paths are preserved.

## Account setup

- **Recommended (in-app)**: open **Settings → Account → YouTube account → Sign in with YouTube TV (QR / Code)**, scan the on-screen QR code (or visit the displayed URL on a phone/PC), and enter the activation code.
- **Alternative (SD cookies)**: follow the **[step-by-step Firefox SD cookie guide](docs/COOKIES.md)** to export cookies to `/switch/kaitube_native_auth.txt`.

Session tokens and cookies are stored unencrypted on SD (`/switch/kaitube_native_session.json`). Never share session JSON, cookie files, or their backup/temporary files.

## Navigation & Player controls

| Context / Input | Action |
|---|---|
| Main UI: `ZL` / `ZR` | Switch to previous / next sidebar tab |
| Main UI: `R` (Home / Search) | Card feedback options (Home) / Search filters (Search) |
| Main UI: `Plus` | Exit confirmation (returns cleanly to hbmenu) |
| Player: `A` / Touch play button | Pause/resume (or Apply in settings drawer) |
| Player: `B` | Hide controls / close drawer / cancel Up Next; exit player when controls are hidden |
| Player: `X` / Touch options pill | Open dynamic Video Settings drawer (Quality, Speed, Subtitles, Audio, SponsorBlock, Loop, Screen-Off, Live Chat) |
| Player: `Y` / Touch timeline button | Toggle timeline / scrubbing (with storyboard previews & chapters) |
| Player: D-pad `Up` / `Down` | Adjust volume (or select drawer row; or jump Prev/Next chapter while scrubbing) |
| Player: `L` / `R` | Seek −10 / +10 seconds (or change drawer value; `R` triggers Play Now on Up Next card) |
| Player: `ZL` / `ZR` | Seek −30 / +30 seconds in timeline preview (VOD only) |
| Player: Stick or D-pad `Left` / `Right` | Seek / move timeline preview with timestamp + chapter + storyboard pill (or change drawer value) |
| Player: `Plus` | Exit player cleanly |

Controls appear on pause, touch, and controller interaction. `B` cancels initial loading immediately; in Screen-Off mode, any button/key/touch wakes the screen.

## Reporting issues

Include the app/SDK/KaiHEN versions, reproduction steps, and a sanitized log from `/switch/KaiTube-Native/logs/` (enable **Debug Logging** in Settings when capturing detailed diagnostics). Logs may contain video titles, searches, and URLs. Do not include cookie files, session JSON, OAuth client files, or account credentials. See [SECURITY.md](SECURITY.md).

## License and attribution

See [LICENSE](LICENSE), [THIRD_PARTY.md](THIRD_PARTY.md), and dependency license files in `vendor/`. Preserve their notices. Nintendo/Morisawa font files, demo Pokémon images, and external SDK archives are excluded from this repository. Nintendo system fonts are accessed through the console at runtime by Borealis. This is an unofficial project, unaffiliated with Nintendo or Google.
