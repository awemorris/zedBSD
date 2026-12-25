#!/bin/sh
# Builds tests/backing-claim-host-test.c and runs its scenarios.
#
#   sh tests/backing-claim-host-test.sh [WORKDIR]
#
# Built with the sanitizers of SAN (default: address,undefined; use thread for
# ThreadSanitizer) by CC (default: clang; gcc works too).  SRC (default:
# src/kern/block/backing-claim.c of this tree) names the registry to test; the
# mutation script points it at a mutated copy.  Every scenario runs even after
# one failed, each in a process of its own with a limit of LIMIT seconds
# (default: 120).
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${SRC:-$ROOT/src/kern/block/backing-claim.c}
CC=${CC:-clang}
SAN=${SAN:-address,undefined}
LIMIT=${LIMIT:-120}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/backing-claim.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The compiler's own headers: clang and gcc name their directory differently.
# gcc warns that ThreadSanitizer does not model a memory fence a header uses.
extra=
if resource=$("$CC" -print-resource-dir 2>/dev/null); then
	headers=$resource/include
else
	headers=$("$CC" -print-file-name=include)
	extra=-Wno-tsan
fi

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$headers" -DKERN_UAPI_NATIVE \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize="$SAN" -fno-sanitize-recover=all $extra \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    "$SRC" "$ROOT/tests/backing-claim-host-test.c" -lpthread \
    -o "$WORK/test" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

failed=0
for name in $("$WORK/test"); do
	if TSAN_OPTIONS=halt_on_error=1 timeout "$LIMIT" "$WORK/test" "$name" >"$WORK/$name.log" 2>&1; then
		tail -n 1 "$WORK/$name.log"
	else
		echo "$name: FAIL ($(grep -m 1 -E 'FAIL|ERROR|WARNING|runtime error' "$WORK/$name.log"))"
		failed=1
	fi
done
if [ "$failed" -ne 0 ]; then
	echo "backing-claim-host-test: FAIL"
	exit 1
fi
echo "backing-claim-host-test: PASS"
