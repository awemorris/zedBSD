#!/bin/sh
# Checks WEBGL_lose_context, webglcontextlost and webglcontextrestored on the Linux host, with the software Vulkan of Mesa.
# tests/browser-webgl/loss.html is rendered with BROWSER_WEBGL=1 and a GPU, and repeated as the collector moves every
# young cell; it is then rendered once without BROWSER_WEBGL, when there is no WebGL at all.  The page prints
# WEBGL PASS name or WEBGL FAIL name why on the console and WEBGL DONE when it ran to the end.  The Khronos validation
# layer is turned on when the host has it, and a validation message fails the test.  With SANITIZE set (for example
# address,undefined) the browser is built with it in a build directory of its own and run.  The files in WORK_DIR are
# written over, and none is removed.
# Last line: browser-webgl-loss-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-loss-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-loss}
sanitize=${SANITIZE:-}
name=browser-webgl-loss-host-test
mkdir -p "$work" || exit 1
failures=0

if [ -n "$sanitize" ]; then
	build=$root/build/browser-linux-sanitize
	if ! timeout 3600 make -j3 -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" MIKUSCAPE_LINUX_SANITIZE="$sanitize" browser >"$work/build.log" 2>&1; then
		tail -20 "$work/build.log"
		echo "$name: FAIL (build)"
		exit 1
	fi
	browser=$build/bin/browser
	ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0}
	export ASAN_OPTIONS
	# A sanitizer cannot run a library the Vulkan loader of Linux's build opens with RTLD_DEEPBIND.
	KEILAND_VULKAN_NO_DEEPBIND=1
	export KEILAND_VULKAN_NO_DEEPBIND
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
VK_INSTANCE_LAYERS=
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
else
	echo "note: the host has no Khronos validation layer"
fi
export VK_INSTANCE_LAYERS

# Counts the lines of one run; each word after the run's status names a group of checks that must have passed at least
# once.
judge() {
	run=$1
	status=$2
	shift 2
	log=$work/$run.log
	fails=$(grep -c '^console: WEBGL FAIL ' "$log")
	passes=$(grep -c '^console: WEBGL PASS ' "$log")
	done=$(grep -c '^console: WEBGL DONE' "$log")
	invalid=$(grep -cE 'VUID-|Validation Error|AddressSanitizer|runtime error:' "$log")
	missing=
	for group in "$@"; do
		grep -q "^console: WEBGL PASS $group " "$log" || missing="$missing [$group]"
	done
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ] || [ "$invalid" -ne 0 ] || [ -n "$missing" ]; then
		echo "FAIL: $run (status $status, $passes passed, $fails failed, done $done, $invalid errors)$missing"
		grep '^console: WEBGL FAIL ' "$log" | head -20
		failures=$((failures + 1))
	else
		echo "ok: $run ($passes checks)"
	fi
}

for gc in usual moving; do
	(
		BROWSER_WEBGL=1
		export BROWSER_WEBGL
		if [ "$gc" = moving ]; then
			VM_GC_MOVE=64 VM_GC_BODIES=1
			export VM_GC_MOVE VM_GC_BODIES
		fi
		cd "$work" && timeout 900 "$browser" --render-gpu --gpu-first --settle-ms=20000 --output="loss-$gc.ppm" --width=200 --height=120 \
			"$root/tests/browser-webgl/loss.html" >"loss-$gc.out" 2>"loss-$gc.log"
	)
	judge loss-$gc $? names extension one errors lost event offscreen two declined restore twice handler deaf instanced arrays constructor
done

(
	unset BROWSER_WEBGL
	cd "$work" && timeout 300 "$browser" --render-gpu --gpu-first --settle-ms=1000 --output="loss-hidden.ppm" --width=200 --height=120 \
		"file://$root/tests/browser-webgl/loss.html#hidden" >loss-hidden.out 2>loss-hidden.log
)
judge loss-hidden $? hidden

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
