#!/usr/bin/env bash
# Prepare the matching OBS DLL, headers and static USB library for MinGW.
set -euo pipefail
dest=${1:?usage: windows-deps.sh path/to/windows-build/deps [x64|arm64]}
arch=${2:-x64}
case "$arch" in
    x64)   obs_hash=18a68c325adbda6f6082d5281021a8d1e35a6432842800618e8690b71925c107 ;;
    arm64) obs_hash=be4796536a182f2c04c719b6edd7aa704ea4c083d5e511913d380ccfea00facf ;;
    *) echo "Unsupported Windows architecture: $arch" >&2; exit 2 ;;
esac
obs_zip="OBS-Studio-33.0.3-Windows-$arch.zip"
mkdir -p "$dest"
cd "$dest"

fetch() {
    local name=$1 digest=$2 url=$3
    if [[ ! -f "$name" ]]; then
        curl -q -fsSL --retry 3 "$url" -o "$name.part"
        printf '%s  %s\n' "$digest" "$name.part" | sha256sum -c -
        mv "$name.part" "$name"
    else
        printf '%s  %s\n' "$digest" "$name" | sha256sum -c -
    fi
}

fetch obs-src.tar.gz b0eff217a972e1dd9951ce24d66595c723dde847461b16de07eb33d75ec34659 \
    https://codeload.github.com/obsproject/obs-studio/tar.gz/refs/tags/33.0.3
fetch "$obs_zip" "$obs_hash" "https://github.com/obsproject/obs-studio/releases/download/33.0.3/$obs_zip"
fetch simde-src.tar.gz ed2a3268658f2f2a9b5367628a85ccd4cf9516460ed8604eed369653d49b25fb \
    https://codeload.github.com/simd-everywhere/simde/tar.gz/refs/tags/v0.8.2
fetch libusb-1.0.30.tar.bz2 fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf \
    https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2

tar -xzf obs-src.tar.gz --strip-components=1 obs-studio-33.0.3/libobs
tar -xzf simde-src.tar.gz --strip-components=1 simde-0.8.2/simde
printf '#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n' > obsconfig.h
unzip -oq "$obs_zip" bin/64bit/obs.dll
if [[ "$arch" == arm64 ]]; then
    # The upstream ARM64 .lib uses MSVC whole-program optimization.
    # Build regular ARM64 COFF objects with the plugin's LLVM-MinGW toolchain.
    tar -xjf libusb-1.0.30.tar.bz2
    (
        cd libusb-1.0.30
        CC=aarch64-w64-mingw32-clang ./configure --host=aarch64-w64-mingw32 \
            --disable-shared --enable-static
        make -C libusb
    )
    mkdir -p usb/include usb/arm64
    cp libusb-1.0.30/libusb/.libs/libusb-1.0.a usb/arm64/
    cp libusb-1.0.30/libusb/libusb.h usb/include/
    cp libusb-1.0.30/COPYING usb/
else
    fetch libusb-1.0.30.7z 7fb1dfec805b97983763d7d0ae244320da12add1003d4249c96cc4d586398c79 \
        https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.7z
    7z x -y -ousb libusb-1.0.30.7z include/libusb.h MinGW64/static/libusb-1.0.a >/dev/null
    tar -xjf libusb-1.0.30.tar.bz2 --strip-components=1 -C usb libusb-1.0.30/COPYING
fi
printf '%s\n' "$arch" > windows-arch
