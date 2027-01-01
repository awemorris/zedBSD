#!/bin/sh
# Builds and runs tests/xe-resource-wait-host-test.c.
#
#   sh tests/xe-resource-wait-host-test.sh [WORKDIR]
#
# The test is linked with src/drivers/gpu/xe/resource.c as it is, plainly and
# with the sanitizers.
#
# SOURCE (default: the source of this tree) names another copy of resource.c.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  The last line is
# xe-resource-wait-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SOURCE=${SOURCE:-$ROOT/src/drivers/gpu/xe/resource.c}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/xe-resource-wait.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

status=0
for mode in plain sanitized; do
	extra=
	[ "$mode" = sanitized ] && extra="-fsanitize=address,undefined -fno-sanitize-recover=all"
	# shellcheck disable=SC2086
	if ! "${CC:-cc}" -std=gnu11 -O1 -g -Wall -Wextra -Werror $extra -ffunction-sections -fdata-sections \
	    -I"$ROOT/include" -I"$ROOT/src" -I"$ROOT/src/drivers/gpu/xe" \
	    "$ROOT/tests/xe-resource-wait-host-test.c" "$SOURCE" -Wl,--gc-sections \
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
	echo "xe-resource-wait-host-test: FAIL"
	exit 1
fi
echo "xe-resource-wait-host-test: PASS"
