#!/bin/sh
# Checks the WebGPU of pages (bind/webgpu*.c over webgpu/) on the Linux host, with the software Vulkan of Mesa.  The
# generated surface table is as its sources make it; tests/browser-webgpu-js/base.html is rendered without
# BROWSER_WEBGPU and with BROWSER_WEBGPU=0, where WebGPU is hidden; with BROWSER_WEBGPU=1 and no GPU for the view,
# where requestAdapter gives null; and with a GPU (--gpu-first), also on the view's own threads and as the collector
# moves every young cell.  tests/browser-webgpu-js/insecure.html is rendered from a data: URL, which is not a secure
# context; tests/browser-webgpu-js/frame.html has frames that go or navigate while a request waits and more origins
# than a process has sessions; tests/browser-webgpu-js/churn.html asks for ten thousand adapters, and its most memory
# is compared with a short run's.  tests/browser-webgpu-js/device.html asks for devices and looks at what adapters and
# devices say and do, also as the collector moves.  tests/browser-webgpu-js/buffer.html makes buffers, maps them and
# writes to them, and changes their mappings from inside operations that write them, also as the collector moves; a run
# that lets 2,000 buffers of 16 MiB go takes no more than twice the memory of one that lets 200 go.
# tests/browser-webgpu-js/errors.html makes the errors and their scopes and events, also as the collector moves, and the
# lines of the uncaptured errors on the console are counted.  tests/browser-webgpu-js/pipeline.html makes shader
# modules, layouts, bind groups and compute pipelines, also as the collector moves.  tests/browser-webgpu-js/encoder.html
# records and submits compute passes and copies, compares matrix products with the CPU and removes frames at work, also as
# the collector moves and on the view's own threads.  tests/browser-webgpu-js/texture.html makes textures and views, reads
# their descriptors in order, removes frames during them and asks for more textures than the memory of the sessions
# holds, also as the collector moves.  A page prints WEBGPU PASS group name or WEBGPU FAIL group name why on the console
# and WEBGPU DONE when it ran to the end.  The Khronos validation layer is turned on when the host has it, and a
# validation message fails the test.  The files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgpu-js-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgpu-js-host-test.sh [--only GROUP]... [WORK_DIR]
# GROUP is base (every page of this list but device.html, buffer.html, errors.html, pipeline.html, encoder.html and
# texture.html), device, buffer, errors, pipeline, encoder or texture;
# --only keeps only the groups named.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=/usr/bin/python3
name=browser-webgpu-js-host-test
only=
while [ $# -ge 2 ] && [ "$1" = --only ]; do
	only="$only $2"
	shift 2
done
work=${1:-$root/build/tmp/browser-webgpu-js}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failures=0

# The browser writes under a home of the test's own.
mkdir -p "$work/home/data" "$work/home/config" "$work/home/cache" "$work/home/run" || exit 1
chmod 700 "$work/home/run" || exit 1
HOME=$work/home
XDG_DATA_HOME=$work/home/data
XDG_CONFIG_HOME=$work/home/config
XDG_CACHE_HOME=$work/home/cache
XDG_RUNTIME_DIR=$work/home/run
export HOME XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME XDG_RUNTIME_DIR

VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
VK_INSTANCE_LAYERS=
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
fi
export VK_INSTANCE_LAYERS
unset BROWSER_WEBGPU VM_GC_MOVE VM_GC_BODIES

# Whether the group's runs are asked for.
wanted() {
	[ -z "$only" ] && return 0
	case " $only " in
	*" $1 "*) return 0 ;;
	esac
	return 1
}

# Counts the lines of one run; each word after the run's status names a group of checks that must have passed at least
# once.
judge() {
	run=$1
	status=$2
	shift 2
	log=$work/$run.log
	fails=$(grep -c '^console: WEBGPU FAIL ' "$log")
	passes=$(grep -c '^console: WEBGPU PASS ' "$log")
	done=$(grep -c '^console: WEBGPU DONE' "$log")
	invalid=$(grep -cE 'VUID-|Validation Error' "$log")
	missing=
	for group in "$@"; do
		grep -q "^console: WEBGPU PASS $group " "$log" || missing="$missing [$group]"
	done
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ] || [ "$invalid" -ne 0 ] || [ -n "$missing" ]; then
		echo "FAIL: $run (status $status, $passes passed, $fails failed, done $done, $invalid validation)$missing"
		grep '^console: WEBGPU FAIL ' "$log" | head -20
		failures=$((failures + 1))
	else
		echo "ok: $run ($passes checks)"
	fi
}

