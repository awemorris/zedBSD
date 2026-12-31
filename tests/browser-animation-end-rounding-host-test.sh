#!/bin/sh
# Checks that CSS animation delay, duration, and end times in the motion table
# and cascade match the prelude timer rounding bit-for-bit at 1-microsecond
# resolution (0.3s, 0.7s, 1.1s x 3).
# Last line: browser-animation-end-rounding-host-test: PASS or FAIL.
#   sh tests/browser-animation-end-rounding-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-animation-end-rounding.XXXXXX") || exit 1
fi
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
cc=${CC:-cc}
extra_flags=""
case "${MIKUSCAPE_LINUX_SANITIZE:-}" in
	*address*)
		extra_flags="-fsanitize=${MIKUSCAPE_LINUX_SANITIZE} -fno-omit-frame-pointer"
		case "$cc" in *clang*) extra_flags="$extra_flags -shared-libsan" ;; esac
		;;
esac
[ -d "$root/$build/obj" ] || { echo "browser-animation-end-rounding-host-test: FAIL (build)"; exit 1; }
. "$root/tests/browser-host-heap.sh"
heap_flags=$(browser_host_heap_flags "$root/$build") || { echo "browser-animation-end-rounding-host-test: FAIL (heap)"; exit 1; }
# WebGL's and WebGPU's objects are left out: they need EGL or a GPU.  bind/webgl-none.c and webgpu-none.c answer what the others ask of them.
objs=$(find "$root/$build/obj/userland/desktop/libbrowser" \
	"$root/$build/obj/userland/desktop/libmedia" \
	"$root/$build/obj/userland/desktop/libwebp" \
	"$root/$build/obj/userland/desktop/libwoff" \
	"$root/$build/obj/userland/desktop/libbrotli" \
	"$root/$build/obj/userland/desktop/mediafile" \
	"$root/$build/obj/userland/desktop/picture" \
	"$root/$build/obj/userland/desktop/website" \
	"$root/$build/obj/userland/desktop/libglesv2/glsl/module.o" \
	"$root/$build/obj/userland/desktop/libglesv2/glsl/arena.o" \
	"$root/$build/obj/userland/base" \
	"$root/$build/obj/userland/desktop/pdfhelper/protocol.o" \
	-name '*.o' ! -path '*/webgl/*' ! -path '*/bind/webgl*.o' ! -path '*/bind/webgpu*.o' 2>/dev/null | sort -u)
"$cc" -std=gnu17 -O2 -g $extra_flags $heap_flags -D_GNU_SOURCE \
	-I"$root" -I"$root/apps/keiland/include" -I"$root/$build/include" \
	-I"$root/userland/desktop/libbrowser" -I"$root/userland/desktop/browser" \
	-I"$root/userland/desktop/libmedia" \
	"$root/tests/browser-animation-end-rounding-host-test.c" \
	"$root/userland/tests/browser-threads/threads-posix.c" \
	"$root/userland/desktop/libbrowser/bind/webgl-none.c" \
	"$root/userland/desktop/libbrowser/bind/webgpu-none.c" \
	$objs \
	-L"$root/$build/lib" -Wl,-rpath,"$root/$build/lib" \
	-l:libkeiland-compat.a -l:libkeiland.so -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -lm -ldl -lpthread \
	-o "$work/test" || { echo "browser-animation-end-rounding-host-test: FAIL (link)"; exit 1; }
timeout 60 "$work/test"
