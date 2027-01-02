#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-paint-parts-host-test.c against it, from the top of the
# tree: with every step painted whole (the pictures are written), as it is
# (the pictures are compared), and with each scene made again compared with
# the page painted whole.  Last line: PASS or FAIL.
#   sh tests/browser-paint-parts-host-test.sh [BUILD_DIR [SEEDS [FIRST]]]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-paint-parts}
seeds=${2:-12}
first=${3:-1}
mkdir -p "$out/home"
compiler=${CC:-cc}
lib=${BROWSER_LIB:-build/browser-linux/lib}
if [ -z "${BROWSER_LIB:-}" ]; then
	make -f apps/browser/linux/Makefile -j3 CC="$compiler" browser >"$out/make.log" 2>&1 ||
		{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
fi
$compiler -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-paint-parts-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread -lm \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
home=$(cd "$out/home" && pwd)
run() {
	timeout 900 env HOME="$home" XDG_DATA_HOME="$home" XDG_CONFIG_HOME="$home" XDG_CACHE_HOME="$home" "$@"
}
run BROWSER_LAYOUT_CACHE=off BROWSER_PAINT_FOLLOW=off "$out/test" "$out" off "$seeds" "$first" || { echo "FAIL"; exit 1; }
run "$out/test" "$out" on "$seeds" "$first" || { echo "FAIL"; exit 1; }
run BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 "$out/test" "$out" verify "$seeds" "$first" 2>"$out/verify.log" || { echo "FAIL"; exit 1; }
if ! grep -q ' scenes=[1-9]' "$out/verify.log"; then
	echo "FAIL (no scene was compared, see $out/verify.log)"
	exit 1
fi
if grep -q ' mismatch ' "$out/verify.log"; then
	grep ' mismatch ' "$out/verify.log" | head -3
	echo "FAIL (a scene made again differs from the page painted whole)"
	exit 1
fi
echo PASS
