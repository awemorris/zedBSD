#!/bin/sh
# Builds the widths of characters for the host and runs
# tests/libc-wcwidth-host-test.c against them: src/libc/wide.c (with the tables
# of src/libc/columns.h), terminal's width.c, the line editor's char_width and
# the pager's measure, over every code point; changes lines in the line editor
# and in more, drawn by terminal's grid (screen.c); and draws a row in the pager.
#
#   sh tests/libc-wcwidth-host-test.sh [WORKDIR]
#
# SOURCE_ROOT names another copy of the sources (the mutation check uses it).
# Every public name wide.c defines is changed to zed_<name> so that the host's C
# library is left alone; the pager is built to call that wcwidth.  The last line
# is `libc-wcwidth-host-test: PASS` or `FAIL`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${SOURCE_ROOT:-$ROOT}
WORK=${1:-$ROOT/build/tmp/libc-wcwidth}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 2
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$SRC -I$ROOT/include -I$ROOT -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
HOST="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -fno-pie -I$SRC -I$ROOT"

$CC $CFLAGS -c "$SRC/src/libc/wide.c" -o "$WORK/wide-plain.o" || exit 2
defs=
for name in $(nm --defined-only -g "$WORK/wide-plain.o" | awk 'NF == 3 { print $3 }' | sort -u); do
	defs="$defs -D$name=zed_$name"
done
$CC $CFLAGS $defs -c "$SRC/src/libc/wide.c" -o "$WORK/wide.o" || exit 2
# The other parts use the host's headers.
$CC $HOST -I"$SRC/userland/desktop/terminal" -c "$SRC/userland/desktop/terminal/width.c" -o "$WORK/width.o" || exit 2
$CC $HOST -I"$SRC/userland/base/common" -Dwcwidth=zed_wcwidth -c "$ROOT/tests/libc-wcwidth-host-pager.c" -o "$WORK/pager.o" || exit 2
TERMINAL="-I$SRC/userland/desktop/terminal -I$ROOT/apps/keiland/include -I$ROOT/userland/desktop/libtruetype"
for part in screen marks; do
	$CC $HOST $TERMINAL -c "$SRC/userland/desktop/terminal/$part.c" -o "$WORK/$part.o" || exit 2
done
$CC $HOST -c "$SRC/userland/base/more/more-search.c" -o "$WORK/more-search.o" || exit 2
$CC $HOST $TERMINAL -c "$ROOT/tests/libc-wcwidth-host-more.c" -o "$WORK/more.o" || exit 2
$CC $HOST $TERMINAL -I"$SRC/userland/base/libedit" -c "$ROOT/tests/libc-wcwidth-host-readline.c" -o "$WORK/readline.o" || exit 2
$CC $HOST -c "$ROOT/tests/libc-wcwidth-host-test.c" -o "$WORK/test.o" || exit 2
$CC -no-pie "$WORK/test.o" "$WORK/wide.o" "$WORK/width.o" "$WORK/readline.o" "$WORK/pager.o" \
	"$WORK/screen.o" "$WORK/marks.o" "$WORK/more-search.o" "$WORK/more.o" \
	-Wl,--unresolved-symbols=ignore-all -o "$WORK/test" || exit 2

timeout 300 "$WORK/test"
status=$?
if [ "$status" -ne 0 ]; then
	echo "libc-wcwidth-host-test: FAIL"
	exit 1
fi
exit 0
