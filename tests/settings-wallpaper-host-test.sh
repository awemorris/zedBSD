#!/bin/sh
# Self-contained host test for Settings' Wallpaper page and background loader.
#
# Builds Settings' host renderer with KEILAND_DATADIR pointing at a temporary
# folder containing PNG and JPEG wallpapers plus one invalid file, renders the
# Wallpaper page, and verifies loader ordering, decode results, and completion.
#
#   sh tests/settings-wallpaper-host-test.sh [OUTPUT]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
base="${1:-$top/build/tmp/settings-wallpaper-host}"
mkdir -p "$base"
out="$(mktemp -d "$base/run-XXXXXX")"
data="$out/data"
mkdir -p "$data/keiland/wallpapers" "$out/home"

# The default is a JPEG under the name wallpaper.png, as the image has it.
ln -s "$top/userland/desktop/wallpapers/Tokyo-Morning.jpg" "$data/keiland/wallpaper.png"
ln -s "$top/userland/desktop/wallpapers/Tokyo-Morning.jpg" "$data/keiland/wallpapers/Tokyo-Morning.jpg"
ln -s "$top/userland/desktop/wallpapers/Birch-Lake.png" "$data/keiland/wallpapers/Birch-Lake.png"
ln -s "$top/userland/desktop/wallpapers/Tokyo-Dawn.jpg" "$data/keiland/wallpapers/Tokyo-Dawn.jpg"
printf 'not a picture\n' > "$data/keiland/wallpapers/Broken.png"

EXTRA_CFLAGS="-DKEILAND_DATADIR=\"$data\"" sh tests/settings-host-build.sh "$out/build" > "$out/build.log" 2>&1 || {
	cat "$out/build.log" >&2
	echo "settings-wallpaper-host-test: FAIL (build)"
	exit 1
}

status=0
ASAN_OPTIONS=detect_leaks=0 HOST_HOME="$out/home" timeout 60 \
	"$out/build/settings-render" --page=wallpaper "draw=$out/page.ppm" \
	> "$out/stdout.log" 2> "$out/log" || status=1

grep 'LOOK' "$out/log" || true
fail() { echo "settings-wallpaper-host-test: FAIL: $1"; exit 1; }
[ "$status" -eq 0 ] || fail "settings-render exited with an error"
grep -q 'ZSETTINGS LOOK pictures count=4$' "$out/log" || fail "did not list the default once and the three others"
started=$(grep -n 'ZSETTINGS LOOK loader started count=4$' "$out/log" | head -1 | cut -d: -f1)
first=$(grep -n 'ZSETTINGS LOOK picture path=' "$out/log" | head -1 | cut -d: -f1)
[ -n "$started" ] || fail "loader did not start"
[ -n "$first" ] || fail "no picture loaded"
[ "$started" -lt "$first" ] || fail "picture loaded before loader started"
[ "$(grep -c 'ZSETTINGS LOOK picture path=.* error=0 ' "$out/log")" -eq 3 ] || fail "three valid pictures did not decode"
grep -q 'ZSETTINGS LOOK picture path=.*/Broken.png error=22 ' "$out/log" || fail "broken file did not report EINVAL"
grep -q 'ZSETTINGS LOOK pictures ready count=4$' "$out/log" || fail "loader did not finish"
! grep -q 'ZSETTINGS LOOK picture path=.*/wallpapers/Tokyo-Morning.jpg ' "$out/log" || fail "the default's copy is listed again"
[ -s "$out/page.ppm" ] || fail "no output frame"

echo "settings-wallpaper-host-test: PASS"
