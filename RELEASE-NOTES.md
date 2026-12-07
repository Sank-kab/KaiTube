# KaiTube v1.1.0

Major feature release for Nintendo Switch 2 adding an in-app safe `.nro` self-updater, Dark/Light themes with 5 accent colors, YouTube account actions, search filters, persistent SD disk caching, chapters, multi-language audio tracks, storyboard scrubbing previews, loop & Up Next countdown, Screen-Off music mode, read-only live chat, configurable subtitle styling, and automated GitHub Actions NRO builds.

## What's New in v1.1.0

### In-App Update Checker & Safe `.nro` Self-Updater
- Automatic non-blocking startup check against `Sank-kab/KaiTube` GitHub Releases (toggleable under **Settings → Advanced → Update checks**), with a clickable header vector update badge (`vX.Y.Z !`) and dedicated **App Updates** screen (`UpdaterActivity`).
- Streaming HTTPS download with live progress bar + MB/stage readout, full **SHA-256 verification** against `SHA256SUMS`, `NRO0`/`ASET` binary header validation, atomic `.bak` replacement with automatic rollback on any failure, and one-click relaunch via Switch 2 `envSetNextLoad`.

### Native Switch 2 Player Upgrades
- **Chapters on Timeline**: renders chapter boundary ticks on the progress bar, displays current/preview chapter titles on the HUD and scrub pill, and lets you jump **Previous / Next chapter** with D-pad/Stick Up/Down while scrubbing.
- **Multi-Language Audio Track Switcher**: dynamically exposes an **Audio** row in the player settings drawer whenever multiple HLS or adaptive audio tracks are available, preserving selection cleanly via `YouTubeResolver::set_audio_track_override()`.
- **Storyboard Scrubbing Previews**: lazy cancellable background fetcher with 4-sheet LRU texture cache displays thumbnail preview tiles above the seek pill while scrubbing (zero impact on video startup time).
- **Loop (`Ripeti`) & "Up Next" Countdown Card**: live **Loop** toggle repeats videos cleanly at natural EOF; when Autoplay is active, the final 8 seconds show a redesigned bottom-right **Up Next** card with a **16:9 thumbnail preview**, countdown, and explicit **`[R]` Play Now** / **`[B]` Cancel** badges (plus touch support).
- **Screen-Off / Music Mode**: dims OLED to pure black `(0, 0, 0)`, skips video texture upload, drops render cadence to ~10 FPS for battery savings while keeping audio playing seamlessly, and wakes cleanly on any button or touch input.
- **Zero-Lag 60 FPS Read-Only Live Chat Overlay**: dynamic **Live Chat** toggle on live streams with a translucent right-side overlay highlighting channel owners and moderators, backed by a 128-entry `NativeText` LRU texture cache and per-version pre-fitted lines for steady 60 FPS playback.
- **Configurable Subtitle Styling**: customizable **Subtitle Size** (`Small` / `Medium` / `Large`) and **Background Opacity** (`0%` / `50%` / `75%` / `100%`) synced with your chosen accent color.

### Account Actions, Search Filters, Themes & Caching
- **Account Actions & Home Feedback**: Like/Unlike, Subscribe/Unsubscribe, and **+ Watch Later** directly from `StreamDetailActivity`, plus Home **"Not Interested"** and **"Don't Recommend Channel"** feedback (`R`) — working under both **YouTube TV OAuth** and **SD Cookie** sessions.
- **Search Filters**: press `R` in Search to filter by **Sort** (Relevance, Upload date, View count, Rating), **Upload date**, **Duration**, and **Type** using standard YouTube protobuf `sp` encoding.
- **Dark / Light Theme & 5 Accent Colors**: choose **Dark** or **Light** theme and **Coral**, **Blue**, **Emerald**, **Amber**, or **Violet** accent across all UI screens and player controls.
- **Persistent 64 MiB LRU SD Disk Cache**: caches thumbnails (7-day TTL) and cold-start Home snapshots (15-min TTL) off the UI thread for near-instant startup and scrolling, with live cache size and **Clear SD cache** in **Settings → Advanced**.
- **Zero Missing-Glyph Tofu Boxes**: skips missing `.notdef`/emoji glyphs in `NativeText`, normalizes UI strings via `sanitize_ui_text()`, and replaces tofu-prone Unicode symbols with crisp vector SVG badges across all **7 locales** (`en-US`, `it`, `fr`, `de`, `es`, `pt`, `ko`).
- **Switch 2 Socket & CURL Stability**: enforces `CURLOPT_MAXCONNECTS=2`, RAII `ThreadHttpClientGuard` cleanup, and automatic HTTP/1.1 retry on transient network/socket errors.
- **Automated Switch 2 NRO CI Workflow**: added `.github/workflows/build-nro.yml` alongside expanded `.github/workflows/host-checks.yml`, with 100% translation coverage across all **7 locales** (`212` menu + `240` extra keys).

---

Copy `output/KaiTube-1.1.0.nro` to `/switch/` on your SD card and launch via **Title Override** (hold `R` while launching a game). See [docs/COOKIES.md](docs/COOKIES.md) for TV OAuth and SD cookie setup, and [BINARY-AUDIT.md](BINARY-AUDIT.md) for verified SHA-256 and static inspection findings. Existing settings and session paths are preserved.
