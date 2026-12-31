#!/bin/sh
# Checks Web Audio (bind/surface-js/web-audio.js over webaudio/) on the Linux host: the generated prelude and surface
# tables are as their sources make them; tests/browser-webaudio/graph.html is rendered without the environment
# variable BROWSER_WEBAUDIO, where the interfaces are not on the global object, and with BROWSER_WEBAUDIO=1, where
# they work; so is tests/browser-webaudio/source.html, of the buffers, the sources and the waves;
# tests/browser-webaudio/churn.html makes and lets go of many nodes while the collector moves every young cell, where
# four times as many nodes must not take much more memory; and tests/browser-webaudio/buffers.html makes and lets go of
# many large buffers, as the collector usually runs and as it moves, where the process must stay under 600 MiB.  Of an
# OfflineAudioContext's rendering, tests/browser-webaudio/offline.html checks the promise, the events, the stops and
# the ended sources, as the collector usually runs and as it moves, and tests/browser-webaudio/offline-frames.html that
# a rendering whose document goes stops, and that the browser does not wait for one when the page ends, and
# tests/browser-webaudio/offline-frame-wake.html that the end of an iframe's rendering wakes a view of its own threads.  Of
# decodeAudioData, tests/browser-webaudio/decode.html checks the promise, the callbacks, the refusals and the buffers,
# and that the page ends without waiting for decodings.  Of an
# AudioContext, computed in real time, tests/browser-webaudio/live.html checks the states, the time, the promises and the
# leaving of documents, hidden, with BROWSER_AUTOPLAY=1 (which counts as the user's activation) as the collector usually
# runs and as it moves, and as a page that ends with contexts still playing; tests/browser-webaudio/effect.html checks
# the nodes that shape sound, as the collector usually runs and as it moves, as tests/browser-webaudio/reverb.html
# does the convolver, the compressor and the IIR filter and tests/browser-webaudio/panner.html the listener and the
# panner; tests/browser-webaudio/media-source.html checks a media element's sound in a graph, with
# BROWSER_AUTOPLAY=1, tests/browser-webaudio/processor.html the sound computed by script and its event, both as the
# collector usually runs and as it moves; and tests/browser-webaudio/live-gesture.html,
# with a click from --click and without BROWSER_AUTOPLAY, what the user's first click changes.  A page prints WEBAUDIO
# PASS name or WEBAUDIO FAIL name why on the console and WEBAUDIO DONE when it ran to the end.  The files in WORK_DIR are written
# over, and none is removed.
# Last line: browser-webaudio-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webaudio-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webaudio}
python=/usr/bin/python3
[ -x "$browser" ] || { echo "browser-webaudio-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failures=0

# The generated files are as their sources make them.
if ! "$python" -I "$root/userland/desktop/libbrowser/tools/gen-prelude.py" --check; then
	echo "FAIL: gen-prelude.py --check"
	failures=$((failures + 1))
fi
if ! "$python" -I "$root/userland/desktop/libbrowser/tools/gen-surface.py" --check; then
	echo "FAIL: gen-surface.py --check"
	failures=$((failures + 1))
fi

# Counts the lines of one run of graph.html; each word after the run's status names a group of checks that must have
# passed at least once.
judge() {
	name=$1
	status=$2
	shift 2
	log=$work/$name.log
	fails=$(grep -c '^console: WEBAUDIO FAIL ' "$log")
	passes=$(grep -c '^console: WEBAUDIO PASS ' "$log")
	done=$(grep -c '^console: WEBAUDIO DONE' "$log")
	missing=
	for group in "$@"; do
		grep -q "^console: WEBAUDIO PASS $group " "$log" || missing="$missing [$group]"
	done
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ] || [ -n "$missing" ]; then
		echo "FAIL: $name (status $status, $passes passed, $fails failed, done $done)$missing"
		grep '^console: WEBAUDIO FAIL ' "$log" | head -20
		failures=$((failures + 1))
	else
		echo "ok: $name ($passes checks)"
	fi
}

# Without the variable the interfaces are hidden; with it they work.
page=$root/tests/browser-webaudio/graph.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>hidden.log)
judge hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --settle-ms=500 --output=shown.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>shown.log)
judge shown $? "shown names" "shown c2" "shown c3" "shown c4" "shown c5" "shown c6" "shown c7" "shown c8" "shown c9" \
	"shown c10" "shown c11" "shown c12" "shown c13" "shown c14" "shown c15" "shown c17"

