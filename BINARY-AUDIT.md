# Binary audit: 1.1.0

- Filename: `KaiTube-1.1.0.nro`
- SHA-256: `8aa45ff83e31f891db2d9132a959fb053fe99e79c785c37579eeede8e74057aa`
- Size: 46,332,206 bytes (1,606,708 bytes smaller than `KaiTube-beta0.0.2.nro` at 47,938,914 bytes)
- `output/SHA256SUMS` & root `SHA256SUMS`: exact hash and filename match
- NACP: `KaiTube` / `Sank-kab` / `1.1.0` with matching `resources/icon/icon.jpg`
- Toolchain & SDK (`[ounce]` pacman repo, static linking `-DOUNCE_SHARED=OFF`):
  - `devkitA64 r30-1` (GCC 16.1.0)
  - `libounce 20261127-1`
  - `ouncevk 20261123.1-1`
  - `libkaihen 20261201.1-1`
  - `FFmpeg 7.1.6` (`libavformat 61.7.103`) + `switch-dav1d 1.5.0-1` + `switch-libwebp 1.0.2-2`
- Link map (`output/kaitube-native.map`) verified by `scripts/verify-build.py`:
  - Compiled with `-D__SWITCH2__`
  - Statically linked `/libounce/lib/libounce.a`, Switch 2 FFmpeg archives (`libavformat.a`, `libavcodec.a`, `libavfilter.a`, `libswscale.a`, `libavutil.a`), and `libwebp.a`
  - No Switch 1 `/libnx/lib/libnx.a`
  - No Switch 1 GPU libraries (`EGL`, `GLESv2`, `glapi`, `drm_nouveau`, `vulkan` from `/portlibs/switch/lib/`)
  - No `libmpv`
- Secret hygiene verified by `scripts/verify-build.py` and source scan:
  - Zero hardcoded Google/YouTube OAuth client IDs (`<digits>-<id>.apps.googleusercontent.com`) or client secrets (`GOCSPX-...`) in source or NRO binary (TV OAuth uses runtime public bundle discovery or optional user-supplied `/switch/kaitube_oauth_client.json`)
- RomFS: 57 entries, no cookie/session files, OAuth config, personal logs, Nintendo/Morisawa fonts, or demo resources
- Translations verified by `scripts/check-translations.py`: 7 languages (`en-US`, `it`, `fr`, `de`, `es`, `pt`, `ko`), 212 menu keys + 240 extra messages each (all 231 `ui()` and 142 `tr()` keys checked in C++)

Static inspection is not an independent console hardware test or an exhaustive security/legal certification. Findings apply only to the SHA-256 hash above. Preserve applicable source and license obligations when distributing.

---

# Historical binary audit: 1.0.1

- Filename: `KaiTube-1.0.1.nro`
- SHA-256: `cafcc0715125d1d7884dd36303d0a76136f1ce7defa03426dc2cca37456726a6`
- Size: 45,817,702 bytes
- Release commit: `4371d0b`
- NACP: `KaiTube` / `Sank-kab` / `1.0.1` with matching `resources/icon/icon.jpg`

---

# Historical binary audit: 1.0.0

- Filename: `KaiTube-1.0.0.nro`
- SHA-256: `ff9728acb7a95ff6c993233ff8dfd96b479ae034c9f3ca4b80bac548ab6ff2fa`
- Size: 45,817,702 bytes
- Release commit: `241fd8eac267aa1a22145a03bb3bb0833c69230b`
- NACP: `KaiTube` / `Sank-kab` / `1.0.0` with matching `resources/icon/icon.jpg`

---

# Historical binary audit: beta0.0.2

- Filename: `KaiTube-beta0.0.2.nro`
- SHA-256: `6c6b57dbf16629d864135761f31c9f4410fdef9ffd66db7ff0af47a08e2c5c6a`
- Size: 47,938,914 bytes
- Uploaded SHA256SUMS: exact hash and filename match
- NACP: KaiTube / Sank-kab / beta0.0.2
- Home refresh and SD replacement-fallback diagnostic strings: present
- RomFS: 55 entries, no cookie/session files, OAuth config, personal logs or Pokemon demo resources found
- Nintendo/Morisawa font copies: absent from manifest and exact-byte binary scan
- Recognizable Google OAuth tokens/client IDs, GitHub tokens and populated authentication-cookie assignments: none detected
- Developer's known email/Ubuntu username: not detected

The developer reports that the new build works correctly on the console. GitHub Actions passed for the source/version commit c1c808be6d035b734709e84fe40fc6548fa71fc1. Static inspection is not an independent console test or an exhaustive security/legal certification; arbitrary opaque secrets cannot all be recognized by pattern scans. Findings apply only to the hash above. Preserve applicable source/license obligations when distributing.

---

# Historical binary audit: beta0.0.1

This report applies only to the 0.0.1 hash below. A beta0.0.2 NRO has not yet been submitted for final inspection. Do not use the old checksum for a new build; output/SHA256SUMS is regenerated after a successful build.

# Validated beta candidate

File supplied by the developer: `KaiTube-cookie-fix.nro` (release name may be `KaiTube-beta0.0.1.nro`; renaming does not alter its bytes).

- SHA-256: `2e87e5ad26a92f73c0bc10a7228d6b41426ab9fb10e65e6fbc95c15c24b26dac`
- Size: 47,938,914 bytes
- NACP: KaiTube / Sank-kab / beta0.0.1
- SDK build source pin: ounce-devkit 20261114
- SD replacement-fallback diagnostic string: present

Static inspection parsed the NRO assets and RomFS directory structure and scanned the binary for recognizable OAuth tokens/client IDs, Google API keys, GitHub tokens, populated session-cookie assignments, complete PEM private keys and the developer's known personal identifiers. None were detected. PEM begin markers are library parser strings without complete private keys. Maintainer email addresses and devkitPro build paths are third-party attribution/toolchain strings.

RomFS contains application UI/XML/translations, icons, system status images, public CA certificates, sample catalog data, and DejaVu/Material font assets with notices. No imported cookie/session files, OAuth configuration or personal logs were found. The previous Nintendo/Morisawa font binaries are absent from both the resource manifest and exact-byte search of the complete NRO; Pokémon demo images are absent from the manifest.

The developer reports successful console operation and successful cookie login after fresh import. Console behavior was not independently tested by the repository-preparation assistant. Host cookie-save/rollback/recovery, captions, resume, UMP and resource checks passed; the SDK migration/fix commits also passed GitHub Actions.

These findings apply only to the hash above. Static pattern searches cannot identify every possible opaque secret or certify all licensing/security properties. Keep corresponding source, dependency sources/build scripts and applicable notices available when distributing this GPL-based binary. Do not distribute the earlier binary identified by hash a4e9e1de27b5ad8b78bf25f17263e5035c39baaedc97627561e9d28412ec6a2d: it contained the removed font/demo assets.
