#!/bin/sh
# Checks the table-driven conversion of a script's values
# (libbrowser/bind/webgpu-dictionary.c) and the custom rows of sizes, origins,
# colors and formats (webgpu-value.c): builds the browser engine for the Linux
# host (apps/browser/linux/Makefile), links
# tests/browser-webgpu-dictionary-host-test.c with the engine's objects and runs
# it as usual and with every allocation's collection moving what it may.
# Last line: browser-webgpu-dictionary-host-test: PASS or FAIL.
#   sh tests/browser-webgpu-dictionary-host-test.sh [WORK_DIR]
# BUILD is the engine's build directory (build/browser-linux, or
# build/browser-linux-sanitize with SANITIZE=address,undefined).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webgpu-dictionary-host-test}
sanitize=${SANITIZE:-}
build=${BUILD:-build/browser-linux${sanitize:+-sanitize}}
name=browser-webgpu-dictionary-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }
make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" \
    browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $work/make.log)"; exit 1; }
extra=
if [ -n "$sanitize" ]; then
	extra="-fsanitize=$sanitize -fno-omit-frame-pointer -fno-sanitize-recover=all"
	case $(${CC:-cc} --version | head -n 1) in
	*clang*)
		# The shared runtime, which the engine's objects need, is beside the compiler.
		extra="$extra -shared-libsan"
		runtime=$(${CC:-cc} -print-file-name="libclang_rt.asan-$(uname -m).so")
		export LD_LIBRARY_PATH="$(dirname -- "$runtime")"
		;;
	esac
	export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1}"
	export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1}"
fi
# The objects libbrowser.so is linked from, as the Makefile's own link command names them.
# WebGL's and WebGPU's objects are left out (they need EGL or the GPU) but for the dictionary's and the values': bind/webgl-none.c and webgpu-none.c answer for them.
objects=$(make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" browser |
    grep -- '-soname,libbrowser.so' | tr ' ' '\n' | grep '\.o$' | grep -vP '/webgl/|/bind/webgl(-[a-z]+)?\.o$|/bind/webgpu(?!-dictionary|-value)[a-z-]*\.o$')
[ -n "$objects" ] || { echo "$name: FAIL (the engine's objects were not found)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }
# The object list is split into words on purpose.
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $extra $heap_flags \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
    tests/browser-webgpu-dictionary-host-test.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$build/lib" -ltruetype -ljpeg -lpng -lz -lgif -lzed-egl -lzed-gles -l:libvulkan.so.1 -Wl,-rpath,"$root/$build/lib" \
    -Wl,-rpath-link,"$build/lib" -lm -ldl -lpthread -o "$work/test" 2>"$work/link.log" ||
	{ echo "$name: FAIL (build, see $work/link.log)"; exit 1; }
result=0
for mode in "${VM_GC_MOVE:-0} ${VM_GC_BODIES:-0}" "1 1"; do
	set -- $mode
	echo "== VM_GC_MOVE=$1 VM_GC_BODIES=$2"
	VM_GC_MOVE=$1 VM_GC_BODIES=$2 timeout 900 "$work/test"
	status=$?
	[ "$status" -eq 0 ] || result=$status
done
if [ "$result" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
