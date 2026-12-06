#!/bin/bash
# build_custom_portlibs.sh
# Custom Switch 2 FFmpeg portlib build script (runs inside Docker with [ounce] SDK).
#
# Options:
#   --with-nvtegra   Enable nvtegra hwaccel in FFmpeg
#   --skip-ffmpeg    Skip FFmpeg build

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
WORK_DIR="/tmp/custom-portlibs-build"
FFMPEG_TAG="n7.1.6"
FFMPEG_VER="7.1.6"
FFMPEG_SHA256="49aad8687dbbe198ddedff319716fc6e2bbff34e8ed20b633c6ff174abaabc90"

WITH_NVTEGRA=0
SKIP_FFMPEG=0

for arg in "$@"; do
  case "$arg" in
    --with-nvtegra) WITH_NVTEGRA=1 ;;
    --skip-ffmpeg)  SKIP_FFMPEG=1 ;;
    *) echo "Unknown option: $arg"; exit 1 ;;
  esac
done

# Load Switch 2 devkitPro environment (static linking by default)
source /opt/devkitpro/switch2vars.sh
export PATH="/opt/devkitpro/devkitA64/bin:$PATH"

echo "=== Custom Switch 2 FFmpeg portlib build ==="
echo "  DEVKITPRO=$DEVKITPRO"
echo "  PORTLIBS_PREFIX=$PORTLIBS_PREFIX"
echo "  FFMPEG_VER=$FFMPEG_VER ($FFMPEG_TAG)"
echo "  WITH_NVTEGRA=$WITH_NVTEGRA"

mkdir -p "$WORK_DIR"

FFMPEG_MARKER="$PORTLIBS_PREFIX/lib/.custom_ffmpeg_${FFMPEG_VER}_installed"
if [ "$SKIP_FFMPEG" -eq 0 ] && [ -f "$FFMPEG_MARKER" ]; then
  echo "=== Custom ffmpeg ${FFMPEG_VER} already installed (cached), skipping ==="
  SKIP_FFMPEG=1
fi

