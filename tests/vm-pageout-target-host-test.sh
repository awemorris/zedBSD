#!/bin/sh
# Builds and runs tests/vm-pageout-target-host-test.c.
#
#   sh tests/vm-pageout-target-host-test.sh [WORKDIR]
#
# pageout_pass() and vm_free_pages_exact() are cut out of
# src/kern/vm/pageout.c and included by the test; phys.c and
# vm-commit-logic.c are included as they are.  Built for 64 and 32 bits with
# every compiler named in CCS (default "clang"), with the sanitizers.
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-pageout-target.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# Cuts the two functions out of the page-out source.
awk '/^vm_free_pages_exact\(/ { on = 1; print "static size_t" } /^pageout_pass\(/ { on = 1; print "static int" } on { print } on && /^}/ { on = 0; print "" }' \
    "$TREE/src/kern/vm/pageout.c" >"$WORK/pass.inc"
if ! grep -q 'vm_free_min_pages' "$WORK/pass.inc" || ! grep -q 'hal_get_memstat' "$WORK/pass.inc"; then
	echo "pageout_pass() NOT FOUND"
	exit 1
fi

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
		    -I"$WORK" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/kern/vm" \
		    "$TREE/tests/vm-pageout-target-host-test.c" -Wl,--gc-sections -o "$WORK/test-$tag" \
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
