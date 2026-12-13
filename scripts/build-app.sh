#!/usr/bin/env bash
set -euo pipefail
cd /work
export PATH="/opt/devkitpro/devkitA64/bin:$PATH"
rm -f resources/google-client.json
echo "Account: TV OAuth device login (runtime discovery, zero bundled secrets) + SD cookie import."

generator_src=vendor/borealis/library/lib/extern/libromfs/generator
CC=/usr/bin/gcc CXX=/usr/bin/g++ cmake -S "$generator_src" -B .build-native-generator -DCMAKE_BUILD_TYPE=Release
cmake --build .build-native-generator -j"$(nproc)"
cp .build-native-generator/libromfs-generator vendor/borealis/libromfs-generator

python3 scripts/check-sdk.py
python3 scripts/check-translations.py

python3 - <<'PYSDK'
import hashlib, shutil, subprocess
from pathlib import Path

build = Path("cmake-build-switch2")
marker = build / ".sdk-fingerprint"
pkgs = subprocess.check_output(
    ["dkp-pacman", "-Q", "devkitA64", "libounce", "ouncevk", "libkaihen"],
    text=True,
)
ffmpeg_ver = subprocess.check_output(
    ["/opt/devkitpro/portlibs/switch2/bin/aarch64-none-elf-pkg-config", "--modversion", "libavformat"],
    text=True,
).strip()
fp = hashlib.sha256((pkgs + f"ffmpeg {ffmpeg_ver}\n").encode("utf-8")).hexdigest()
if build.exists() and (not marker.exists() or marker.read_text().strip() != fp):
    print("SDK or FFmpeg changed: discarding the previous Switch 2 build directory")
    shutil.rmtree(build)
build.mkdir(exist_ok=True)
marker.write_text(fp + "\n")
PYSDK

source /opt/devkitpro/switch2vars.sh
cmake -S . -B cmake-build-switch2 \
    -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/libounce/cmake/Switch2.cmake \
    -DOUNCE_SHARED=OFF \
    -DCMAKE_BUILD_TYPE=Release -DPLATFORM_SWITCH=ON \
    -DUSE_DEKO3D=OFF -DUSE_SDL2=ON -DUSE_GLFW=OFF -DUSE_GLES2=ON -DUSE_EGL=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build cmake-build-switch2 -j"$(nproc)" --target kaitube.nro

# Verify the app was compiled for Switch 2 and statically linked libounce + FFmpeg (no libnx, no mpv).
python3 scripts/verify-build.py

KAITUBE_VER="$(sed -n 's/^set(KAITUBE_RELEASE "\([^"]*\)").*/\1/p' CMakeLists.txt | head -n1)"
test -n "$KAITUBE_VER"

mkdir -p output
cp cmake-build-switch2/kaitube.nro "output/KaiTube-${KAITUBE_VER}.nro"
cp cmake-build-switch2/kaitube-native.map output/
cp cmake-build-switch2/kaitube.elf output/KaiTube-Native.elf
{
    echo "ounce-devkit pacman"
    dkp-pacman -Q devkitA64 libounce ouncevk libkaihen
    echo "ffmpeg $(/opt/devkitpro/portlibs/switch2/bin/aarch64-none-elf-pkg-config --modversion libavformat)"
} > output/ounce-devkit-version.txt
(cd output && sha256sum "KaiTube-${KAITUBE_VER}.nro") | tee output/SHA256SUMS
