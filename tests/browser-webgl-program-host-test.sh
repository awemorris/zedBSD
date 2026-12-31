#!/bin/sh
# Checks WebGL's shader, program and uniform members (bind/webgl*.c over webgl/) on the Linux host, with the software
# Vulkan of Mesa.  The generated surface table is as its sources make it; tests/browser-webgl/program.html and
# uniform.html are rendered with BROWSER_WEBGL=1 and a GPU, and tests/browser-webgl/triangle.html is drawn on the GPU,
# without and with the view's own threads, and its pixels are read.  Each is repeated as the collector moves every
# young cell.  A page prints WEBGL PASS name or WEBGL FAIL name why on the console and WEBGL DONE when it ran to the
# end.  The Khronos validation layer is turned on when the host has it, and a validation message fails the test.  The
# files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgl-program-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-program-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-program}
python=/usr/bin/python3
name=browser-webgl-program-host-test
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

# Renders a page of tests/browser-webgl into WORK_DIR as the run's name, with the options after it.
render() {
	run=$1
	page=$2
	shift 2
	(cd "$work" && timeout 600 "$browser" "$@" --settle-ms=500 --output="$run.ppm" --width=200 --height=120 \
		"$root/tests/browser-webgl/$page.html" >"$run.out" 2>"$run.log")
}

# Reads the pixels of triangle.html's picture at places inside and outside what each canvas draws.
pixels() {
	"$python" -I - "$work/$1.ppm" <<'PY'
import sys

with open(sys.argv[1], "rb") as stream:
    data = stream.read()
magic, width, height, most, body = data.split(None, 4)
width = int(width)
expected = (
    ("corners inside", 12, 42, (128, 53, 74)),
    ("corners outside", 48, 12, (0, 0, 0)),
    ("square inside", 100, 30, (0, 0, 255)),
    ("square outside", 75, 5, (0, 0, 0)),
    ("turned inside", 155, 30, (255, 255, 0)),
    ("turned right", 185, 30, (0, 0, 0)),
    ("turned above", 170, 12, (0, 0, 0)),
    ("between", 65, 30, (255, 255, 255)),
    ("between others", 130, 30, (255, 255, 255)),
)
wrong = 0
for name, x, y, colour in expected:
    at = (y * width + x) * 3
    got = tuple(body[at:at + 3])
    if any(abs(a - b) > 2 for a, b in zip(got, colour)):
        print("FAIL: pixel %s (%d, %d) is %r, not %r" % (name, x, y, got, colour))
        wrong += 1
sys.exit(1 if wrong else 0)
PY
}

for gc in usual moving; do
	for page in program uniform; do
		(
			BROWSER_WEBGL=1
			export BROWSER_WEBGL
			if [ "$gc" = moving ]; then
				VM_GC_MOVE=64 VM_GC_BODIES=1
				export VM_GC_MOVE VM_GC_BODIES
			fi
			render $page-$gc $page --render --gpu-first
		)
		status=$?
		case $page in
		program) judge $page-$gc $status source name object info extensions ;;
		uniform) judge $page-$gc $status uniform life ;;
		esac
	done

	for threads in one own; do
		run=triangle-$gc-$threads
		(
			BROWSER_WEBGL=1
			export BROWSER_WEBGL
			if [ "$gc" = moving ]; then
				VM_GC_MOVE=64 VM_GC_BODIES=1
				export VM_GC_MOVE VM_GC_BODIES
			fi
			if [ "$threads" = own ]; then
				render $run triangle --render-gpu --gpu-first --threads
			else
				render $run triangle --render-gpu --gpu-first
			fi
		)
		judge $run $? draw
		if pixels $run; then
			echo "ok: $run pixels"
		else
			echo "FAIL: $run pixels"
			failures=$((failures + 1))
		fi
	done
done

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
