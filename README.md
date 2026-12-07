# KaiTube

<p align="center"><img src="resources/icon/icon.jpg" width="160" alt="KaiTube"></p>

Native YouTube client for **Nintendo Switch 2**, by **Sank-kab**. Based on [switch-newpipe](https://github.com/mirusu400/switch-newpipe) and built on the official Switch 2 `[ounce]` SDK (`libounce`, `OunceVK`, `libkaihen`, `devkitA64 r30` / GCC 16.1).

## Status

Version **1.0.1**, statically linked against `libounce 20261127-1`, `ouncevk 20261123.1-1`, `libkaihen 20261201.1-1`, `FFmpeg 7.1.6` (with `libdav1d 1.5.0`), and `libwebp 1.0.2` (with dead `libmpv` completely removed). Static linking (`-DOUNCE_SHARED=OFF`) is kept as the default so `KaiTube-1.0.1.nro` runs safely across kaiHEN versions without `/kaihen/lib` shared-library ABI mismatch errors (`2346-0200`). Exact binary checksum, secret-hygiene scan, and static inspection details are documented in [BINARY-AUDIT.md](BINARY-AUDIT.md).

## Features

- **In-App YouTube TV Login (QR / Code) + SD Cookie Import**: sign in directly inside KaiTube via **Settings → Account → YouTube account → Sign in with YouTube TV (QR / Code)** using an on-screen QR code and activation code (`youtube.com/activate`, with zero hardcoded OAuth secrets in the repo or binary — client config is discovered dynamically at runtime or optionally supplied via `/switch/kaitube_oauth_client.json`), or import SD cookies (`/switch/kaitube_native_auth.txt`).
- **Fast, Modern Console UI**: SVG sidebar navigation with coral active indicator and **`ZL`/`ZR`** quick tab switching, rounded video cards with duration/LIVE badges, video thumbnail previews on the detail screen, reliable thumbnail loading (6-worker LIFO `ImageLoader`, WebP decoding via `libwebp`, `ytimg` fallback chain, transient HTTP retry, and clean texture cache across video returns), `50ms` navigation responsiveness, and incremental **Load More** pagination across Home, Search, Subscriptions, and Library feeds (appends new cards in place without rebuilding the grid).
- **Public & Personalized YouTube**: search with suggestions (`LB`), full InnerTube channel browsing (with RSS fallback), personalized Home with live Refresh & pagination, Subscriptions, YouTube History, **Watch Later**, **Liked Videos**, and **Your Playlists**.
- **High-Speed Switch 2 Native Player & Vertical Settings Drawer**: automatic Switch 2 hardware decoding for **H.264, VP9, and AV1** (`<switch2/video/decoder.h>`, zero-copy pitch-linear NV12 upload with deadlock-safe surface budgeting and bounded fallback, 10-bit HDR software fallback, and silent automatic 4-thread FFmpeg + `dav1d` fallback when needed), **Auto quality** (`1080p` handheld / `4K 2160p` docked, capped to each video's highest available resolution), redesigned 4-row vertical console settings drawer (dynamic per-video `Quality` listing only resolutions actually available for the current video, live zero-restart `Speed` with glitch-free `0.5x`–`2.0x` 48 kHz coalesced audio ring, `Subtitles`, `SponsorBlock` with `Up/Down`, `Left/Right`, `A` apply, `B/X` close, and touch support), buffered progress bar, rebuffering recovery, quality badge, visual volume overlay, floating seek preview pill, automatic fallback stream recovery, non-blocking SponsorBlock prefetch, **Autoplay**, resume/start-over, and dynamic Docked/Handheld resize.
- **Coherent Settings, Clean hbmenu Exit & Persistence**: organized into **General**, **Playback** (Video Quality, Default Playback Speed, SponsorBlock, Autoplay), **Account**, and **Advanced** (Debug Logging, Reset to Defaults), atomic `.tmp`/`.bak` SD saves, non-blocking Applet Mode warning, and clean `+` → Exit return to hbmenu (full Borealis GL context, HTTP/CURL, and Switch 2 service teardown).
- **Complete 7-Language Localization**: English, Italian, French, German, Spanish, Portuguese, and Korean.

## Build

On Linux or Windows (with Docker and Python 3), clone this repository and run:

```bash
bash build.sh
```

No external SDK tarball is required — `scripts/Dockerfile.native` automatically installs `devkitA64 r30` (GCC 16.1) and the official Switch 2 `[ounce]` pacman packages (`https://pkg.ouncebrew.org`) and builds FFmpeg 7.1.6. Running `bash scripts/download-sdk.sh` remains supported and validates `sdk/build-sdk.json`.

Output: `output/KaiTube-1.0.1.nro`. Build log: `output/logs/build-native.log`. The `--public` argument remains compatible and requires no bundled OAuth credentials. The build verifies the `[ounce]` SDK packages, all 7 translation files (including every C++ `ui()` / `tr()` call), Switch 2 static linkage (no `libnx`, no Switch 1 GPU libs, no `libmpv`), zero embedded Google OAuth secrets, icon, author, and NACP version `1.0.1`.

Copy `output/KaiTube-1.0.1.nro` to `/switch/` on your SD card. Launch via Title Override (hold `R` while launching a game) for full memory and socket availability. Existing settings and session paths are preserved.

## Account setup

- **Recommended (in-app)**: open **Settings → Account → YouTube account → Sign in with YouTube TV (QR / Code)**, scan the on-screen QR code (or visit the displayed URL on a phone/PC), and enter the activation code.
- **Alternative (SD cookies)**: follow the **[step-by-step Firefox SD cookie guide](docs/COOKIES.md)** to export cookies to `/switch/kaitube_native_auth.txt`.

Session tokens and cookies are stored unencrypted on SD (`/switch/kaitube_native_session.json`). Never share session JSON, cookie files, or their backup/temporary files.

## Navigation & Player controls

| Context / Input | Action |
|---|---|
| Main UI: `ZL` / `ZR` | Switch to previous / next sidebar tab |
| Main UI: `Plus` | Exit confirmation (returns cleanly to hbmenu) |
| Player: `A` / Touch play button | Pause/resume (or Apply in settings drawer) |
| Player: `B` | Hide controls / close settings drawer; exit player when controls are hidden |
| Player: `X` / Touch options pill | Open vertical Video Settings drawer (Quality, Speed, Subtitles, SponsorBlock) |
| Player: `Y` / Touch timeline button | Toggle timeline / scrubbing |
| Player: D-pad `Up` / `Down` | Adjust volume (or select row in settings drawer) |
| Player: `L` / `R` | Seek −10 / +10 seconds (or change value in settings drawer) |
| Player: `ZL` / `ZR` | Seek −30 / +30 seconds in timeline preview (VOD only) |
| Player: Stick or D-pad `Left` / `Right` | Seek / move timeline preview with timestamp pill (or change value in settings drawer) |
| Player: `Plus` | Exit player cleanly |

Controls appear on pause, touch, and controller interaction. `B` cancels initial loading immediately.

## Reporting issues

Include the app/SDK/KaiHEN versions, reproduction steps, and a sanitized log from `/switch/KaiTube-Native/logs/` (enable **Debug Logging** in Settings when capturing detailed diagnostics). Logs may contain video titles, searches, and URLs. Do not include cookie files, session JSON, OAuth client files, or account credentials. See [SECURITY.md](SECURITY.md).

## License and attribution

See [LICENSE.MD](LICENSE.MD), [THIRD_PARTY.md](THIRD_PARTY.md), and dependency license files in `vendor/`. Preserve their notices. Nintendo/Morisawa font files, demo Pokémon images, and external SDK archives are excluded from this repository. Nintendo system fonts are accessed through the console at runtime by Borealis. This is an unofficial project, unaffiliated with Nintendo or Google.