page=$root/tests/browser-webaudio/source.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=source-hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>source-hidden.log)
judge source-hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --settle-ms=500 --output=source.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>source.log)
judge source $? "s1" "s2" "s3" "s4" "s5" "s6" "s7" "s8" "s9" "s10" "s11" "s12" "s13" "s14" "s15" "s16"

# The nodes that shape sound: hidden, as the collector usually runs, and as it moves.
page=$root/tests/browser-webaudio/effect.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=effect-hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>effect-hidden.log)
judge effect-hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --settle-ms=10000 --output=effect.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>effect.log)
judge effect $? "e1" "e2" "e3" "e4" "e5" "e6" "e7" "e8" "e9" "e10"
(cd "$work" && BROWSER_WEBAUDIO=1 VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 600 "$browser" --render --settle-ms=20000 \
	--output=effect-moving.ppm --width=200 --height=200 "$page" >/dev/null 2>effect-moving.log)
judge effect-moving $? "e1" "e2" "e3" "e4" "e5" "e6" "e7" "e8" "e9" "e10"

# The convolver, the compressor and the IIR filter: hidden, as the collector usually runs, and as it moves.
page=$root/tests/browser-webaudio/reverb.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=reverb-hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>reverb-hidden.log)
judge reverb-hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --settle-ms=10000 --output=reverb.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>reverb.log)
judge reverb $? "r1" "r2" "r3" "r4" "r5" "r6" "r7" "r8" "r9" "r10" "r11" "r12"
(cd "$work" && BROWSER_WEBAUDIO=1 VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 600 "$browser" --render --settle-ms=20000 \
	--output=reverb-moving.ppm --width=200 --height=200 "$page" >/dev/null 2>reverb-moving.log)
judge reverb-moving $? "r1" "r2" "r3" "r4" "r5" "r6" "r7" "r8" "r9" "r10" "r11" "r12"

# The listener and the panner: hidden, as the collector usually runs, and as it moves.
page=$root/tests/browser-webaudio/panner.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=panner-hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>panner-hidden.log)
judge panner-hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --settle-ms=10000 --output=panner.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>panner.log)
judge panner $? "pn1" "pn2" "pn3" "pn4" "pn5" "pn6" "pn7" "pn8" "pn9" "pn10"
(cd "$work" && BROWSER_WEBAUDIO=1 VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 600 "$browser" --render --settle-ms=20000 \
	--output=panner-moving.ppm --width=200 --height=200 "$page" >/dev/null 2>panner-moving.log)
judge panner-moving $? "pn1" "pn2" "pn3" "pn4" "pn5" "pn6" "pn7" "pn8" "pn9" "pn10"

# A media element's sound in a graph: hidden, as the collector usually runs, and as it moves.
page=$root/tests/browser-webaudio/media-source.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=media-source-hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>media-source-hidden.log)
judge media-source-hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 timeout 120 "$browser" --render --settle-ms=20000 \
	--output=media-source.ppm --width=200 --height=200 "$page" >/dev/null 2>media-source.log)
judge media-source $? "m1" "m2" "m3" "m4" "m5" "m6"
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 600 "$browser" --render \
	--settle-ms=60000 --output=media-source-moving.ppm --width=200 --height=200 "$page" >/dev/null \
	2>media-source-moving.log)
judge media-source-moving $? "m1" "m2" "m3" "m4" "m5" "m6"

# The sound computed by script and its event: hidden, as the collector usually runs, and as it moves.
page=$root/tests/browser-webaudio/processor.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=processor-hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>processor-hidden.log)
judge processor-hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 timeout 120 "$browser" --render --settle-ms=20000 \
	--output=processor.ppm --width=200 --height=200 "$page" >/dev/null 2>processor.log)
judge processor $? "e1" "e2" "p1" "p2" "p3" "p4" "p5" "p6" "p7" "p8"
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 600 "$browser" --render \
	--settle-ms=60000 --output=processor-moving.ppm --width=200 --height=200 "$page" >/dev/null \
	2>processor-moving.log)
judge processor-moving $? "e1" "e2" "p1" "p2" "p3" "p4" "p5" "p6" "p7" "p8"

# The offline renderings: as the collector usually runs, and as it moves.
page=$root/tests/browser-webaudio/offline.html
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --settle-ms=20000 --output=offline.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>offline.log)
judge offline $? "o1" "o2" "o3" "o4" "o5" "o6" "o7" "o8" "o9" "o11" "o12" "o13"
(cd "$work" && BROWSER_WEBAUDIO=1 VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 600 "$browser" --render --settle-ms=20000 \
	--output=offline-moving.ppm --width=200 --height=200 "$page" >/dev/null 2>offline-moving.log)
