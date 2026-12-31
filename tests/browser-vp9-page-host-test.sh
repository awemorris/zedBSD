#!/bin/sh
# Builds the Linux browser twice and runs tests/browser-vp9-page-host-test.py
# on a headless weston.
#
#   sh tests/browser-vp9-page-host-test.sh [OUTDIR]
#
# "plain" is the Linux build as it is: its libmedia has no VP9 decoder.
# "fake" is the same build with libmedia's Vulkan Video runtime replaced by
# tests/browser-vp9-fake-runtime.c, the H.264 and VP9 back ends compiled with
# the tree's Vulkan headers to agree with it, and libbrowser's page/media.c
# compiled to ask the hardware without BROWSER_VP9, as zedBSD's build does;
# only libbrowser.so is linked again.  The last line is `browser-vp9-page-host-test: PASS (N checks)`
# or FAIL; exits 2 if it cannot build.  Needs weston and ffmpeg (libvpx-vp9,
# libopus, libx264).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/browser-vp9-page-host-test}
name=browser-vp9-page-host-test
MK=apps/browser/linux/Makefile
mkdir -p "$OUT/include" "$ROOT/build/tmp" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
TMPDIR=${TMPDIR:-$ROOT/build/tmp}
export TMPDIR
# The tree's Vulkan headers, in a directory of their own so that the C
# library's do not hide the host's.
if [ ! -e "$OUT/include/vulkan" ]; then
	ln -s "$ROOT/include/libc/vulkan" "$OUT/include/vulkan" || exit 2
fi
cd "$ROOT" || exit 2

# build DIR: the browser into DIR.
build() {
	timeout 3000 make -j3 -f $MK MIKUSCAPE_LINUX_BUILD="$1" browser >"$1.log" 2>&1 ||
		{ echo "$name: FAIL (build, see $1.log)"; exit 2; }
}

# replace SOURCE BY: SOURCE's object of the fake build compiled from BY with
# the tree's Vulkan headers, with the command make would compile SOURCE with.
replace() {
	object=$OUT/fake/obj/${1%.c}.o
	command=$(make -n -W "$1" -f $MK MIKUSCAPE_LINUX_BUILD="$OUT/fake" "$object" |
		grep -E "^[a-z-]+ .* -c $1 -o ")
	[ -n "$command" ] || { echo "$name: FAIL (no compile command for $1)"; exit 2; }
	command=$(printf '%s\n' "$command" | sed "s| -c $1 | -c $2 |")
	compiler=${command%% *}
	timeout 600 sh -c "$compiler -I\"$OUT/include\" ${command#* } -idirafter include" ||
		{ echo "$name: FAIL (compile $2)"; exit 2; }
}

build "$OUT/plain"
build "$OUT/fake"
M=userland/desktop/libmedia
replace $M/video/vkvideo-runtime.c tests/browser-vp9-fake-runtime.c
replace $M/h264/vkvideo.c $M/h264/vkvideo.c
replace $M/vp9/vkvideo-vp9.c $M/vp9/vkvideo-vp9.c
# A copy of page/media.c whose build asks the hardware by default.
default_on="$OUT/media-default-on.c"
sed 's/^\(#define MEDIA_VP9_DEFAULT[[:space:]]*\)0$/\11/' userland/desktop/libbrowser/page/media.c >"$default_on" || exit 2
[ "$(grep -c '^#define MEDIA_VP9_DEFAULT[[:space:]]*1$' "$default_on")" = 2 ] ||
	{ echo "$name: FAIL (MEDIA_VP9_DEFAULT not found)"; exit 2; }
replace userland/desktop/libbrowser/page/media.c "$default_on"
build "$OUT/fake"

timeout 900 /usr/bin/python3 tests/browser-vp9-page-host-test.py --plain "$OUT/plain/bin/browser" \
	--fake "$OUT/fake/bin/browser" --out "$OUT/run"