# Renders a page (a URL or a file) into WORK_DIR as the run's name, with the options after it; the most memory of the
# browser, in KiB, goes to the run's .rss.
render() {
	run=$1
	page=$2
	shift 2
	(cd "$work" && /usr/bin/time -f %M -o "$run.rss" timeout 600 "$browser" "$@" --settle-ms="${settle:-5000}" \
		--output="$run.ppm" --width=200 --height=120 "$page" >"$run.out" 2>"$run.log")
}

pages=$root/tests/browser-webgpu-js

# The generated table is as its sources make it.
if ! "$python" -I "$root/userland/desktop/libbrowser/tools/gen-surface.py" --check; then
	echo "FAIL: gen-surface.py --check"
	failures=$((failures + 1))
fi

if wanted base; then
	# Hidden without the variable, and when it says so.
	render hidden "$pages/base.html" --render --gpu-first
	judge hidden $? hidden
	(BROWSER_WEBGPU=0; export BROWSER_WEBGPU; render zero "$pages/base.html" --render --gpu-first)
	judge zero $? hidden

	# Without a GPU for the view, requestAdapter gives null, and the reason is said once.
	(BROWSER_WEBGPU=1; export BROWSER_WEBGPU; render nogpu "$pages/base.html" --render)
	judge nogpu $? surface shape nogpu
	reasons=$(grep -c '^console: WebGPU: ' "$work/nogpu.log")
	if [ "$reasons" -ne 1 ]; then
		echo "FAIL: nogpu says its reason $reasons times"
		failures=$((failures + 1))
	fi

	# With a GPU: as usual, on the view's own threads, and as the collector moves.
	(BROWSER_WEBGPU=1; export BROWSER_WEBGPU; render base "$pages/base.html" --render --gpu-first)
	judge base $? surface shape request detached
	(BROWSER_WEBGPU=1; export BROWSER_WEBGPU; render threads "$pages/base.html" --render --async --gpu-first --threads)
	judge threads $? surface shape request detached worker
	(BROWSER_WEBGPU=1 VM_GC_MOVE=64 VM_GC_BODIES=1
		export BROWSER_WEBGPU VM_GC_MOVE VM_GC_BODIES
		render moving "$pages/base.html" --render --gpu-first)
	judge moving $? surface shape request detached

	# A document that is not a secure context.
	url="data:text/html;base64,$(base64 -w0 "$pages/insecure.html")"
	(BROWSER_WEBGPU=1; export BROWSER_WEBGPU; render insecure "$url" --render --gpu-first)
	judge insecure $? insecure

	# Frames that go, navigate and run their own scripts, and more origins than sessions.
	for threads in one own; do
		(
			BROWSER_WEBGPU=1
			settle=20000
			export BROWSER_WEBGPU
			if [ "$threads" = own ]; then
				render frames-$threads "$pages/frame.html" --render --async --gpu-first --threads
			else
				render frames-$threads "$pages/frame.html" --render --gpu-first
			fi
		)
		judge frames-$threads $? frame navigate many
	done

	# Ten thousand adapters let go take no more than twice the memory of a hundred.
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render churn-short "file://$pages/churn.html?100" --render --gpu-first)
	judge churn-short $? churn
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render churn "file://$pages/churn.html?10000" --render --gpu-first)
	judge churn $? churn
	short=$(tail -1 "$work/churn-short.rss")
	long=$(tail -1 "$work/churn.rss")
	if [ "$long" -gt $((short * 2)) ]; then
		echo "FAIL: churn: ${long} KiB against ${short} KiB"
		failures=$((failures + 1))
	else
		echo "ok: churn: ${long} KiB against ${short} KiB"
	fi
fi

if wanted device; then
	# The adapter and the device, as usual and as the collector moves.
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render device "$pages/device.html" --render --gpu-first)
	judge device $? device
	(BROWSER_WEBGPU=1 VM_GC_MOVE=64 VM_GC_BODIES=1
		settle=60000
		export BROWSER_WEBGPU VM_GC_MOVE VM_GC_BODIES
		render device-moving "$pages/device.html" --render --gpu-first)
	judge device-moving $? device
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render device-threads "$pages/device.html" --render --async --gpu-first --threads)
	judge device-threads $? device
fi

if wanted buffer; then
	# Buffers, their mappings and the queue's writes, as usual and as the collector moves.
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render buffer "$pages/buffer.html" --render --gpu-first)
	judge buffer $? buffer
	(BROWSER_WEBGPU=1 VM_GC_MOVE=64 VM_GC_BODIES=1
		settle=60000
		export BROWSER_WEBGPU VM_GC_MOVE VM_GC_BODIES
		render buffer-moving "$pages/buffer.html" --render --gpu-first)
	judge buffer-moving $? buffer
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render buffer-threads "$pages/buffer.html" --render --async --gpu-first --threads)
	judge buffer-threads $? buffer

	# 32 GiB of mappings let go take what 3 GiB of them did.
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render buffer-short "file://$pages/buffer.html?200" --render --gpu-first)
	judge buffer-short $? buffer
	short=$(tail -1 "$work/buffer-short.rss")
	long=$(tail -1 "$work/buffer.rss")
	if [ "$long" -gt $((short * 2)) ]; then
		echo "FAIL: buffer: ${long} KiB against ${short} KiB"
		failures=$((failures + 1))
	else
		echo "ok: buffer: ${long} KiB against ${short} KiB"
	fi
