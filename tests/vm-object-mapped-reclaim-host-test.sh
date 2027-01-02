#!/bin/sh
# Builds and runs tests/vm-object-mapped-reclaim-host-test.c.
#
#   sh tests/vm-object-mapped-reclaim-host-test.sh [WORKDIR]
#
# vm_object_reclaim_mapped() and the functions, constants and variables it
# uses are cut out of src/kern/vm/object-cache.c and included by the test.
# Built for 64 and 32 bits with every compiler named in CCS (default
# "clang"), with the sanitizers.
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/vm-object-mapped.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# Cuts the constants, the variables and the functions out of the object cache source.
awk '/^#define OBJECT_MAPPED_/ { print }
     /^static size_t mapped_turn_left;/ { print }
     /^static uint64_t mapped_turn_next;/ { print }
     /^vm_object_reclaim_mapped\(/ { on = 1; print "int" }
     /^mapped_turn_budget\(/ { on = 1; print "static size_t" }
     /^object_page_unused_mapped\(/ { on = 1; print "static int" }
     /^object_mapped_select\(/ { on = 1; print "static int" }
     /^object_mapped_revoke\(/ { on = 1; print "static void" }
     on { print } on && /^}/ { on = 0; print "" }' \
    "$TREE/src/kern/vm/object-cache.c" >"$WORK/mapped.inc"
if ! grep -q '^vm_object_reclaim_mapped(' "$WORK/mapped.inc" ||
    ! grep -q 'vm_object_clock_offer_locked' "$WORK/mapped.inc"; then
	echo "vm_object_reclaim_mapped() NOT FOUND"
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
		    -I"$WORK" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
		    -I"$TREE/src/kern/vm" \
		    "$TREE/tests/vm-object-mapped-reclaim-host-test.c" -Wl,--gc-sections -o "$WORK/test-$tag" \
		    >"$WORK/build-$tag.log" 2>&1; then
			echo "$tag: BUILD FAILED (see $WORK/build-$tag.log)"
			status=1
			continue
		fi
		if ASAN_OPTIONS=detect_leaks=0 timeout 120 "$WORK/test-$tag" >"$WORK/run-$tag.log" 2>&1; then
			echo "$tag: PASS"
		else
			echo "$tag: FAIL (see $WORK/run-$tag.log)"
			status=1
		fi
	done
done
exit $status
