# Switch 2 SDK (`[ounce]` pacman repository)

KaiTube 1.1.0 builds against the official Switch 2 homebrew SDK distributed via the **`[ounce]`** devkitPro pacman repository at [`https://pkg.ouncebrew.org`](https://pkg.ouncebrew.org) (signing key fingerprint `DFEAE7FA965D1E6C0D41D4D75DB9FDBFA4A4DE29`).

No manual tarball download is required. `scripts/Dockerfile.native` configures the `[ounce]` repository, upgrades `devkitA64` to **r30 (GCC 16.1)**, and installs:

- `libounce` (`>= 20261127`) — Switch 2 system library (`$DEVKITPRO/libounce`), `switch2vars.sh`, and `Switch2.cmake`
- `ouncevk` (`>= 20261123.1`) — Switch 2 Vulkan / EGL / GLES2 driver (`$DEVKITPRO/portlibs/switch2`)
- `libkaihen` (`>= 20261201.1`) — kaiHEN homebrew API (`$DEVKITPRO/portlibs/switch2`)

Static linking (`-DOUNCE_SHARED=OFF`) remains the default so `KaiTube-1.1.0.nro` runs safely across kaiHEN versions without `/kaihen/lib` shared-library ABI mismatch errors (`2346-0200`).

Running `bash scripts/download-sdk.sh` validates the SDK configuration in [build-sdk.json](build-sdk.json); `bash build.sh` builds the Docker SDK image and compiles `output/KaiTube-1.1.0.nro`.

Public sources: [ounce-devkit](https://github.com/ouncebrew/ounce-devkit), [libounce](https://github.com/ouncebrew/libounce), [OunceVK](https://github.com/ouncebrew/ouncevk), [libkaihen](https://github.com/ouncebrew/kaihen/tree/main/libkaihen). Preserve applicable license/source obligations. Nintendo/Morisawa font copies remain excluded.
