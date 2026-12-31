#!/bin/sh
# Checks WebGL's texture, framebuffer, renderbuffer and readPixels members (bind/webgl*.c over webgl/) on the Linux
# host, with the software Vulkan of Mesa.  The generated surface table is as its sources make it;
# tests/browser-webgl/texture.html, framebuffer.html and read.html are rendered with BROWSER_WEBGL=1 and a GPU.  Each
# is repeated as the collector moves every young cell.  A page prints WEBGL PASS name or WEBGL FAIL name why on the
# console and WEBGL DONE when it ran to the end.  The Khronos validation layer is turned on when the host has it, and a
# validation message fails the test.  The files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgl-texture-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-texture-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-texture}
python=/usr/bin/python3
name=browser-webgl-texture-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failures=0

VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
VK_INSTANCE_LAYERS=
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
else
	echo "note: the host has no Khronos validation layer"
fi
export VK_INSTANCE_LAYERS

# The generated table is as its sources make it.
if ! "$python" -I "$root/userland/desktop/libbrowser/tools/gen-surface.py" --check; then
	echo "FAIL: gen-surface.py --check"
	failures=$((failures + 1))
fi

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
	invalid=$(grep -cE 'VUID-|Validation Error' "$log")
	missing=
	for group in "$@"; do
		grep -q "^console: WEBGL PASS $group " "$log" || missing="$missing [$group]"
	done
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ] || [ "$invalid" -ne 0 ] || [ -n "$missing" ]; then
		echo "FAIL: $run (status $status, $passes passed, $fails failed, done $done, $invalid validation)$missing"
		grep '^console: WEBGL FAIL ' "$log" | head -20
		failures=$((failures + 1))
	else
		echo "ok: $run ($passes checks)"
	fi
}

# Renders a page of tests/browser-webgl into WORK_DIR as the run's name.
render() {
	run=$1
	page=$2
	(cd "$work" && timeout 600 "$browser" --render --gpu-first --settle-ms=500 --output="$run.ppm" --width=200 --height=120 \
		"$root/tests/browser-webgl/$page.html" >"$run.out" 2>"$run.log")
}

for gc in usual moving; do
	for page in texture framebuffer read; do
		(
			BROWSER_WEBGL=1
			export BROWSER_WEBGL
			if [ "$gc" = moving ]; then
				VM_GC_MOVE=64 VM_GC_BODIES=1
				export VM_GC_MOVE VM_GC_BODIES
			fi
			render $page-$gc $page
		)
		status=$?
		case $page in
		texture) judge $page-$gc $status interface type count picture extensions depth ;;
		framebuffer) judge $page-$gc $status framebuffer left ;;
		read) judge $page-$gc $status read copy life ;;
		esac
	done
done

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
