#!/bin/sh
# Checks webglcontextcreationerror and the refusal of a site after its work lost the GPU's device on the Linux host, with
# the software Vulkan of Mesa.  tests/browser-webgl/refused.html is served on a port of this host's loopback (127.0.0.1
# and localhost are two sites) and loaded again after each loss; tests/browser-webgl/lose-device.c, loaded before the
# Vulkan loader, makes the first two devices the OpenGL ES library makes go, as GPU resets would.  Then a machine with
# no Vulkan driver is given no context.  The page prints WEBGL PASS name or WEBGL FAIL name why on the console and
# WEBGL DONE.  The files in WORK_DIR are written over, and none is removed.
# Last line: browser-webgl-refused-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-refused-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-refused}
name=browser-webgl-refused-host-test
mkdir -p "$work" || exit 1
failures=0
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if ! ${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -shared -fPIC \
    "$root/tests/browser-webgl/lose-device.c" -o "$work/lose-device.so" -pthread -ldl >"$work/build.log" 2>&1; then
	cat "$work/build.log"
	echo "$name: FAIL (build)"
	exit 1
fi

# The server of the page, on a port of its own, stopped at the end.
port=$((20000 + $$ % 20000))
/usr/bin/python3 -I -m http.server "$port" --bind 127.0.0.1 --directory "$root/tests/browser-webgl" >"$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
sleep 1

# Counts the lines of one run; each word after the run's status names a group of checks that must have passed.
judge() {
	run=$1
	status=$2
	shift 2
	log=$work/$run.log
	out=$work/$run.out
	fails=$(cat "$log" "$out" | grep -c '^console: WEBGL FAIL ')
	passes=$(cat "$log" "$out" | grep -c '^console: WEBGL PASS ')
	done=$(cat "$log" "$out" | grep -c '^console: WEBGL DONE')
	missing=
	for group in "$@"; do
		cat "$log" "$out" | grep -q "^console: WEBGL PASS $group " || missing="$missing [$group]"
	done
	if [ "$status" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ] || [ -n "$missing" ]; then
		echo "FAIL: $run (status $status, $passes passed, $fails failed, done $done)$missing"
		cat "$log" "$out" | grep '^console: WEBGL FAIL ' | head -20
		failures=$((failures + 1))
	else
		echo "ok: $run ($passes checks)"
	fi
}

VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
(
	BROWSER_WEBGL=1 KEILAND_VULKAN_NO_DEEPBIND=1 LD_PRELOAD=$work/lose-device.so WEBGL_LOSE_DEVICES=2 WEBGL_LOSE_AFTER=60
	export BROWSER_WEBGL KEILAND_VULKAN_NO_DEEPBIND LD_PRELOAD WEBGL_LOSE_DEVICES WEBGL_LOSE_AFTER
	cd "$work" && timeout 900 "$browser" --render-gpu --gpu-first --threads --follow=3 --settle-ms=20000 --output="refused.ppm" \
		--width=200 --height=120 "http://127.0.0.1:$port/refused.html?1" >refused.out 2>refused.log
)
status=$?
resets=$(grep -c '^lose-device: ' "$work/refused.log")
[ "$resets" -eq 2 ] || { echo "FAIL: $resets devices lost, not 2"; failures=$((failures + 1)); }
judge refused $status load1 loadframe load2 load3 load4

(
	BROWSER_WEBGL=1 VK_DRIVER_FILES=/nonexistent
	export BROWSER_WEBGL VK_DRIVER_FILES
	cd "$work" && timeout 300 "$browser" --render --settle-ms=1000 --output="nodevice.ppm" --width=200 --height=120 \
		"http://127.0.0.1:$port/refused.html#nodevice" >nodevice.out 2>nodevice.log
)
judge nodevice $? loadnodevice

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