if [ "$SKIP_FFMPEG" -eq 0 ]; then
  echo ""
  echo "=== Building custom ffmpeg ${FFMPEG_VER} ==="

  cd "$WORK_DIR"
  FFMPEG_TAR="ffmpeg-${FFMPEG_TAG}.tar.gz"
  FFMPEG_SRC="FFmpeg-${FFMPEG_TAG}"

  if [ ! -d "$FFMPEG_SRC" ]; then
    if [ ! -f "$FFMPEG_TAR" ]; then
      echo "Downloading ffmpeg ${FFMPEG_VER} (tag ${FFMPEG_TAG})..."
      curl --fail --location --retry 3 -o "$FFMPEG_TAR" \
        "https://codeload.github.com/FFmpeg/FFmpeg/tar.gz/refs/tags/${FFMPEG_TAG}"
    fi
    echo "${FFMPEG_SHA256}  $FFMPEG_TAR" | sha256sum -c -
    tar xf "$FFMPEG_TAR"
  fi

  cd "$FFMPEG_SRC"

  # ffmpeg.patch — Horizon OS support (always applied; configure defines target-os=horizon)
  echo "Applying ffmpeg patch (Horizon OS support)..."
  rm -f libavutil/hwcontext_nvtegra.c libavutil/hwcontext_nvtegra.h
  rm -f libavutil/nvdec_drv.h libavutil/nvhost_ioctl.h libavutil/nvjpg_drv.h
  rm -f libavutil/nvmap_ioctl.h libavutil/nvtegra.c libavutil/nvtegra.h
  rm -f libavutil/nvtegra_host1x.h libavutil/vic_drv.h
  rm -f libavutil/clb0b6.h libavutil/clc5b0.h libavutil/cle7d0.h
  rm -f libavcodec/nvtegra_*
  patch -Np1 -i "$SCRIPT_DIR/ffmpeg/ffmpeg.patch"

  # network.patch — Switch getnameinfo fix + larger TLS/HTTP proxy URL buffers
  echo "Applying network patch (Switch DNS + TLS/HTTP buffer fixes)..."
  patch -Np1 -i "$SCRIPT_DIR/ffmpeg/network.patch"

  NVTEGRA_FLAGS="--enable-nvtegra"
  if [ "$WITH_NVTEGRA" -eq 0 ]; then
    NVTEGRA_FLAGS="--disable-nvtegra"
    echo "  nvtegra: disabled (Switch 2 uses libounce Viddec directly)"
  else
    echo "  nvtegra: enabled"
  fi

  DAV1D_FLAGS=""
  if aarch64-none-elf-pkg-config --exists dav1d 2>/dev/null; then
    DAV1D_FLAGS="--enable-libdav1d"
    echo "  dav1d: enabled"
  else
    echo "  dav1d: disabled (not found)"
  fi

  SUBTITLE_FLAGS=""
  if aarch64-none-elf-pkg-config --exists libass freetype2 fribidi 2>/dev/null; then
    SUBTITLE_FLAGS="--enable-libass --enable-libfreetype --enable-libfribidi"
    echo "  subtitles: enabled (libass/freetype/fribidi)"
  else
    echo "  subtitles: disabled (missing libass/freetype/fribidi)"
  fi

  echo "Configuring ffmpeg ${FFMPEG_VER}..."
  ./configure \
    --prefix="$PORTLIBS_PREFIX" \
    --enable-gpl --disable-shared --enable-static \
    --cross-prefix=aarch64-none-elf- --pkg-config=aarch64-none-elf-pkg-config --enable-cross-compile \
    --arch=aarch64 --cpu=cortex-a78c --target-os=horizon --enable-pic \
    --extra-cflags="-D__SWITCH__ -D__SWITCH2__ -D_GNU_SOURCE -I${DEVKITPRO}/libounce/include -I${DEVKITPRO}/portlibs/switch/include -I${PORTLIBS_PREFIX}/include -O2 -mcpu=cortex-a78c+crypto -mtp=soft -fPIC -ftls-model=local-exec" \
    --extra-cxxflags="-D__SWITCH__ -D__SWITCH2__ -D_GNU_SOURCE -I${DEVKITPRO}/libounce/include -I${DEVKITPRO}/portlibs/switch/include -I${PORTLIBS_PREFIX}/include -O2 -mcpu=cortex-a78c+crypto -mtp=soft -fPIC -ftls-model=local-exec" \
    --extra-ldflags="-specs=${DEVKITPRO}/libounce/switch.specs -fPIE -L${PORTLIBS_PREFIX}/lib -L${DEVKITPRO}/libounce/lib -L${DEVKITPRO}/portlibs/switch/lib" \
    --disable-runtime-cpudetect --disable-programs --disable-debug --disable-doc --disable-autodetect \
    --enable-asm --enable-neon \
    --disable-postproc --disable-avdevice --disable-encoders --disable-muxers \
    --enable-swscale --enable-swresample --enable-network \
    --disable-protocols \
    --enable-protocol=file,http,tcp,udp,rtmp,hls,https,tls,ftp,rtp,crypto,httpproxy \
    --enable-zlib --enable-bzlib \
    $SUBTITLE_FLAGS \
    $DAV1D_FLAGS \
    $NVTEGRA_FLAGS \
    --enable-version3 --enable-mbedtls

  echo "Building ffmpeg ${FFMPEG_VER}..."
  make -j"$(nproc)"

  echo "Installing ffmpeg ${FFMPEG_VER} to $PORTLIBS_PREFIX..."
  make install
  rm -rf "${PORTLIBS_PREFIX}/share/ffmpeg" 2>/dev/null || true

  touch "$FFMPEG_MARKER"
  echo "=== ffmpeg ${FFMPEG_VER} build complete ==="
fi

echo ""
echo "=== All done ==="
