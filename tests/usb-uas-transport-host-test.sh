#!/bin/sh
# Builds tests/usb-uas-transport-host-test.c, the UAS disk driver over fake
# URBs, and runs its scenarios.
#
#   sh tests/usb-uas-transport-host-test.sh [WORKDIR]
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/usb-uas-transport.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The parts of the driver the scenarios never enter (attach, detach) keep their
# calls unresolved; one that is reached after all ends the scenario with a crash.
if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" \
    "$TREE/tests/usb-uas-transport-host-test.c" \
    -o "$WORK/uas-transport" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

failed=0
for name in $("$WORK/uas-transport"); do
	if timeout 60 "$WORK/uas-transport" "$name" >"$WORK/$name.log" 2>&1; then
		echo "$(tail -n 1 "$WORK/$name.log")"
	else
		echo "$name: FAIL ($(grep -m 1 FAIL "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "usb-uas-transport-host-test: FAIL"
	exit 1
fi
echo "usb-uas-transport-host-test: PASS"
