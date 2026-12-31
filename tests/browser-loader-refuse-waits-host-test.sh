#!/bin/sh
# Checks that a thread that waits for a request it made to be called back
# stops waiting when its loader client refuses waits (a worker asked to end
# while its server is silent), before or during the wait.  Links the engine
# objects of the Linux build.
# Last line: browser-loader-refuse-waits-host-test: PASS or FAIL.
#   sh tests/browser-loader-refuse-waits-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
work=${1:-$root/build/tmp/browser-loader-refuse-waits}
name=browser-loader-refuse-waits-host-test
. ./tests/browser-host-heap.sh
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

# The objects of the engine's library, as its build lists them.
# WebGL's and WebGPU's objects are left out: they need EGL or a GPU.  bind/webgl-none.c and webgpu-none.c answer what the others ask of them.
objects=$(ZEDBSD_DIRECT_PYTHON=1 TMPDIR="$root/build/tmp" \
    make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile \
    MIKUSCAPE_LINUX_BUILD="$build" "$build/lib/libbrowser.so" |
    grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vE '/webgl/|/bind/webg(l|pu)(-[a-z]+)?\.o$')
[ -n "$objects" ] || { echo "$name: FAIL (objects)"; exit 1; }
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

# shellcheck disable=SC2086 # The lists are split on purpose.
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
    tests/browser-loader-refuse-waits-host-test.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$build/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 \
    -Wl,-rpath,"$root/$build/lib" -Wl,-rpath-link,"$build/lib" \
    -lm -ldl -lpthread -o "$work/test" 2>"$work/link.log" || {
	echo "$name: FAIL (build, see $work/link.log)"
	exit 1
}
if timeout 60 "$work/test"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
