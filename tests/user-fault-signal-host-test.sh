#!/bin/sh
# Builds and runs tests/user-fault-signal-host-test.c.
#
#   sh tests/user-fault-signal-host-test.sh [WORKDIR]
#
# Built with the sanitizers.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/user-fault-signal.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    "$ROOT/tests/user-fault-signal-host-test.c" \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

ASAN_OPTIONS=detect_leaks=0 timeout 60 "$WORK/test"
status=$?
if [ "$status" -ne 0 ]; then
	echo "user-fault-signal-host-test: FAIL (status $status)"
	exit 1
fi
exit 0
