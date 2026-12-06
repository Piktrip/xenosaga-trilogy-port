#!/bin/bash
# Builds the trilogy launcher: build/xenosaga-launcher (32-bit like the games,
# so the AppImage's one 32-bit SDL2 serves all of them). The fonts (Inter,
# Cormorant Garamond) and the key art are packed into assets.h, which the
# launcher rasterizes and decodes at run time (third_party/stb_*.h).
set -euo pipefail
cd "$(dirname "$0")"
OUT="${OUT:-../build/launcher}"
mkdir -p "$OUT"
CFLAGS=(-m32 -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-format-truncation
        -D_FILE_OFFSET_BITS=64 $(PKG_CONFIG_PATH=/usr/lib32/pkgconfig pkg-config --cflags sdl2))
# this build's version and release file name: the update check compares them
# with GitHub's releases (make_appimage.sh passes the real file name)
VER="${XL_VERSION:-$(cat ../VERSION 2>/dev/null || echo 0.0.0)}"
ASSET="${XL_ASSET:-Xenosaga-Trilogy-$VER-$(git rev-parse --short HEAD 2>/dev/null || echo dev)-x86_64.AppImage}"
CFLAGS+=(-DXL_VERSION="\"$VER\"" -DXL_ASSET="\"$ASSET\"")
LIBS=($(PKG_CONFIG_PATH=/usr/lib32/pkgconfig pkg-config --libs sdl2) -lm -lpthread)
ASSETS=(inter=third_party/Inter-Regular.ttf inter_semi=third_party/Inter-SemiBold.ttf
        inter_bold=third_party/Inter-Bold.ttf title=third_party/CormorantGaramond-SemiBold.ttf
        art_ep1=art/ep1.jpg art_ep2=art/ep2.jpg art_ep3=art/ep3.jpg)
if [ ! -f "$OUT/assets.h" ] || [ -n "$(find mkassets.py third_party art -newer "$OUT/assets.h" -print -quit)" ]; then
    python3 mkassets.py "$OUT/assets.h" "${ASSETS[@]}"
fi
"${CC:-gcc}" "${CFLAGS[@]}" -I"$OUT" -I. -o "$OUT/xenosaga-launcher" launcher.c disc.c convert.c addons.c mcimport.c update.c lplat_posix.c "${LIBS[@]}"
echo "$OUT/xenosaga-launcher"
