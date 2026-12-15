#!/bin/sh
# Builds tests/overlayfs-identity-evict-host-test.c (BUG-899) with every host compiler found
# (gcc, clang), with AddressSanitizer and UndefinedBehaviorSanitizer, and runs it.
#
#   sh tests/overlayfs-identity-evict-host-test.sh
#
# Run it from anywhere; it works from the root of its worktree.  OVERLAY_SOURCE names another
# overlayfs.c to include instead of src/kern/fs/overlayfs.c (the mutation script uses it).
# Nothing is removed: each run makes a new directory under build/tmp for its binaries and logs.
# The last line is "overlayfs-identity-evict-host-test.sh: PASS" or ": FAIL".
# Exit status: 0 pass, 1 fail.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p build/tmp
SOURCE=${OVERLAY_SOURCE:-src/kern/fs/overlayfs.c}
WORK=$(mktemp -d "$ROOT/build/tmp/overlayfs-identity-evict.XXXXXX")
echo "work directory: $WORK"
ran=0
failed=0

for cc in gcc clang; do
	command -v "$cc" >/dev/null 2>&1 || continue
	ran=$((ran + 1))
	if ! "$cc" -std=gnu11 -O1 -g -Wall -Wextra -DO_EXEC=0x0003 -DKERN_OVERLAY_CONTENT_HOST_TEST \
	    -DOVERLAY_SOURCE="\"$SOURCE\"" -I. -Iinclude -Isrc -Isrc/kern \
	    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	    tests/overlayfs-identity-evict-host-test.c tests/overlayfs-identity-evict-host-stubs.c \
	    -o "$WORK/test-$cc" >"$WORK/build-$cc.log" 2>&1; then
		echo "$cc: FAIL (build, see $WORK/build-$cc.log)"
		failed=1
		continue
	fi
	if grep -q 'warning:' "$WORK/build-$cc.log"; then
		echo "$cc: FAIL (warning, see $WORK/build-$cc.log)"
		failed=1
		continue
	fi
	if timeout 120 "$WORK/test-$cc" >"$WORK/run-$cc.log" 2>&1 </dev/null; then
		echo "$cc: ok"
	else
		echo "$cc: FAIL"
		grep -E '^FAIL|ERROR|runtime error' "$WORK/run-$cc.log" | head -5
		failed=1
	fi
done

if [ "$ran" -eq 0 ] || [ "$failed" -ne 0 ]; then
	echo "overlayfs-identity-evict-host-test.sh: FAIL"
	exit 1
fi
echo "overlayfs-identity-evict-host-test.sh: PASS"