judge offline-moving $? "o1" "o2" "o3" "o4" "o5" "o6" "o7" "o8" "o9" "o11" "o12" "o13"

# The renderings of documents that go; the page is given 2 s and ends with one still computing, which the browser is
# not to wait for.
page=$root/tests/browser-webaudio/offline-frames.html
started=$(date +%s%N)
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --settle-ms=2000 --output=frames.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>frames.log)
status=$?
spent=$(( ($(date +%s%N) - started) / 1000000 ))
judge frames "$status" "o10"
if [ "$spent" -ge 7000 ]; then
	echo "FAIL: frames left after ${spent} ms"
	failures=$((failures + 1))
else
	echo "ok: frames left after ${spent} ms"
fi

# An iframe's rendering on a view of its own threads, whose end wakes the page long before the page's own timer.
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --async --threads --settle-ms=15000 \
	--output=frame-wake.ppm --width=200 --height=200 "$root/tests/browser-webaudio/offline-frame-wake.html" \
	>/dev/null 2>frame-wake.log)
judge frame-wake $? "fr1"

# decodeAudioData: hidden, as the collector usually runs, and as it moves; and as a page that ends with decodings
# still going, which the browser is not to wait for.
page=$root/tests/browser-webaudio/decode.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=decode-hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>decode-hidden.log)
judge decode-hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 timeout 300 "$browser" --render --settle-ms=60000 \
	--output=decode.ppm --width=200 --height=200 "$page" >/dev/null 2>decode.log)
judge decode $? "d1" "d2" "d3" "d4" "d5" "d6" "d8" "d9" "d10" "d12" "d13"
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 900 "$browser" --render \
	--settle-ms=60000 --output=decode-moving.ppm --width=200 --height=200 "$page" >/dev/null 2>decode-moving.log)
judge decode-moving $? "d1" "d2" "d3" "d4" "d5" "d6" "d8" "d9" "d10" "d12" "d13"
sed "s/^var MODE = 'all';/var MODE = 'leave';/" "$page" >"$work/decode-leave.html"
started=$(date +%s%N)
(cd "$work" && BROWSER_WEBAUDIO=1 timeout 120 "$browser" --render --settle-ms=2000 --output=decode-leave.ppm \
	--width=200 --height=200 decode-leave.html >/dev/null 2>decode-leave.log)
status=$?
spent=$(( ($(date +%s%N) - started) / 1000000 ))
judge decode-leave "$status" "d11"
if [ "$spent" -ge 7000 ]; then
	echo "FAIL: decodings left after ${spent} ms"
	failures=$((failures + 1))
else
	echo "ok: decodings left after ${spent} ms"
fi

# The contexts computed in real time, which need no audio device: hidden, as the collector usually runs, as it moves.
page=$root/tests/browser-webaudio/live.html
(cd "$work" && env -u BROWSER_WEBAUDIO timeout 120 "$browser" --render --settle-ms=500 --output=live-hidden.ppm \
	--width=200 --height=200 "$page" >/dev/null 2>live-hidden.log)
judge live-hidden $? hidden
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 timeout 120 "$browser" --render --settle-ms=30000 \
	--output=live.ppm --width=200 --height=200 "$page" >/dev/null 2>live.log)
judge live $? "l1" "l2" "l5" "l6" "l7" "l8" "l9" "l10" "l11" "l12" "l13" "l14" "l15" "l16"
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 600 "$browser" --render \
	--settle-ms=30000 --output=live-moving.ppm --width=200 --height=200 "$page" >/dev/null 2>live-moving.log)
judge live-moving $? "l1" "l2" "l5" "l6" "l7" "l8" "l9" "l10" "l11" "l12" "l13" "l14" "l15" "l16"

# The page given 2 s ends with contexts still playing, which the browser is not to wait for.
sed "s/^var MODE = 'all';/var MODE = 'leave';/" "$page" >"$work/live-leave.html"
started=$(date +%s%N)
(cd "$work" && BROWSER_WEBAUDIO=1 BROWSER_AUTOPLAY=1 timeout 120 "$browser" --render --settle-ms=2000 \
	--output=leave.ppm --width=200 --height=200 live-leave.html >/dev/null 2>leave.log)
