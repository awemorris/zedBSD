#!/bin/sh
# Builds and runs tests/vm-phys-take-host-test.c.
#
#   sh tests/vm-phys-take-host-test.sh [WORKDIR]
#
# The test includes src/kern/vm/phys.c and vm-commit-logic.c as they are, and
# include/kern/vm-phys-hal.h is read from the tree.  Built for 64 and 32 bits
# with every compiler named in CCS (default "clang"), with the sanitizers.
#
# TREE (default: the top of this tree) names the tree the sources, the header
# and the test are read from; the mutation script points it at a mutated copy.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CCS=${CCS:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-phys-take.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

status=0
for cc in $CCS; do
	command -v "$cc" >/dev/null 2>&1 || { echo "$cc: not found, skipped"; continue; }
	for bits in -m64 -m32; do
		inc=$(clang -print-resource-dir)/include
		tag="$cc$bits"
		# shellcheck disable=SC2086
		if ! "$cc" $bits -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		    -isystem "$inc" -DKERN_UAPI_NATIVE -fsanitize=address,undefined \
		    -fno-sanitize-recover=all -ffunction-sections -fdata-sections \
		    -I"$TREE/include" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
		    "$TREE/tests/vm-phys-take-host-test.c" -Wl,--gc-sections -o "$WORK/test-$tag" \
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
