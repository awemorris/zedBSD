#!/bin/sh
# Builds and runs tests/usb-disk-deferred-error-host-test.c with sanitizers.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/usb-disk-deferred-error.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

if ! "$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
    -no-pie -Wl,--unresolved-symbols=ignore-all \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$TREE/include" -I"$TREE/include/libc" -I"$TREE/src" \
    "$TREE/tests/usb-disk-deferred-error-host-test.c" \
    -o "$WORK/uas-deferred" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	cat "$WORK/build.log"
	exit 1
fi

failed=0
for name in $("$WORK/uas-deferred"); do
	if timeout 60 "$WORK/uas-deferred" "$name" >"$WORK/$name.log" 2>&1; then
		echo "$(tail -n 1 "$WORK/$name.log")"
	else
		echo "$name: FAIL ($(grep -m 1 FAIL "$WORK/$name.log"))"
		failed=1
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "usb-disk-deferred-error-host-test: FAIL"
	exit 1
fi
echo "usb-disk-deferred-error-host-test: PASS"
