#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the front end of the host cc over every C source of bootloader/uefi
# for x86_64, the sources that include the firmware interface header and the
# kernel's boot header, and checks that none gives an error.  The sources
# are translated to assembly text only (-S), so the assembler is not used.
# The last line is "run-uefi-sweep: PASS (N sources)" or
# "run-uefi-sweep: FAIL (F failed)".
#
# usage: sh userland/base/cc/tests/run-uefi-sweep.sh [-b BINDIR] [-o OUTDIR]
#
# BINDIR is the directory of the host programs run-host.sh built (cc), by
# default build/ws425-host/bin of the tree.  OUTDIR holds the assembly text
# and the diagnostics, by default build/tmp/uefi-sweep of the tree.
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
tree=$(cd "$script_dir/../../../.." && pwd)
bindir=$tree/build/ws425-host/bin
outdir=$tree/build/tmp/uefi-sweep

while getopts b:o: option; do
	case $option in
	b) bindir=$OPTARG ;;
	o) outdir=$OPTARG ;;
	*) echo "usage: run-uefi-sweep.sh [-b BINDIR] [-o OUTDIR]" >&2; exit 2 ;;
	esac
done

if [ ! -x "$bindir/cc" ]; then
	echo "run-uefi-sweep: FAIL (no $bindir/cc)"
	exit 1
fi

mkdir -p "$outdir/sysroot"
cd "$tree" || exit 2

total=0
failed=0
for source in bootloader/uefi/*.c; do
	total=$((total + 1))
	name=$(basename "$source" .c)
	if ! "$bindir/cc" --sysroot="$outdir/sysroot" --target=x86_64-unknown-zedbsd -nostdinc -Iinclude/libc -Iinclude -I. -std=c11 -fPIE -Os -Wall -Wextra -S -o "$outdir/$name.s" "$source" > "$outdir/$name.log" 2>&1; then
		echo "$source FAIL"
		cat "$outdir/$name.log"
		failed=$((failed + 1))
	fi
done

if [ $failed -ne 0 ]; then
	echo "run-uefi-sweep: FAIL ($failed failed)"
	exit 1
fi
echo "run-uefi-sweep: PASS ($total sources)"
exit 0
