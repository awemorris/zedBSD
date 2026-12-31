#!/bin/sh
# Builds tests/overlayfs-sync-stopped-host-test.c with every host compiler
# found (gcc, clang), with AddressSanitizer and UndefinedBehaviorSanitizer,
# and runs it.
#
#   sh tests/overlayfs-sync-stopped-host-test.sh
#
# OVERLAY_SOURCE names another overlayfs.c to include instead of
# src/kern/fs/overlayfs.c (used by the mutation script).  Nothing is removed:
# each run makes a new directory under build/tmp for its binaries and logs.
# The last line is "overlayfs-sync-stopped-host-test.sh: PASS" or ": FAIL".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p build/tmp
SOURCE=${OVERLAY_SOURCE:-src/kern/fs/overlayfs.c}
WORK=$(mktemp -d "$ROOT/build/tmp/overlayfs-sync-stopped.XXXXXX")
echo "work directory: $WORK"
ran=0
failed=0

for cc in gcc clang; do
	command -v "$cc" >/dev/null 2>&1 || continue
	ran=$((ran + 1))
	if ! "$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -DO_EXEC=0x0003 -DKERN_OVERLAY_CONTENT_HOST_TEST \
	    -DOVERLAY_SOURCE="\"$SOURCE\"" -I. -Iinclude -Isrc -Isrc/kern \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    tests/overlayfs-sync-stopped-host-test.c \
	    -o "$WORK/test-$cc" >"$WORK/build-$cc.log" 2>&1; then
		echo "$cc: FAIL (build, see $WORK/build-$cc.log)"
		failed=1
		continue
	fi
	if timeout 60 "$WORK/test-$cc" >"$WORK/run-$cc.log" 2>&1 </dev/null; then
		echo "$cc: ok"
	else
		echo "$cc: FAIL"
		grep -E '^FAIL|ERROR|runtime error' "$WORK/run-$cc.log" | head -5
		failed=1
	fi
done

if [ "$ran" -eq 0 ] || [ "$failed" -ne 0 ]; then
	echo "overlayfs-sync-stopped-host-test.sh: FAIL"
	exit 1
fi
echo "overlayfs-sync-stopped-host-test.sh: PASS"
