#!/bin/sh
# Builds the browser engine for the Linux host (apps/browser/linux/Makefile),
# links tests/browser-control-undo-frame-host-test.c with the engine's objects
# and runs it, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/browser-control-undo-frame-host-test.sh [OUT_DIR]
# BUILD is the engine's build directory (build/browser-linux); SANITIZE=address
# builds with the sanitizer (give it a build directory of its own).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-control-undo-frame}
build=${BUILD:-build/browser-linux}
sanitize=${SANITIZE:-}
mkdir -p "$out"
case $out in
/*) ;;
*) out=$PWD/$out ;;
esac
make -f apps/browser/linux/Makefile -j2 CC="${CC:-clang}" MIKUSCAPE_LINUX_BUILD="$build" \
    MIKUSCAPE_LINUX_SANITIZE="$sanitize" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (engine build, see $out/make.log)"; exit 1; }
extra=
if [ -n "$sanitize" ]; then
	extra="-fsanitize=$sanitize -fno-omit-frame-pointer"
	case $(${CC:-clang} --version | head -n 1) in
	*clang*)
		# The shared runtime, which the engine's objects need, is beside the compiler.
		extra="$extra -shared-libsan"
		runtime=$(${CC:-clang} -print-file-name="libclang_rt.$([ "$sanitize" = address ] && echo asan || echo "$sanitize")-$(uname -m).so")
		export LD_LIBRARY_PATH="$(dirname -- "$runtime")"
		;;
	esac
	# The leaks of the libraries the engine links are not what this test is about.
	export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"
fi
# The objects libbrowser.so is linked from, as the Makefile's own link command names them.
# WebGL's and WebGPU's objects are left out: they need EGL or a GPU.  bind/webgl-none.c and webgpu-none.c answer what the others ask of them.
objects=$(make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile CC="${CC:-clang}" \
    MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" browser |
    grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vE '/webgl/|/bind/webg(l|pu)(-[a-z]+)?\.o$')
[ -n "$objects" ] || { echo "FAIL (the engine's objects were not found)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "FAIL (heap)"; exit 1; }
# The object list is split into words on purpose.
${CC:-clang} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $extra $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
    tests/browser-control-undo-frame-host-test.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$build/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 -Wl,-rpath,"$PWD/$build/lib" \
    -Wl,-rpath-link,"$build/lib" -lm -ldl -lpthread -o "$out/test" 2>"$out/link.log" ||
	{ echo "FAIL (build, see $out/link.log)"; exit 1; }
timeout 600 "$out/test" "$out"
status=$?
# A run that ended without its own last line still says it failed.
if [ "$status" -gt 1 ]; then
	echo "FAIL (the test ended with status $status)"
fi
exit "$status"
