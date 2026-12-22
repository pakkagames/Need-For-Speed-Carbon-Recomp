#!/bin/sh
# Cross-builds avcodec-63.dll and avutil-61.dll with only the XMA2 decoder and
# patches/ffmpeg/xma-one-stream.patch (XMA_MAX_STREAMS 8 -> 1), on Linux with mingw-w64:
#   sudo apt-get install gcc-mingw-w64-x86-64 nasm
#   sh scripts/build-ffmpeg-xma.sh <ffmpeg-commit> <out-dir>
# Use the commit of the BtbN build that nfsc links against (FFMPEG_VERSION in its
# include/libavutil/ffversion.h, e.g. N-130238-gbd505dec27 -> bd505dec27), so the DLLs match its headers
# and import libraries. Copy the two DLLs to tools\ffmpeg-xma\ on the PC; nfsc-build.ps1 picks them up.
set -e
commit=${1:?commit}; out=$(realpath -m "${2:?out dir}")
src=$(mktemp -d)
here=$(cd "$(dirname "$0")/.." && pwd)
git -C "$src" init -q
git -C "$src" remote add origin https://github.com/FFmpeg/FFmpeg
git -C "$src" fetch -q --shallow-since="$(date -d '-60 days' +%F)" origin master
git -C "$src" checkout -q "$commit"
git -C "$src" apply "$here/patches/ffmpeg/xma-one-stream.patch"
cd "$src"
./configure --target-os=mingw32 --arch=x86_64 --cross-prefix=x86_64-w64-mingw32- --prefix="$out" \
  --enable-shared --disable-static --disable-everything --enable-decoder=xma2 --disable-programs \
  --disable-doc --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale \
  --disable-swresample --disable-network --disable-autodetect --enable-w32threads \
  --extra-ldflags="-static-libgcc -static"
make -j"$(nproc)"
make install
echo "DLLs in $out/bin"
