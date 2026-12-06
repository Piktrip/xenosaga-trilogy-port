#!/bin/bash
# Packs the trilogy AppImage: the launcher, xenosaga1 (Episode I), xenosaga2
# (Episode II), xenosaga3 (Episode III), one 32-bit runtime for all of them and a 64-bit ffmpeg.
#
#   scripts/make_appimage.sh [--personal]
#
# Default (release): no game data at all. The games' retail pieces (VU
# microcode) are read from the player's disc at start-up, and the Event
# Theatre preview pictures (screenshots of the game) are left out; they are an
# optional download (mods/ep1/theatre.pak). scripts/check_no_game_data.sh runs
# at the end and the build fails if it finds bytes of the game's programs.
# --personal also packs theatre.pak (for your own machines; don't publish it).
# LANG_PACKS=<folder> also packs the language packs in it (see README, Languages).
#
# Needs: games/ep1, games/ep2 and games/ep3 /build-pc/xenosaga built
# (scripts/update.sh), appimagetool (APPIMAGETOOL) and the runtime (RUNTIME).
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
PERSONAL=
[ "${1:-}" = "--personal" ] && PERSONAL=1
APPDIR="$ROOT/build/AppDir"
OUT="${OUT:-$ROOT/dist}"
TOOL="${APPIMAGETOOL:-$(command -v appimagetool || echo "$HOME/xsg-i-decomp/build-pc/tools/appimagetool-x86_64.AppImage")}"
RUNTIME="${RUNTIME:-$HOME/xsg-i-decomp/build-pc/tools/runtime-x86_64}"
VER="$(cat VERSION)-$(git rev-parse --short HEAD 2>/dev/null || echo dev)"
NAME="Xenosaga-Trilogy-$VER${PERSONAL:+-personal}-x86_64.AppImage"
EP1=games/ep1/build-pc/xenosaga
EP2=games/ep2/build-pc/xenosaga
EP3=games/ep3/build-pc/xenosaga

for b in $EP1 $EP2 $EP3; do [ -x "$b" ] || { echo "missing $b: run scripts/update.sh first" >&2; exit 1; }; done
for g in ep1 ep2 ep3; do
    if grep -q '__attribute__((aligned(16))) = {' games/$g/build-pc/ovl/ps2_data.c; then
        echo "games/$g was built by the old link glue (retail bytes in ps2_data.c)" >&2; exit 1
    fi
done
XL_ASSET="$NAME" launcher/build.sh >/dev/null
rm -rf "${APPDIR:?}"
mkdir -p "$APPDIR"/{lib32,lib64,usr/bin,usr/libexec/xenosaga-pc,usr/share/xenosaga-pc,usr/share/doc/xenosaga-pc} "$OUT"

copy_deps() {        # <dest> <exclude-regex> <file>...
    local dest=$1 skip=$2; shift 2
    ldd "$@" 2>/dev/null | awk '/=> \//{print $3} /^\t\/.*ld-linux/{print $1}' | sort -u | while read -r lib; do
        [[ "$(basename "$lib")" =~ $skip ]] && continue
        cp -Ln "$lib" "$dest/" 2>/dev/null || true
    done
}
# never bundled: the GL/Vulkan/driver stack must match the host's driver
DRIVER='^(libGL|libGLX|libEGL|libGLdispatch|libOpenGL|libvulkan|libnvidia|libcuda|libOpenCL|libdrm|libgbm|libva|libvdpau)'