fi

# Counts the lines of uncaptured errors an errors run wrote: of the buffer warned, of the buffers flood and the line that
# no more are shown, of the device let go of, of the removed frame's device, and in all.
lines() {
	run=$1
	log=$work/$run.log
	warned=$(grep -c '^console: WebGPU: uncaptured validation error: .*warned' "$log")
	flood=$(grep -c '^console: WebGPU: uncaptured validation error: .*flood' "$log")
	more=$(grep -c '^console: WebGPU: further errors of this device are not shown' "$log")
	letgo=$(grep -c '^console: WebGPU: uncaptured validation error: .*letgo' "$log")
	frame=$(grep -c '^console: WebGPU: uncaptured validation error: .*"frame"' "$log")
	all=$(grep -c '^console: WebGPU: uncaptured ' "$log")
	if [ "$warned" -ne 1 ] || [ "$flood" -ne 32 ] || [ "$more" -ne 1 ] || [ "$letgo" -ne 1 ] || [ "$frame" -ne 1 ] || [ "$all" -ne 35 ]; then
		echo "FAIL: $run lines (warned $warned, flood $flood, more $more, let go $letgo, frame $frame, all $all)"
		failures=$((failures + 1))
	else
		echo "ok: $run lines"
	fi
}

if wanted errors; then
	# The errors, their scopes and their events, as usual, as the collector moves and on the view's own threads.
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render errors "$pages/errors.html" --render --gpu-first)
	judge errors $? errors
	lines errors
	(BROWSER_WEBGPU=1 VM_GC_MOVE=64 VM_GC_BODIES=1
		settle=60000
		export BROWSER_WEBGPU VM_GC_MOVE VM_GC_BODIES
		render errors-moving "$pages/errors.html" --render --gpu-first)
	judge errors-moving $? errors
	lines errors-moving
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render errors-threads "$pages/errors.html" --render --async --gpu-first --threads)
	judge errors-threads $? errors
	lines errors-threads
fi

if wanted pipeline; then
	# Shader modules, layouts, bind groups and compute pipelines, as usual, as the collector moves and on the view's own
	# threads.
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render pipeline "$pages/pipeline.html" --render --gpu-first)
	judge pipeline $? pipeline
	(BROWSER_WEBGPU=1 VM_GC_MOVE=64 VM_GC_BODIES=1
		settle=60000
		export BROWSER_WEBGPU VM_GC_MOVE VM_GC_BODIES
		render pipeline-moving "$pages/pipeline.html" --render --gpu-first)
	judge pipeline-moving $? pipeline
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render pipeline-threads "$pages/pipeline.html" --render --async --gpu-first --threads)
	judge pipeline-threads $? pipeline
fi

if wanted encoder; then
	# Command encoders, compute passes and submit, and compute carried out to the end, as usual, as the collector moves
	# and on the view's own threads.
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render encoder "$pages/encoder.html" --render --gpu-first)
	judge encoder $? encoder whole
	(BROWSER_WEBGPU=1 VM_GC_MOVE=64 VM_GC_BODIES=1
		settle=60000
		export BROWSER_WEBGPU VM_GC_MOVE VM_GC_BODIES
		render encoder-moving "$pages/encoder.html" --render --gpu-first)
	judge encoder-moving $? encoder whole
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render encoder-threads "$pages/encoder.html" --render --async --gpu-first --threads)
	judge encoder-threads $? encoder whole
fi

if wanted texture; then
	# Textures and their views, as usual, as the collector moves and on the view's own threads.
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render texture "$pages/texture.html" --render --gpu-first)
	judge texture $? texture
	(BROWSER_WEBGPU=1 VM_GC_MOVE=64 VM_GC_BODIES=1
		settle=60000
		export BROWSER_WEBGPU VM_GC_MOVE VM_GC_BODIES
		render texture-moving "$pages/texture.html" --render --gpu-first)
	judge texture-moving $? texture
	(BROWSER_WEBGPU=1; settle=60000; export BROWSER_WEBGPU; render texture-threads "$pages/texture.html" --render --async --gpu-first --threads)
	judge texture-threads $? texture
fi

if [ "$failures" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
