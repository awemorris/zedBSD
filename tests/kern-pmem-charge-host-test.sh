#!/bin/sh
# Builds and runs tests/kern-pmem-charge-host-test.c.
#
#   sh tests/kern-pmem-charge-host-test.sh [WORKDIR]
#
# The test includes src/kern/dev/pmem.c and src/kern/tmpfs/tmpfs-pages.c, and
# return_frames() cut out of src/kern/tmpfs/tmpfs.c.  It is built twice, with
# and without CONFIG_VM_COMMIT_VERIFY, and with every compiler named in CCS
# (default "clang gcc"; the sanitizers are used where the compiler has them).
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
CCS=${CCS:-"clang gcc"}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/kern-pmem-charge.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# Cuts return_frames() out of the tmpfs source.
awk '/^return_frames\(/ { on = 1; print "static void" } on { print } on && /^}/ { exit }' \
    "$TREE/src/kern/tmpfs/tmpfs.c" >"$WORK/return-frames.inc"
if ! grep -q 'kern_pmem_free' "$WORK/return-frames.inc"; then
	echo "return_frames() NOT FOUND"
	exit 1
fi

status=0
for cc in $CCS; do
	command -v "$cc" >/dev/null 2>&1 || { echo "$cc: not found, skipped"; continue; }
	inc=$("$cc" -print-file-name=include 2>/dev/null)
	if [ "$cc" = clang ]; then
		inc=$(clang -print-resource-dir)/include
	fi
	extra=
	[ "$cc" = gcc ] && extra=-Wno-maybe-uninitialized
	for verify in 0 1 2; do
		def=
		[ "$verify" = 1 ] && def=-DCONFIG_VM_COMMIT_VERIFY=1
		# The third pass reads the windows of arm64, where a view is at the direct-map alias.
		[ "$verify" = 2 ] && def=-DKERN_HAL_WINDOW_ARCH=2
		for san in "" "-fsanitize=address,undefined -fno-sanitize-recover=all"; do
			tag="$cc-v$verify-$([ -n "$san" ] && echo san || echo plain)"
			# shellcheck disable=SC2086
			if ! "$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
			    -isystem "$inc" -DKERN_UAPI_NATIVE $extra $def $san \
			    -I"$WORK" -I"$TREE/include" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
			    "$TREE/tests/kern-pmem-charge-host-test.c" -o "$WORK/test-$tag" \
			    >"$WORK/build-$tag.log" 2>&1; then
				if [ -n "$san" ] && grep -q "sanitize" "$WORK/build-$tag.log" 2>/dev/null &&
				    ! grep -q "error:.*\(pmem\|tmpfs\|kern\)" "$WORK/build-$tag.log"; then
					echo "$tag: sanitizer not available, skipped"
					continue
				fi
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
done
exit $status
