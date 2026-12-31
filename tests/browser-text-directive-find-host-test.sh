#!/bin/sh
# Checks the reading of text directives (valid and invalid forms, percent escapes) and the looking for them in a text
# without a document: word bounds, prefix, start, end and suffix, blocks that part the text, and Japanese text.  Builds
# tests/browser-text-directive-find-host-test.c with the engine's objects.
# Last line: browser-text-directive-find-host-test: PASS or FAIL.
#   sh tests/browser-text-directive-find-host-test.sh [WORK_DIR]
# BUILD is the engine's build directory (build/browser-linux).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-text-directive-find-host-test
build=${BUILD:-build/browser-linux}
work=${1:-$root/build/tmp/browser-text-directive-find}
mkdir -p "$work" || exit 1
export TMPDIR="$work" HOME="$work/home" XDG_DATA_HOME="$work/home/data" XDG_CACHE_HOME="$work/home/cache" XDG_CONFIG_HOME="$work/home/config"
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$HOME" || exit 1
make -f apps/browser/linux/Makefile -j3 MIKUSCAPE_LINUX_BUILD="$build" browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $work/make.log)"; exit 1; }

# The engine's objects.  WebGL's and WebGPU's are left out: they need EGL or a GPU, and bind/webgl-none.c and webgpu-none.c answer what the others ask of them.
objects=$(make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" browser |
    grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vE '/webgl/|/bind/webg(l|pu)(-[a-z]+)?\.o$')
[ -n "$objects" ] || { echo "$name: FAIL (the engine's objects were not found)"; exit 1; }
. "$root/tests/browser-host-heap.sh"
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }
# The object list is split into words on purpose.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
    tests/browser-text-directive-find-host-test.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$build/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 -Wl,-rpath,"$root/$build/lib" \
    -Wl,-rpath-link,"$build/lib" -lm -ldl -lpthread -o "$work/test" 2>"$work/link.log" ||
	{ echo "$name: FAIL (build, see $work/link.log)"; exit 1; }
timeout 300 "$work/test" > "$work/c.out" 2>&1
status=$?
cat "$work/c.out"
if [ "$status" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL ($status)"
exit 1
