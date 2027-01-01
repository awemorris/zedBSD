#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile) and runs
# tests/browser-scroll-page-mark-host-test.c against it, from the top of
# the tree.  The drawing on a GPU is checked on lavapipe (VK_DRIVER_FILES).
# Last line: PASS or FAIL.
#   sh tests/browser-scroll-page-mark-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-scroll-page-mark}
mkdir -p "$out"
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j4 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-scroll-page-mark-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
icd=/usr/share/vulkan/icd.d/lvp_icd.json
[ -f "$icd" ] || { echo "FAIL (lavapipe is missing: $icd)"; exit 1; }
VK_DRIVER_FILES=$icd timeout 120 "$out/test" "$out"
