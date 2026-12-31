#!/bin/sh
# Checks the picture taken out of a WebGL canvas (toDataURL, toBlob, drawImage, createImageBitmap, createPattern) on
# the Linux host, with the software Vulkan of Mesa.  tests/browser-webgl/export.html is rendered with BROWSER_WEBGL=1
# and a GPU, and repeated as the collector moves every young cell.  The page prints WEBGL PASS name or WEBGL FAIL name
# why on the console and WEBGL DONE when it ran to the end; the canvas it read before the first frame is to be shown
# red in the rendered picture.  The Khronos validation layer is turned on when the host has it, and a validation message
# fails the test.  The files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgl-export-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-export-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-export}
python=/usr/bin/python3
name=browser-webgl-export-host-test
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

# Tells whether the canvas at the top left of a rendered picture is red.
shown() {
	"$python" -I - "$work/$1.ppm" <<'PY'
import sys

with open(sys.argv[1], "rb") as stream:
    data = stream.read()
magic, width, height, most, body = data.split(None, 4)
got = tuple(body[(1 * int(width) + 1) * 3:(1 * int(width) + 1) * 3 + 3])
if any(abs(a - b) > 2 for a, b in zip(got, (255, 0, 0))):
    print("FAIL: the canvas read is shown as %r" % (got,))
    sys.exit(1)
PY
}

for gc in usual moving; do
	(
		BROWSER_WEBGL=1
		export BROWSER_WEBGL
		if [ "$gc" = moving ]; then
			VM_GC_MOVE=64 VM_GC_BODIES=1
			export VM_GC_MOVE VM_GC_BODIES
		fi
		cd "$work" && timeout 600 "$browser" --render-gpu --gpu-first --settle-ms=1000 --output="export-$gc.ppm" --width=200 --height=120 \
			"$root/tests/browser-webgl/export.html" >"export-$gc.out" 2>"export-$gc.log"
	)
	judge export-$gc $? picture alpha state texture task present
	shown export-$gc || failures=$((failures + 1))
done

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