# ---- the launcher and the games (32-bit) ----
cp build/launcher/xenosaga-launcher "$APPDIR/usr/bin/"
cp $EP1 "$APPDIR/usr/bin/xenosaga1"
cp $EP2 "$APPDIR/usr/bin/xenosaga2"
cp $EP3 "$APPDIR/usr/bin/xenosaga3"
# --strip-debug keeps the symbol table: check_no_game_data.sh names what it finds
strip --strip-debug "$APPDIR"/usr/bin/*
SDL_EXTRA=(libSDL3.so.0 libX11.so.6 libX11-xcb.so.1 libxcb.so.1 libXext.so.6 libXcursor.so.1 libXi.so.6 libXfixes.so.3
           libXrandr.so.2 libXss.so.1 libXinerama.so.1 libXrender.so.1 libXtst.so.6 libXau.so.6 libXdmcp.so.6
           libxkbcommon.so.0 libwayland-client.so.0 libwayland-egl.so.1 libwayland-cursor.so.0
           libpulse.so.0 libpulse-simple.so.0 libasound.so.2 libudev.so.1 libdbus-1.so.3)
files=("$APPDIR"/usr/bin/*)
for l in "${SDL_EXTRA[@]}"; do [ -e "/usr/lib32/$l" ] && files+=("/usr/lib32/$l"); done
copy_deps "$APPDIR/lib32" "$DRIVER" "${files[@]}"
for l in "${SDL_EXTRA[@]}"; do [ -e "/usr/lib32/$l" ] && cp -Ln "/usr/lib32/$l" "$APPDIR/lib32/" 2>/dev/null || true; done
cp -L /usr/lib32/ld-linux.so.2 "$APPDIR/lib32/ld-linux.so.2"

# ---- ffmpeg / ffprobe (movie conversion), bsdtar (libarchive: add-on
# packs, .zip and .7z) and curl (update check and downloads), 64-bit with their own glibc and loader ----
cp /usr/bin/ffmpeg /usr/bin/ffprobe /usr/bin/bsdtar /usr/bin/curl "$APPDIR/lib64/"
copy_deps "$APPDIR/lib64" '^(libGL|libGLX|libEGL|libvulkan|libnvidia|libcuda|libOpenCL)' /usr/bin/ffmpeg /usr/bin/ffprobe /usr/bin/bsdtar /usr/bin/curl
cp -L /usr/lib64/ld-linux-x86-64.so.2 "$APPDIR/lib64/ld-linux-x86-64.so.2"
for t in ffmpeg ffprobe bsdtar curl; do
    cat > "$APPDIR/usr/libexec/xenosaga-pc/$t" <<EOS
#!/bin/sh
d="\$(dirname "\$(readlink -f "\$0")")/../../../lib64"
exec "\$d/ld-linux-x86-64.so.2" --library-path "\$d" "\$d/$t" "\$@"
EOS
    chmod +x "$APPDIR/usr/libexec/xenosaga-pc/$t"
done

# ---- data that is ours, docs, licenses ----
cp games/ep1/pc/data/theatre_names.txt "$APPDIR/usr/share/xenosaga-pc/"
[ -f games/ep2/pc/data/theatre_names.txt ] && cp games/ep2/pc/data/theatre_names.txt "$APPDIR/usr/share/xenosaga-pc/theatre_names_ep2.txt"
# Episode II HD packs: hashes the known packs must not replace (read by
# xenosaga2 before <textures>/ignore.txt; without it SLUS-20892 packs draw white text)
[ -f games/ep2/pc/data/hdtex_ignore.txt ] && cp games/ep2/pc/data/hdtex_ignore.txt "$APPDIR/usr/share/xenosaga-pc/"
[ -n "$PERSONAL" ] && cp games/ep1/pc/data/theatre.pak "$APPDIR/usr/share/xenosaga-pc/"
# language packs (agent2translate's `a2t pack`; no game data, checked below with
# everything else): LANG_PACKS=<folder with one folder per pack>. The PS2
# program patches (ps2/) are for disc images and stay out.
if [ -n "${LANG_PACKS:-}" ]; then
    for pk in "$LANG_PACKS"/*/; do
        [ -f "$pk/language.json" ] || continue
        dst="$APPDIR/usr/share/xenosaga-pc/lang/$(basename "$pk")"
        mkdir -p "$dst"
        cp -r "$pk"/language.json "$pk"/strings.json "$pk"/files "$dst/"
        for f in movies.json README.txt font; do
            [ -e "$pk/$f" ] && cp -r "$pk/$f" "$dst/"
        done
    done
