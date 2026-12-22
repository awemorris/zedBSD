#!/bin/sh
# Builds and runs tests/vm-phys-take-host-test.c.
#
#   sh tests/vm-phys-take-host-test.sh [WORKDIR]
#
# The test includes src/kern/vm/phys.c and vm-commit-logic.c as they are, and
# include/kern/vm-phys-hal.h is read from the tree.  Built for 64 and 32 bits
# with every compiler named in CCS (default "clang"), with the sanitizers, and
# with and without CONFIG_VM_COMMIT_VERIFY (the debug build), and once (64
# bits) with VM_SPACE_MAP_RUN_PER_PAGE, as sparcv9 builds the header.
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
	for variant in plain verify perpage; do
	for bits in -m64 -m32; do
		[ "$variant" = perpage ] && [ "$bits" = -m32 ] && continue
		inc=$(clang -print-resource-dir)/include
		tag="$cc$bits-$variant"
		def=
		[ "$variant" = verify ] && def=-DCONFIG_VM_COMMIT_VERIFY=1
		[ "$variant" = perpage ] && def=-DVM_SPACE_MAP_RUN_PER_PAGE=1
		# shellcheck disable=SC2086
		if ! "$cc" $bits -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		    -isystem "$inc" -DKERN_UAPI_NATIVE $def -fsanitize=address,undefined \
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
done

# The pages of a task by machine, read from the header with each machine's
# own predefined macros: x86_64 23 and 1, arm64 12 and 7, riscv64 12 and 5,
# any other machine 23 and 7.
inc=$(clang -print-resource-dir)/include
for entry in x86_64-unknown-linux-gnu:23:1 aarch64-unknown-linux-gnu:12:7 \
    riscv64-unknown-linux-gnu:12:5 i686-unknown-linux-gnu:23:7 \
    riscv32-unknown-linux-gnu:23:7; do
	target=${entry%%:*}
	rest=${entry#*:}
	want_pages=${rest%%:*}
	want_window=${rest#*:}
	defs=$(clang --target="$target" -E -dM -ffreestanding -nostdinc -isystem "$inc" \
	    -DKERN_UAPI_NATIVE -I"$TREE/include" -I"$ROOT/include" -I"$ROOT/include/libc" \
	    -I"$ROOT/src" "$TREE/include/kern/vm-phys-hal.h" 2>/dev/null)
	got_pages=$(printf '%s\n' "$defs" | sed -n 's/^#define KERN_THREAD_HAL_PAGES \([0-9]*\)U$/\1/p')
	got_window=$(printf '%s\n' "$defs" | sed -n 's/^#define KERN_THREAD_HAL_WINDOW_PAGES \([0-9]*\)U$/\1/p')
	if [ "$got_pages" = "$want_pages" ] && [ "$got_window" = "$want_window" ]; then
		echo "$target: task pages $got_pages + $got_window PASS"
	else
		echo "$target: task pages $got_pages + $got_window, want $want_pages + $want_window FAIL"
		status=1
	fi
done

# The run of maps claims for each page on sparcv9 alone, read from the header
# with each machine's own predefined macros.
for entry in sparcv9-unknown-linux-gnu:1 x86_64-unknown-linux-gnu:0 \
    aarch64-unknown-linux-gnu:0 riscv64-unknown-linux-gnu:0 \
    i686-unknown-linux-gnu:0; do
	target=${entry%%:*}
	want=${entry#*:}
	defs=$(clang --target="$target" -E -dM -ffreestanding -nostdinc -isystem "$inc" \
	    -DKERN_UAPI_NATIVE -I"$TREE/include" -I"$ROOT/include" -I"$ROOT/include/libc" \
	    -I"$ROOT/src" "$TREE/include/kern/vm-phys-hal.h" 2>/dev/null)
	got=0
	printf '%s\n' "$defs" | grep -q '^#define VM_SPACE_MAP_RUN_PER_PAGE 1$' && got=1
	if [ "$got" = "$want" ]; then
		echo "$target: run per page $got PASS"
	else
		echo "$target: run per page $got, want $want FAIL"
		status=1
	fi
done
exit $status
