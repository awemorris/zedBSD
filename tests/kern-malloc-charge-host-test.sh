#!/bin/sh
# Builds and runs tests/kern-malloc-charge-host-test.c.
#
#   sh tests/kern-malloc-charge-host-test.sh [WORKDIR]
#
# The test includes src/kern/heap.c and src/kern/entry.c as they are.  It is
# built with every compiler named in CCS (default "clang"), with and without
# the sanitizers.
#
# TREE (default: the top of this tree) names the tree the sources and the test
# are read from; the mutation script points it at a mutated copy.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CCS=${CCS:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/kern-malloc-charge.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

status=0
for cc in $CCS; do
	command -v "$cc" >/dev/null 2>&1 || { echo "$cc: not found, skipped"; continue; }
	inc=$("$cc" -print-file-name=include 2>/dev/null)
	if [ "$cc" = clang ]; then
		inc=$(clang -print-resource-dir)/include
	fi
	for san in "" "-fsanitize=address,undefined -fno-sanitize-recover=all"; do
		tag="$cc-$([ -n "$san" ] && echo san || echo plain)"
		# shellcheck disable=SC2086
		if ! "$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		    -isystem "$inc" -DKERN_UAPI_NATIVE $san \
		    -ffunction-sections -fdata-sections \
		    -I"$WORK" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/kern" \
		    "$TREE/tests/kern-malloc-charge-host-test.c" -Wl,--gc-sections -o "$WORK/test-$tag" \
		    >"$WORK/build-$tag.log" 2>&1; then
			echo "$tag: BUILD FAILED (see $WORK/build-$tag.log)"
			status=1
			continue
		fi
		if timeout 120 "$WORK/test-$tag" >"$WORK/run-$tag.log" 2>&1; then
			echo "$tag: PASS"
		else
			echo "$tag: FAIL (see $WORK/run-$tag.log)"
			status=1
		fi
	done
done
exit $status
