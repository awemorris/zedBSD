#!/bin/sh
# Checks WebGL's getContext (bind/webgl.c, bind/webgl-call.c over webgl/) on the Linux host, with the software
# Vulkan of Mesa.  The generated surface table is as its sources make it; tests/browser-webgl/context.html is rendered
# without BROWSER_WEBGL and with BROWSER_WEBGL=0, where WebGL is hidden; with BROWSER_WEBGL=1 and no GPU for the view,
# where getContext gives null without a wait; and with a GPU (--gpu-first), where the context works.
# tests/browser-webgl/paint.html is drawn on the GPU, without and with the view's own threads, and its pixels are read.
# tests/browser-webgl/leave.html checks a context whose frame went and many contexts let go, and
# tests/browser-webgl/turns.html one that a frame's thread and the page's take turns with.  tests/browser-webgl/frames.html
# has more frames with contexts than a process has sessions.  The other runs with a GPU are
# repeated as the collector moves every young cell.  A page prints WEBGL PASS name or WEBGL FAIL name why on the
# console and WEBGL DONE when it ran to the end.  The Khronos validation layer is turned on when the host has it, and a
# validation message fails the test.  The files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgl-context-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-context-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl}
python=/usr/bin/python3
name=browser-webgl-context-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failures=0

VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
VK_INSTANCE_LAYERS=
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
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
	(cd "$work" && timeout 600 "$browser" "$@" --settle-ms="${settle:-500}" --output="$run.ppm" --width=200 --height=120 \
		"$root/tests/browser-webgl/$page.html" >"$run.out" 2>"$run.log")
}

# Hidden without the variable, and when it says so.
(unset BROWSER_WEBGL; render hidden context --render --gpu-first)
judge hidden $? hidden
(BROWSER_WEBGL=0; export BROWSER_WEBGL; render zero context --render --gpu-first)
judge zero $? hidden

# Without a GPU for the view, getContext gives null at once.
started=$(date +%s%N)
(BROWSER_WEBGL=1; export BROWSER_WEBGL; render nogpu context --render)
status=$?
spent=$(( ($(date +%s%N) - started) / 1000000 ))
judge nogpu "$status" nogpu
if [ "$spent" -ge 2000 ]; then
	echo "FAIL: nogpu took ${spent} ms"
	failures=$((failures + 1))
else
	echo "ok: nogpu took ${spent} ms"
fi
if ! grep -q '^console: WebGL: the context cannot be made' "$work/nogpu.log"; then
	echo "FAIL: nogpu says no reason"
	failures=$((failures + 1))
fi

# With a GPU, as the collector usually runs and as it moves.
for gc in usual moving; do
	(
		BROWSER_WEBGL=1
		export BROWSER_WEBGL
		if [ "$gc" = moving ]; then
			VM_GC_MOVE=64 VM_GC_BODIES=1
			export VM_GC_MOVE VM_GC_BODIES
		fi
		render context-$gc context --render --gpu-first
	)
	judge context-$gc $? constants s2 s3 s4 s5 s6 s8 s9 s10 s11 s12 s14
	refused=$(grep -c '^console: WebGL: INVALID_VALUE: clear: ' "$work/context-$gc.log")
	if [ "$refused" -ne 1 ]; then
		echo "FAIL: context-$gc: the refused clear is written $refused times"
		failures=$((failures + 1))
	fi
	(
		BROWSER_WEBGL=1
		export BROWSER_WEBGL
		if [ "$gc" = moving ]; then
			VM_GC_MOVE=64 VM_GC_BODIES=1
			export VM_GC_MOVE VM_GC_BODIES
		fi
		render leave-$gc leave --render --gpu-first
	)
	judge leave-$gc $? leave
done

# A frame's context, drawn with by the page's script and ended by the frame's own load, on one thread and on the
# view's own threads.
for threads in one own; do
	(
		BROWSER_WEBGL=1
		export BROWSER_WEBGL
		if [ "$threads" = own ]; then
			render turns-$threads turns --render --async --gpu-first --threads
		else
			render turns-$threads turns --render --async --gpu-first
		fi
	)
	judge turns-$threads $? turns
done

# Ten frames of one origin with a context each, and the contexts they made let go before and after the frames went.
for threads in one own; do
	(
		BROWSER_WEBGL=1
		settle=20000
		export BROWSER_WEBGL
		if [ "$threads" = own ]; then
			render frames-$threads frames --render --async --gpu-first --threads
		else
			render frames-$threads frames --render --async --gpu-first
		fi
	)
	judge frames-$threads $? frames
done

# Reads the pixels of paint.html's picture at the middle of each canvas.
pixels() {
	"$python" -I - "$work/$1.ppm" <<'PY'
import sys

with open(sys.argv[1], "rb") as stream:
    data = stream.read()
magic, width, height, most, body = data.split(None, 4)
width = int(width)
expected = (
    ("red", 20, 20, (255, 0, 0)),
    ("opaque", 70, 20, (0, 255, 0)),
    ("half", 120, 20, (127, 127, 255)),
    ("straight", 170, 20, (127, 127, 255)),
    ("resized", 20, 80, (255, 255, 255)),
    ("scaled", 70, 80, (0, 0, 255)),
    ("attribute", 120, 70, (0, 255, 0)),
    ("attribute below", 120, 90, (255, 255, 255)),
    ("later", 170, 80, (0, 0, 255)),
    ("outside", 10, 110, (0, 0, 255)),
    ("between", 45, 20, (255, 255, 255)),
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
	for threads in one own; do
		run=paint-$gc-$threads
		(
			BROWSER_WEBGL=1
			export BROWSER_WEBGL
			if [ "$gc" = moving ]; then
				VM_GC_MOVE=64 VM_GC_BODIES=1
				export VM_GC_MOVE VM_GC_BODIES
			fi
			if [ "$threads" = own ]; then
				render $run paint --render-gpu --gpu-first --threads
			else
				render $run paint --render-gpu --gpu-first
			fi
		)
		judge $run $? paint
		if pixels $run; then
			echo "ok: $run pixels"
		else
			echo "FAIL: $run pixels"
			failures=$((failures + 1))
		fi
	done
done

# The most contexts of a page, the most sessions of the process and the most memory (with a ceiling of 64 MiB).
for gc in usual moving; do
	(
		BROWSER_WEBGL=1
		settle=5000
		export BROWSER_WEBGL
		if [ "$gc" = moving ]; then
			VM_GC_MOVE=64 VM_GC_BODIES=1
			export VM_GC_MOVE VM_GC_BODIES
		fi
		render limits-$gc limits --render --gpu-first
	)
	judge limits-$gc $? limits
	lost=$(grep -c '^console: WebGL: too many contexts, the oldest one was lost\.' "$work/limits-$gc.log")
	if [ "$lost" -ne 1 ]; then
		echo "FAIL: limits-$gc: the loss is written $lost times"
		failures=$((failures + 1))
	fi
	(
		BROWSER_WEBGL=1
		BROWSER_WEBGL_MEMORY=64
		settle=20000
		export BROWSER_WEBGL BROWSER_WEBGL_MEMORY
		if [ "$gc" = moving ]; then
			VM_GC_MOVE=64 VM_GC_BODIES=1
			export VM_GC_MOVE VM_GC_BODIES
		fi
		render memory-$gc memory --render --gpu-first
	)
	judge memory-$gc $? memory
done
(BROWSER_WEBGL=1; settle=20000; export BROWSER_WEBGL; render sessions sessions --render --async --gpu-first)
judge sessions $? sessions

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
