#!/bin/bash
# Builds the trilogy launcher: build/xenosaga-launcher (32-bit like the games,
# so the AppImage's one 32-bit SDL2 serves all of them). The font atlas is
# baked from Noto Sans (FONT / FONT_BOLD override) with Pillow.
set -euo pipefail
cd "$(dirname "$0")"
OUT="${OUT:-../build/launcher}"
FONT="${FONT:-/usr/share/fonts/noto/NotoSans-Regular.ttf}"
FONT_BOLD="${FONT_BOLD:-/usr/share/fonts/noto/NotoSans-Bold.ttf}"
mkdir -p "$OUT"
CFLAGS=(-m32 -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-format-truncation
        -D_FILE_OFFSET_BITS=64 $(PKG_CONFIG_PATH=/usr/lib32/pkgconfig pkg-config --cflags sdl2))
# this build's version and release file name: the update check compares them
# with GitHub's releases (make_appimage.sh passes the real file name)
VER="${XL_VERSION:-$(cat ../VERSION 2>/dev/null || echo 0.0.0)}"
ASSET="${XL_ASSET:-Xenosaga-Trilogy-$VER-$(git rev-parse --short HEAD 2>/dev/null || echo dev)-x86_64.AppImage}"
CFLAGS+=(-DXL_VERSION="\"$VER\"" -DXL_ASSET="\"$ASSET\"")
LIBS=($(PKG_CONFIG_PATH=/usr/lib32/pkgconfig pkg-config --libs sdl2) -lm -lpthread)
if [ ! -f "$OUT/font_atlas.h" ] || [ mkfont.py -nt "$OUT/font_atlas.h" ]; then
    python3 mkfont.py "$FONT" "$FONT_BOLD" "$OUT/font_atlas.h" 64
fi
"${CC:-gcc}" "${CFLAGS[@]}" -I"$OUT" -I. -o "$OUT/xenosaga-launcher" launcher.c disc.c langpack.c convert.c addons.c mcimport.c update.c lplat_posix.c "${LIBS[@]}"
echo "$OUT/xenosaga-launcher"
