#!/bin/sh
# Checks WebGL's state, buffer and draw members (bind/webgl*.c over webgl/) on the Linux host, with the software
# Vulkan of Mesa.  The generated surface table is as its sources make it; tests/browser-webgl/state.html,
# arguments.html and buffers.html are rendered with BROWSER_WEBGL=1 and a GPU, as the collector usually runs and as it
# moves every young cell.  A page prints WEBGL PASS name or WEBGL FAIL name why on the console and WEBGL DONE when it
# ran to the end.  tests/browser-webgl/churn.html makes and lets go buffers of 64 KiB: the peak memory of a run of
# 10,000 of them is at most twice that of a run of 1,000.  The Khronos validation layer is turned on when the host has
# it, and a validation message fails the test.  The files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgl-state-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-state-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-state}
python=/usr/bin/python3
name=browser-webgl-state-host-test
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

# Renders a page into WORK_DIR as the run's name.
render() {
	run=$1
	page=$2
	(cd "$work" && timeout 600 "$browser" --render --gpu-first --settle-ms=500 --output="$run.ppm" --width=200 --height=120 \
		"$page" >"$run.out" 2>"$run.log")
}

# The pages, as the collector usually runs and as it moves.
for gc in usual moving; do
	for page in state arguments buffers; do
		(
			BROWSER_WEBGL=1
			export BROWSER_WEBGL
			if [ "$gc" = moving ]; then
				VM_GC_MOVE=64 VM_GC_BODIES=1
				export VM_GC_MOVE VM_GC_BODIES
			fi
			render $page-$gc "$root/tests/browser-webgl/$page.html"
		)
		status=$?
		case $page in
		state) judge $page-$gc $status state float draw-buffers ;;
		arguments) judge $page-$gc $status convert object list ;;
		buffers) judge $page-$gc $status data sub detach attribute draw left ;;
		esac
	done

	# The bind of another context's buffer is refused and written once.
	refused=$(grep -c '^console: WebGL: INVALID_OPERATION: bindBuffer: the object is not of this context' "$work/arguments-$gc.log")
	if [ "$refused" -ne 1 ]; then
		echo "FAIL: arguments-$gc: the refused bind is written $refused times"
		failures=$((failures + 1))
	fi
done

# Lets 1,000 and 10,000 buffers go, and compares the peak memory of the two runs.
peak() {
	count=$1
	sed "s/^var COUNT = 1000;\$/var COUNT = $count;/" "$root/tests/browser-webgl/churn.html" >"$work/churn-$count.html"
	(
		BROWSER_WEBGL=1
		export BROWSER_WEBGL
		cd "$work" && /usr/bin/time -o "churn-$count.rss" -f %M timeout 600 "$browser" --render --gpu-first --settle-ms=500 \
			--output="churn-$count.ppm" --width=200 --height=120 "$work/churn-$count.html" >"churn-$count.out" 2>"churn-$count.log"
	)
	judge churn-$count $? churn
}

peak 1000
peak 10000
small=$(tail -1 "$work/churn-1000.rss")
large=$(tail -1 "$work/churn-10000.rss")
if [ "$large" -gt $((small * 2)) ]; then
	echo "FAIL: 10,000 buffers take $large KiB, 1,000 take $small KiB"
	failures=$((failures + 1))
else
	echo "ok: 10,000 buffers take $large KiB, 1,000 take $small KiB"
fi

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
