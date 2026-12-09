#!/bin/bash
# One command to refresh the trilogy AppImage from your latest Episode I/II/III work:
#
#   scripts/update.sh [--no-merge] [--personal] [ep1|ep2|ep3 ...]
#
# For each game in games.conf (or only the ones named):
#   1. merges the followed branch (e.g. pc-integration) into games/<ep>'s
#      trilogy-<ep> branch (a worktree of that repository; created on first run),
#   2. reconfigures and builds the PC port (ninja),
# then packs dist/Xenosaga-Trilogy-<version>-x86_64.AppImage, which runs the
# no-game-data check (release builds), and copies it to $DEST if set.
# A merge conflict stops the script: resolve it in games/<ep> and run again.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT="$PWD"
MERGE=1 PERSONAL= ONLY=()
for a in "$@"; do
    case "$a" in
    --no-merge) MERGE= ;;
    --personal) PERSONAL=--personal ;;
    ep*) ONLY+=("$a") ;;
    *) echo "usage: scripts/update.sh [--no-merge] [--personal] [ep1|ep2|ep3 ...]" >&2; exit 2 ;;
    esac
done
GIT=(git -c user.name="${GIT_AUTHOR_NAME:-xenosaga-pc}" -c user.email="${GIT_AUTHOR_EMAIL:-xenosaga-pc@localhost}")

grep -v '^\s*#' games.conf | while read -r ep repo branch ps2build; do
    [ -n "$ep" ] || continue
    if [ ${#ONLY[@]} -gt 0 ] && [[ ! " ${ONLY[*]} " =~ " $ep " ]]; then continue; fi
    repo="${repo/#\~/$HOME}" ps2build="${ps2build/#\~/$HOME}"
    dir="games/$ep"
    echo "== $ep: $repo ($branch)"
    if [ ! -e "$dir/.git" ]; then
        git -C "$repo" worktree add -b "trilogy-$ep" "$ROOT/$dir" "$branch"
    fi
    [ -e "$dir/build" ] || ln -s "$ps2build" "$dir/build"
    if [ -n "$MERGE" ]; then
        "${GIT[@]}" -C "$dir" merge --no-edit "$branch"
    fi
    (cd "$dir" && python3 pc/configure.py >/dev/null && nice ninja -f build-pc/build.ninja | tail -n 1)
done

scripts/make_appimage.sh $PERSONAL
if [ -n "${DEST:-}" ]; then
    mkdir -p "$DEST"
    cp -v "$(ls -t dist/*.AppImage | head -n 1)" "$DEST/"
fi
