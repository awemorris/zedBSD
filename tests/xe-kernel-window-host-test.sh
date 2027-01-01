#!/bin/sh
# Builds and runs tests/xe-kernel-window-host-test.c.
#
#   sh tests/xe-kernel-window-host-test.sh [WORKDIR]
#
# The test is linked with vk-session.c and vk-batch.c of src/drivers/gpu/xe/vk
# as they are, plainly and with the sanitizers.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  The last line is
# xe-kernel-window-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
VK=$ROOT/src/drivers/gpu/xe/vk
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/xe-kernel-window.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

status=0
for mode in plain sanitized; do
	extra=
	[ "$mode" = sanitized ] && extra="-fsanitize=address,undefined -fno-sanitize-recover=all"
	# shellcheck disable=SC2086
	if ! "${CC:-cc}" -std=gnu11 -O1 -g -Wall -Wextra -Werror $extra -ffunction-sections -fdata-sections \
	    -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/src/drivers/gpu/xe" -I"$VK" \
	    "$ROOT/tests/xe-kernel-window-host-test.c" "$VK/vk-session.c" "$VK/vk-batch.c" -Wl,--gc-sections \
	    -o "$WORK/test-$mode" >"$WORK/build-$mode.log" 2>&1; then
		echo "$mode: BUILD FAILED (see $WORK/build-$mode.log)"
		status=1
		continue
	fi
	if timeout 60 "$WORK/test-$mode" >"$WORK/run-$mode.log" 2>&1; then
		echo "$mode: PASS"
	else
		grep '^FAIL' "$WORK/run-$mode.log"
		echo "$mode: FAIL (see $WORK/run-$mode.log)"
		status=1
	fi
done

if [ $status -ne 0 ]; then
	echo "xe-kernel-window-host-test: FAIL"
	exit 1
fi
echo "xe-kernel-window-host-test: PASS"
