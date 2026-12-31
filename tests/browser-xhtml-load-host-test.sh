#!/bin/sh
# Checks, on the Linux host, how an XML document's load ends: its scripts run
# as it is read, and DOMContentLoaded and load wait for the caller to finish
# the load, as an HTML document's do, each heard once; a source the XML parser
# cannot read is shown as text at once.  Builds
# tests/browser-xhtml-load-host-test.c with the engine's objects and runs it.
# Last line: browser-xhtml-load-host-test: PASS or FAIL.
#   sh tests/browser-xhtml-load-host-test.sh [WORK_DIR]
# BUILD is the engine's build directory (build/browser-linux).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-xhtml-load-host-test
build=${BUILD:-build/browser-linux}
work=${1:-$PWD/build/tmp/browser-xhtml-load}
mkdir -p "$work" || exit 1
make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" MIKUSCAPE_LINUX_BUILD="$build" browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $work/make.log)"; exit 1; }

# The engine's objects, as the library links them.
# WebGL's and WebGPU's objects are left out: they need EGL or a GPU.  bind/webgl-none.c and webgpu-none.c answer what the others ask of them.
objects=$(make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" browser | grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vE '/webgl/|/bind/webg(l|pu)(-[a-z]+)?\.o$')
[ -n "$objects" ] || { echo "$name: FAIL (the engine's objects were not found)"; exit 1; }
# The heap the engine was built with.
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "browser-xhtml-load-host-test: FAIL (heap)"; exit 1; }
# The object list is split into words on purpose.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
    tests/browser-xhtml-load-host-test.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$build/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$build/lib" \
    -Wl,-rpath-link,"$build/lib" -lm -ldl -lpthread -o "$work/test" 2>"$work/link.log" ||
	{ echo "$name: FAIL (build, see $work/link.log)"; exit 1; }
if timeout 120 "$work/test"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
