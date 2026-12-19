#!/bin/sh
# Builds libbrowser for the Linux host (apps/mikuscape-linux/Makefile) and runs
# tests/browser-view-async-scroll-host-test.c against it, from the top of
# the tree.  The drawing on a GPU is checked on lavapipe (VK_DRIVER_FILES).
# With ASYNC_SCROLL_SANITIZE=1 libbrowser and the test are built with
# AddressSanitizer and UndefinedBehaviorSanitizer into their own directories
# and the GPU is left out (use CC=gcc: the host's clang has no sanitizer runtime).  Last line: PASS or FAIL.
#   sh tests/browser-view-async-scroll-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-view-async-scroll}
mkdir -p "$out"
compiler=${CC:-cc}
if [ "${ASYNC_SCROLL_SANITIZE:-0}" = 1 ]; then
	sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
	asan_build=build/mikuscape-linux-asan-$(basename -- "$compiler")
	lib=$asan_build/lib
	out=${1:-build/tmp/browser-view-async-scroll-asan}
	mkdir -p "$out"
	make -f apps/mikuscape-linux/Makefile -j4 CC="$compiler" MIKUSCAPE_LINUX_SANITIZE=address,undefined \
	    MIKUSCAPE_LINUX_BUILD=$asan_build browser >"$out/make.log" 2>&1 ||
		{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
	ASYNC_SCROLL_NO_GPU=1
	export ASYNC_SCROLL_NO_GPU
	ASAN_OPTIONS=detect_leaks=1
	export ASAN_OPTIONS
	limit=600
else
	sanitize=""
	lib=build/mikuscape-linux/lib
	make -f apps/mikuscape-linux/Makefile -j4 CC="$compiler" browser >"$out/make.log" 2>&1 ||
		{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
	icd=/usr/share/vulkan/icd.d/lvp_icd.json
	[ -f "$icd" ] || { echo "FAIL (lavapipe is missing: $icd)"; exit 1; }
	VK_DRIVER_FILES=$icd
	export VK_DRIVER_FILES
	limit=400
fi
# shellcheck disable=SC2086
$compiler -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $sanitize \
    -Iuserland/desktop/include -I. tests/browser-view-async-scroll-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread -lm \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout "$limit" "$out/test" "$out"
