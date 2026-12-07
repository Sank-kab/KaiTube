# KaiTube v1.0.1

Stability and playback polish release building on `v1.0.0`, focused on per-video quality selection, 1440p/4K playback reliability, and immediate Settings quality propagation.

## What's New & Fixed in v1.0.1

### Dynamic Per-Video Quality Menu
- **Only show actually available resolutions in the player**: `YouTubeResolver` now collects and unions playable standard resolutions (`360p`, `720p`, `1080p`, `1440p`, `4K`) across HLS, adaptive, and progressive formats for each video (skipping unsupported codecs like HEVC `hvc1` and preserving the full list across quality restarts).
- The in-player **Video Settings** drawer dynamically populates **Auto** + only the resolutions that specific video actually offers, and caps the displayed **Auto** target label to the video's maximum available resolution (e.g. `Auto (1080p)` on a 1080p-max video even when docked).

### 1440p / 4K Playback & Buffering Reliability
- **Switch 2 HW Decoder Surface Budgeting & Bounded Recovery**: increased `VideoDecoder` surface count to `6` (with `4`-surface fallback) and capped held zero-copy `HwFrameRef`s to `image_count - 2`, preventing `VIDDEC_RESULT_SUBMIT_BUSY` deadlocks above 1080p. Added bounded submit timeouts with clean 4-thread software fallback and automatic 10-bit HDR (`YUV420P10`/`P010`) routing to software decode.
- **Rebuffering State Machine & Bounded Failover**: pauses audio and freezes the media clock during mid-stream video underruns so audio does not race ahead, and cleanly fails over to the fallback stream (e.g. 1080p HLS) if a stall persists instead of hanging indefinitely.
- **Aligned Client Headers, Probing & SD Throughput**: attached per-stream `User-Agent` matching the InnerTube client that minted each URL (`VISIONOS`, `ANDROID`, `WEB`, `TVHTML5`), scaled FFmpeg `probesize` (`1 MiB`) / `analyzeduration` (`1.5s`) and ranged chunk sizes (`512 KiB` → `2 MiB`) for >1080p streams, and serialized shared-FD SD reads/writes under Horizon OS's exclusive `O_RDWR` lock.

### Immediate Settings Quality Propagation
- Changing **Video quality** in App Settings now immediately invalidates resolution caches (`settings_quality_epoch` + `YouTubeResolver::invalidate_cache()`, with `SwitchPlayer`'s duplicate cache removed) so the chosen quality applies automatically to the very next video.
- Added portrait (`1080x1920`, `2160x3840`) and ultrawide (`3840x1600`) resolution classification, ensured `sdmc:/switch` exists before saving settings, and promoted available `1440p`/`4K` adaptive streams over `1080p`-capped HLS while keeping `1080p` HLS as fallback.

---

Copy `output/KaiTube-1.0.1.nro` to `/switch/` on your SD card and launch via **Title Override** (hold `R` while opening a game) for full memory and socket availability. See [docs/COOKIES.md](docs/COOKIES.md) for TV OAuth and SD cookie setup, and [BINARY-AUDIT.md](BINARY-AUDIT.md) for binary verification details. Existing settings and session paths are preserved.
