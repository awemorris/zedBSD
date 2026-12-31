#!/bin/sh
# Checks the life of the memory of WebGPU buffers' mappings (libbrowser/bind/webgpu-buffer.c) with the software Vulkan
# of Mesa: builds the browser engine for the Linux host (apps/browser/linux/Makefile), links
# tests/browser-webgpu-js-buffer-host-test.c with the engine's objects and runs tests/browser-webgpu-js/lifetime.html,
# as usual and with the collector moving what it may.  With SANITIZE=address,undefined the engine is built with the
# sanitizers, and no memory may be used after it went or be lost at the end.
# Last line: browser-webgpu-js-buffer-host-test: PASS or FAIL.
#   sh tests/browser-webgpu-js-buffer-host-test.sh [WORK_DIR]
# BUILD is the engine's build directory (build/browser-linux, or build/browser-linux-sanitize with SANITIZE).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
work=${1:-$root/build/tmp/browser-webgpu-js-buffer-host-test}
sanitize=${SANITIZE:-}
build=${BUILD:-build/browser-linux${sanitize:+-sanitize}}
name=browser-webgpu-js-buffer-host-test
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }
make -f apps/browser/linux/Makefile -j3 CC="${CC:-cc}" MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" \
    browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $work/make.log)"; exit 1; }

# The objects and libraries libbrowser.so is linked from, and the flags an engine source is compiled with.
link=$(make -n -W userland/desktop/libbrowser/base/vector.c -f apps/browser/linux/Makefile CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" browser | grep -- '-soname,libbrowser.so ')
compile=$(make -n -W userland/desktop/libbrowser/bind/webgpu.c -f apps/browser/linux/Makefile CC="${CC:-cc}" \
    MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" "$build/obj/userland/desktop/libbrowser/bind/webgpu.o" |
    grep -- ' -c userland/desktop/libbrowser/bind/webgpu.c ' | sed 's/ -M[A-Z]* *[^ ]*\.o//g; s/ -MMD -MP//; s| -c userland/desktop/libbrowser/bind/webgpu.c||; s| -o [^ ]*webgpu\.o||')
objects=
libraries=
for word in $link; do
	case "$word" in
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*|-Wl,--enable-new-dtags) libraries="$libraries $word" ;;
	esac
done
[ -n "$objects" ] && [ -n "$compile" ] || { echo "$name: FAIL (the engine's build commands were not found)"; exit 1; }
eval "$compile -Iapps/keiland/include -c tests/browser-webgpu-js-buffer-host-test.c -o \"$work/test.o\"" >"$work/compile.log" 2>&1 &&
	eval "$compile -Iapps/keiland/include -c userland/tests/browser-threads/threads-posix.c -o \"$work/threads.o\"" >>"$work/compile.log" 2>&1 ||
	{ echo "$name: FAIL (compile, see $work/compile.log)"; exit 1; }
extra=
if [ -n "$sanitize" ]; then
	extra="-fsanitize=$sanitize"
fi
# The object list is split into words on purpose.
${CC:-cc} $extra "$work/test.o" "$work/threads.o" $objects $libraries \
    -Wl,-rpath-link,"$build/lib" -lm -ldl -lpthread -o "$work/test" >"$work/link.log" 2>&1 ||
	{ echo "$name: FAIL (link, see $work/link.log)"; exit 1; }

# The GPU is Mesa's software one, and the browser writes under a home of the test's own.
mkdir -p "$work/home/data" "$work/home/config" "$work/home/cache" "$work/home/run" || exit 1
chmod 700 "$work/home/run" || exit 1
HOME=$work/home
XDG_DATA_HOME=$work/home/data
XDG_CONFIG_HOME=$work/home/config
XDG_CACHE_HOME=$work/home/cache
XDG_RUNTIME_DIR=$work/home/run
export HOME XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME XDG_RUNTIME_DIR
VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
BROWSER_WEBGPU=1
export VK_DRIVER_FILES BROWSER_WEBGPU
if [ -n "$sanitize" ]; then
	ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1}
	UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1}
	export ASAN_OPTIONS UBSAN_OPTIONS
	# A sanitizer cannot run a library the Vulkan loader of Linux's build opens with RTLD_DEEPBIND.
	KEILAND_VULKAN_NO_DEEPBIND=1
	export KEILAND_VULKAN_NO_DEEPBIND
fi

result=0
for mode in "0 0" "64 1"; do
	set -- $mode
	log=$work/run-$1-$2.log
	echo "== VM_GC_MOVE=$1 VM_GC_BODIES=$2"
	VM_GC_MOVE=$1 VM_GC_BODIES=$2 timeout 900 "$work/test" tests/browser-webgpu-js/lifetime.html >"$log" 2>&1
	status=$?
	grep -E '^(FAIL|DONE|[0-9]+ passed)|AddressSanitizer|LeakSanitizer|runtime error|^SUMMARY' "$log" | head -20
	if [ "$status" -ne 0 ]; then
		echo "FAIL: status $status, see $log"
		result=1
	fi
done
if [ "$result" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