status=$?
spent=$(( ($(date +%s%N) - started) / 1000000 ))
judge leave "$status" "l14"
if [ "$spent" -ge 7000 ]; then
	echo "FAIL: live left after ${spent} ms"
	failures=$((failures + 1))
else
	echo "ok: live left after ${spent} ms"
fi

# The click of the user, which --run gives; its console goes to the standard output, so it is marked as the others are.
page=$root/tests/browser-webaudio/live-gesture.html
(cd "$work" && env -u BROWSER_AUTOPLAY BROWSER_WEBAUDIO=1 timeout 120 "$browser" --run --click=20,20 \
	--output=gesture.ppm --width=200 --height=200 "$page" >gesture.out 2>gesture.err)
status=$?
sed 's/^WEBAUDIO /console: WEBAUDIO /' "$work/gesture.out" >"$work/gesture.log"
judge gesture "$status" "g3" "g4" "g5" "g6" "g7" "g8"

# Renders buffers.html, with the collector as the arguments' environment sets it, and prints the process's peak memory
# in KiB (nothing when the page did not run to the end).  The name is of the run's files.
large() {
	name=$1
	shift
	(cd "$work" && env BROWSER_WEBAUDIO=1 "$@" "$python" -I -c '
import resource, subprocess, sys
status = subprocess.call(sys.argv[1:], stdout=subprocess.DEVNULL, timeout=600)
if status == 0:
	print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
' "$browser" --render --settle-ms=500 --output="buffers-$name.ppm" --width=200 --height=200 \
		"$root/tests/browser-webaudio/buffers.html" 2>"buffers-$name.log")
	grep -q '^console: WEBAUDIO PASS kept views' "$work/buffers-$name.log" || echo failed
	grep -q '^console: WEBAUDIO DONE' "$work/buffers-$name.log" || echo failed
}

# Two hundred buffers of 3.84 MB each, 768 MB in all, which must be collected as they are let go.
for run in usual moving; do
	if [ "$run" = moving ]; then
		peak_kib=$(large moving VM_GC_MOVE=64 VM_GC_BODIES=1)
	else
		peak_kib=$(large usual)
	fi
	case "$peak_kib" in
	""|*[!0-9]*)
		echo "FAIL: buffers $run ($peak_kib)"
		failures=$((failures + 1))
		;;
	*)
		if [ "$peak_kib" -ge 614400 ]; then
			echo "FAIL: buffers $run (peak ${peak_kib} KiB)"
			failures=$((failures + 1))
		else
			echo "ok: buffers $run (peak ${peak_kib} KiB)"
		fi
		;;
	esac
done

# Renders churn.html with a number of nodes, the collector moving at every 64th allocation and freeing fixed cells
# wherever it may, and prints the process's peak memory in KiB (nothing when the page did not run to the end).
peak() {
	sed "s/^var COUNT = 10000;/var COUNT = $1;/" "$root/tests/browser-webaudio/churn.html" > "$work/churn-$1.html" || return
	(cd "$work" && BROWSER_WEBAUDIO=1 VM_GC_MOVE=64 VM_GC_BODIES=1 "$python" -I -c '
import resource, subprocess, sys
status = subprocess.call(sys.argv[1:], stdout=subprocess.DEVNULL, timeout=600)
if status == 0:
	print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
' "$browser" --render --settle-ms=2000 --output="churn-$1.ppm" --width=200 --height=200 "churn-$1.html" 2>"churn-$1.log")
	grep -q '^console: WEBAUDIO DONE' "$work/churn-$1.log" || echo failed
}

# Ten thousand nodes made and let go, and four times as many: the peak must not grow with them.
few=$(peak 10000)
many=$(peak 40000)
case "$few/$many" in
*[!0-9/]*|/*|*/)
	echo "FAIL: churn (10000 nodes: $few, 40000 nodes: $many)"
	failures=$((failures + 1))
	;;
*)
	if [ $((many - few)) -gt 20480 ]; then
		echo "FAIL: churn (peak ${few} KiB with 10000 nodes, ${many} KiB with 40000)"
		failures=$((failures + 1))
	else
		echo "ok: churn (peak ${few} KiB with 10000 nodes, ${many} KiB with 40000)"
	fi
	;;
esac

if [ $failures -eq 0 ]; then
	echo "browser-webaudio-host-test: PASS"
	exit 0
fi
echo "browser-webaudio-host-test: FAIL"
exit 1
