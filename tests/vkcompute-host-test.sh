#!/bin/sh
# Builds userland/tests/vkcompute for this host and runs its checks on
# lavapipe, to show that the checks themselves are right.  The compute
# oracle, the graphics checks and the texture checks must pass, and under -n
# every one of them must fail.  Nothing is removed.  Last line: vkcompute-host-test: PASS or
# FAIL; without lavapipe or the Vulkan headers it prints NOT RUN and exits
# with 77.
#   sh tests/vkcompute-host-test.sh [OUTDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/vkcompute-host}
mkdir -p "$out" || exit 1
icd=/usr/share/vulkan/icd.d/lvp_icd.json

if [ ! -r "$icd" ]; then
	echo "vkcompute-host-test: NOT RUN (no lavapipe: $icd)"
	exit 77
fi
if [ ! -r /usr/include/vulkan/vulkan.h ]; then
	echo "vkcompute-host-test: NOT RUN (no Vulkan headers)"
	exit 77
fi

${CC:-cc} -std=gnu11 -O1 -Wall -Wextra -I userland/tests/vkcompute -o "$out/vkcompute" userland/tests/vkcompute/main.c -lvulkan -lm ||
	{ echo "vkcompute-host-test: FAIL (build)"; exit 1; }
VK_ICD_FILENAMES=$icd
export VK_ICD_FILENAMES
failures=0

# check NAME WANTED-STATUS LAST-LINE-PATTERN ARGUMENT...
check() {
	name=$1
	wanted=$2
	pattern=$3
	shift 3
	timeout 600 "$out/vkcompute" "$@" >"$out/$name.log" 2>&1
	status=$?
	last=$(tail -n 1 "$out/$name.log")
	if [ "$status" -ne "$wanted" ]; then
		echo "$name: FAIL (status $status, wanted $wanted): $last"
		failures=$((failures + 1))
		return
	fi
	if ! printf '%s\n' "$last" | grep -q "$pattern"; then
		echo "$name: FAIL (last line): $last"
		failures=$((failures + 1))
		return
	fi
	echo "$name: ok: $last"
}

check compute 0 'oracle PASS, \([0-9][0-9]*\)/\1 within limits, 0 beyond limits$' -a -f
check graphics 0 'graphics PASS, \([0-9][0-9]*\)/\1$' -g -f
check textures 0 'textures PASS, 15/15$' -x
check compute-negative 1 'oracle FAIL, 0/[1-9][0-9]* within limits, 0 beyond limits$' -a -f -n
check graphics-negative 1 'graphics FAIL, 0/[1-9][0-9]*$' -g -f -n
check textures-negative 1 'textures FAIL, 0/15$' -x -n

if [ "$failures" -ne 0 ]; then
	echo "vkcompute-host-test: FAIL"
	exit 1
fi
echo "vkcompute-host-test: PASS"
