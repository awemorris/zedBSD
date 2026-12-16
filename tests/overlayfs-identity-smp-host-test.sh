#!/bin/sh
# Builds tests/overlayfs-identity-smp-host-test.c with every host compiler found (gcc, clang),
# once with AddressSanitizer and UndefinedBehaviorSanitizer and once without, and runs it.
#
#   sh tests/overlayfs-identity-smp-host-test.sh
#
# Run it from anywhere; it works from the root of its worktree.  OVERLAY_SOURCE names another
# overlayfs.c to include instead of src/kern/fs/overlayfs.c (the mutation script uses it).
# The test uses the driver's table lock and the identity use counts when the source has them,
# so it also builds against a source without them (it then reports what fails).
# Nothing is removed: each run makes a new directory under build/tmp for its binaries and logs.
# The last line is "overlayfs-identity-smp-host-test.sh: PASS" or ": FAIL".
# Exit status: 0 pass, 1 fail.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p build/tmp
SOURCE=${OVERLAY_SOURCE:-src/kern/fs/overlayfs.c}
WORK=$(mktemp -d "$ROOT/build/tmp/overlayfs-identity-smp.XXXXXX")
echo "work directory: $WORK"
ran=0
failed=0

DEFINES=
if grep -q 'overlay_table_lock' "$SOURCE"; then
	DEFINES="$DEFINES -DOVERLAY_HAS_TABLE_LOCK"
fi
if grep -q 'unsigned users;' "$SOURCE"; then
	DEFINES="$DEFINES -DOVERLAY_HAS_USERS"
fi

for cc in gcc clang; do
	command -v "$cc" >/dev/null 2>&1 || continue
	for mode in sanitize plain; do
		ran=$((ran + 1))
		name="$cc-$mode"
		if [ "$mode" = sanitize ]; then
			SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
		else
			SAN=
		fi
		# shellcheck disable=SC2086
		if ! "$cc" -std=gnu11 -O1 -g -pthread -Wall -Wextra -DO_EXEC=0x0003 -DKERN_OVERLAY_CONTENT_HOST_TEST \
		    $DEFINES -DOVERLAY_SOURCE="\"$SOURCE\"" -I. -Iinclude -Isrc -Isrc/kern $SAN \
		    tests/overlayfs-identity-smp-host-test.c tests/overlayfs-identity-evict-host-stubs.c \
		    -o "$WORK/test-$name" >"$WORK/build-$name.log" 2>&1; then
			echo "$name: FAIL (build, see $WORK/build-$name.log)"
			failed=1
			continue
		fi
		if grep -q 'warning:' "$WORK/build-$name.log"; then
			echo "$name: FAIL (warning, see $WORK/build-$name.log)"
			failed=1
			continue
		fi
		if timeout 300 "$WORK/test-$name" >"$WORK/run-$name.log" 2>&1 </dev/null; then
			echo "$name: ok"
		else
			echo "$name: FAIL (see $WORK/run-$name.log)"
			grep -E '^FAIL|ERROR|runtime error' "$WORK/run-$name.log" | head -8
			failed=1
		fi
	done
done

if [ "$ran" -eq 0 ] || [ "$failed" -ne 0 ]; then
	echo "overlayfs-identity-smp-host-test.sh: FAIL"
	exit 1
fi
echo "overlayfs-identity-smp-host-test.sh: PASS"
