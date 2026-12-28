#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-view-filter-wake-host-test.c against it on lavapipe, from the
# top of the tree: a drawing that could not give every filtered box its filter
# asks to be drawn again, and the asking ends.  Last line: PASS or FAIL.
#   sh tests/browser-view-filter-wake-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-view-filter-wake}
mkdir -p "$out"
compiler=${CC:-cc}
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j4 CC="$compiler" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
icd=/usr/share/vulkan/icd.d/lvp_icd.json
[ -f "$icd" ] || { echo "FAIL (lavapipe is missing: $icd)"; exit 1; }
VK_DRIVER_FILES=$icd
export VK_DRIVER_FILES
$compiler -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-view-filter-wake-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread -lm \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 600 "$out/test" "$out"