fi
cp /usr/share/licenses/noto-fonts/LICENSE "$APPDIR/usr/share/doc/xenosaga-pc/NotoSans-LICENSE.txt" 2>/dev/null || true
cp /usr/share/licenses/libarchive/BSD-2-Clause.txt "$APPDIR/usr/share/doc/xenosaga-pc/libarchive-LICENSE.txt" 2>/dev/null || true
cp /usr/share/licenses/curl/COPYING "$APPDIR/usr/share/doc/xenosaga-pc/curl-LICENSE.txt" 2>/dev/null || true
cp THIRD-PARTY.md "$APPDIR/usr/share/doc/xenosaga-pc/"
# every bundled binary with the distribution package it came from, its version
# and licence; the licence texts those packages use
if command -v pacman >/dev/null 2>&1; then
    {
        echo "Bundled third-party files (built $(date -u +%Y-%m-%d) on Arch Linux; sources: https://archlinux.org/packages/)"
        echo
        for f in "$APPDIR"/lib32/* "$APPDIR"/lib64/*; do
            b="$(basename "$f")"
            if [[ "$f" == */lib64/* ]]; then
                src="$(command -v "$b" 2>/dev/null || find /usr/lib -maxdepth 2 -name "$b" -print -quit 2>/dev/null || true)"
            else
                src="$(find /usr/lib32 -maxdepth 2 -name "$b" -print -quit 2>/dev/null || true)"
            fi
            pkg="$( { [ -n "$src" ] && pacman -Qoq "$src" 2>/dev/null; } | head -n 1 || true)"
            if [ -z "$pkg" ]; then echo "$b: (package not found)"; continue; fi
            ver="$(pacman -Q "$pkg" | cut -d' ' -f2)"
            lic="$(LC_ALL=C pacman -Qi "$pkg" | sed -n 's/^Licenses *: //p' | tr -s ' ')"
            echo "$b: $pkg $ver ($lic)"
        done | sort -t: -k2 | uniq
    } > "$APPDIR/usr/share/doc/xenosaga-pc/THIRD-PARTY-BUNDLED.txt"
fi
mkdir -p "$APPDIR/usr/share/doc/xenosaga-pc/licenses"
for l in GPL-2.0-only GPL-2.0-or-later GPL-3.0-only GPL-3.0-or-later LGPL-2.1-only LGPL-2.1-or-later LGPL-3.0-only LGPL-3.0-or-later; do
    cp "/usr/share/licenses/spdx/$l.txt" "$APPDIR/usr/share/doc/xenosaga-pc/licenses/" 2>/dev/null || true
done
cp README.md "$APPDIR/usr/share/doc/xenosaga-pc/"
{
    echo "xenosaga-pc $VER"
    for g in ep1 ep2 ep3; do echo "$g: $(git -C games/$g rev-parse --abbrev-ref HEAD) $(git -C games/$g rev-parse --short HEAD)"; done
} > "$APPDIR/usr/share/doc/xenosaga-pc/VERSION.txt"

# ---- AppRun, desktop entry, icon ----
cp appimage/AppRun "$APPDIR/AppRun"; chmod +x "$APPDIR/AppRun"
# RecompLauncher reads its setup (the discs, saves, settings) from
# /recomplauncher.json inside the AppImage, so every release carries it.
cp recomplauncher.json "$APPDIR/recomplauncher.json"
cat > "$APPDIR/xenosaga-trilogy.desktop" <<EOS
[Desktop Entry]
Type=Application
Name=Xenosaga Trilogy (PC ports)
Exec=xenosaga-launcher
Icon=xenosaga-trilogy
Categories=Game;
Terminal=false
EOS
python3 - "$APPDIR/xenosaga-trilogy.png" <<'EOS'
import struct, sys, zlib
w = h = 256
rows = b"".join(b"\x00" + bytes((30 + y // 4, 40 + y // 3, 90 + y // 2, 255)) * w for y in range(h))
def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
open(sys.argv[1], "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                              + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))
EOS

if [ -z "$PERSONAL" ]; then
    scripts/check_no_game_data.sh "$APPDIR"
fi
echo "AppDir: $(du -sh "$APPDIR" | cut -f1), $(ls "$APPDIR/lib32" | wc -l) 32-bit libs"
ARCH=x86_64 "$TOOL" --runtime-file "$RUNTIME" --comp zstd "$APPDIR" "$OUT/$NAME" >/dev/null
ls -la "$OUT/$NAME"
