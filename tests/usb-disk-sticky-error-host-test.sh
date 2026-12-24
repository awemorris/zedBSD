#!/bin/sh
# Builds tests/usb-disk-sticky-error-host-test.c for the Bulk-Only and the UAS
# driver and runs its scenarios.
#
#   sh tests/usb-disk-sticky-error-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the test and the kernel sources are read from.  Every scenario runs
# even after one failed, each in a process of its own.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/usb-disk-sticky-error.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# build NAME [OPTION...]: builds the test for one driver.  The parts of a driver
# the scenarios never enter (attach, detach, tracing) keep their calls
# unresolved; one that is reached after all ends the scenario with a crash.
build() {
	name=$1
	shift
	"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
	    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
	    -no-pie -Wl,--unresolved-symbols=ignore-all \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" "$@" \
	    "$TREE/tests/usb-disk-sticky-error-host-test.c" \
	    -o "$WORK/$name" >"$WORK/$name-build.log" 2>&1
}

failed=0
for driver in bot uas; do
	define=-DTEST_DRIVER_BOT
	if [ "$driver" = uas ]; then
		define=-DTEST_DRIVER_UAS
	fi
	if ! build "$driver" "$define"; then
		echo "BUILD FAILED (see $WORK/$driver-build.log)"
		exit 1
	fi
	for name in $("$WORK/$driver"); do
		if timeout 60 "$WORK/$driver" "$name" >"$WORK/$driver-$name.log" 2>&1; then
			echo "$driver $(tail -n 1 "$WORK/$driver-$name.log")"
		else
			echo "$driver $name: FAIL ($(grep -m 1 FAIL "$WORK/$driver-$name.log"))"
			failed=1
		fi
	done
done
if [ "$failed" -ne 0 ]; then
	echo "usb-disk-sticky-error-host-test: FAIL"
	exit 1
fi
echo "usb-disk-sticky-error-host-test: PASS"
