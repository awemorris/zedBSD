#!/bin/sh
# Builds ar, nm, ranlib, strip, objcopy and readelf on the host and checks
# that --version exits with status 0 and writes one line matching the other
# base utilities (without claiming GNU).
#
#   sh tests/base-binutils-version-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 2
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK" || exit 2
else
	WORK=$(mktemp -d "$ROOT/build/tmp/base-binutils-version.XXXXXX") || exit 2
fi
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"
BIN="$WORK/bin"
mkdir -p "$BIN" || exit 2

CC=${CC:-cc}
FLAGS="-O1 -Wall -Wextra -Werror -D_GNU_SOURCE -I$ROOT -I$ROOT/userland/base/common -include $ROOT/tests/host-getprogname.h"
CMD="$ROOT/userland/base/common/command.c"

$CC $FLAGS "$ROOT/userland/base/ar/main.c" "$ROOT/userland/base/cc/lib/zc_args.c" "$ROOT/userland/base/common/archive.c" "$ROOT/userland/base/common/archive_index.c" "$ROOT/userland/base/common/elf_symbols.c" "$CMD" -o "$BIN/ar" || exit 2
$CC $FLAGS "$ROOT/userland/base/nm/main.c" "$ROOT/userland/base/common/archive.c" "$ROOT/userland/base/common/elf_symbols.c" "$CMD" -o "$BIN/nm" || exit 2
$CC $FLAGS "$ROOT/userland/base/ranlib/main.c" "$ROOT/userland/base/common/archive.c" "$ROOT/userland/base/common/archive_index.c" "$ROOT/userland/base/common/elf_symbols.c" -o "$BIN/ranlib" || exit 2
$CC $FLAGS "$ROOT/userland/base/strip/main.c" "$ROOT/userland/base/common/archive.c" "$ROOT/userland/base/common/archive_index.c" "$ROOT/userland/base/common/elf_strip.c" "$ROOT/userland/base/common/elf_symbols.c" -o "$BIN/strip" || exit 2
$CC $FLAGS "$ROOT/userland/base/objcopy/main.c" "$ROOT/userland/base/objcopy/binary.c" "$ROOT/userland/base/objcopy/elf32.c" "$ROOT/userland/base/objcopy/rewrite.c" "$ROOT/userland/base/objcopy/pe.c" "$ROOT/userland/base/common/elf_file.c" "$ROOT/userland/base/common/elf_strip.c" "$ROOT/userland/base/common/elf_symbols.c" -o "$BIN/objcopy" || exit 2
$CC $FLAGS "$ROOT/userland/base/readelf/main.c" "$ROOT/userland/base/readelf/names.c" "$ROOT/userland/base/common/elf_file.c" -o "$BIN/readelf" || exit 2

bad=0
all=0
for tool in ar nm ranlib strip objcopy readelf; do
	"$BIN/$tool" --version >"$WORK/$tool.out" 2>"$WORK/$tool.err"
	rc=$?
	all=$((all + 1))
	if [ "$rc" -ne 0 ]; then
		bad=$((bad + 1))
		echo "FAIL $tool-rc: want 0 got $rc"
	fi
	lines=$(wc -l < "$WORK/$tool.out" | tr -d ' ')
	all=$((all + 1))
	if [ "$lines" -ne 1 ]; then
		bad=$((bad + 1))
		echo "FAIL $tool-lines: want 1 got $lines"
	fi
	got=$(cat "$WORK/$tool.out")
	want="$tool (zedBSD) 1.0"
	all=$((all + 1))
	if [ "$got" != "$want" ]; then
		bad=$((bad + 1))
		echo "FAIL $tool-text: want [$want] got [$got]"
	fi
	all=$((all + 1))
	if [ -s "$WORK/$tool.err" ]; then
		bad=$((bad + 1))
		echo "FAIL $tool-stderr: unexpected [$(cat "$WORK/$tool.err")]"
	fi
	all=$((all + 1))
	if grep -i -q GNU "$WORK/$tool.out"; then
		bad=$((bad + 1))
		echo "FAIL $tool-no-gnu: output mentions GNU"
	fi
done

if [ "$bad" -ne 0 ]; then
	echo "base-binutils-version-host-test: FAIL ($bad/$all)"
	exit 1
fi
echo "base-binutils-version-host-test: PASS ($all/$all)"
exit 0
