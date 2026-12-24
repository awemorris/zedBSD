#!/bin/sh
# Builds the stdio of src/libc for the host over a small stand-in kernel and
# runs tests/libc-stdio-eof-host-test.c against it: what a stream does once its
# end-of-file indicator is set.
#
#   sh tests/libc-stdio-eof-host-test.sh
#
# The library's files are compiled with the headers of zedBSD, and every public
# name they define is changed to zed_<name>, so that the host's C library is
# left alone.
#
# Environment:
#   WORK=DIR      where the objects go (build/tmp/libc-stdio-eof)
#   POSIX_C=FILE  the posix.c to test (the mutation check gives a copy)
#   STDIO_C=FILE  the stdio.c to test
#
# The last line is `libc-stdio-eof-host-test: PASS` or `FAIL` (exit 1);
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${WORK:-$ROOT/build/tmp/libc-stdio-eof}
POSIX_C=${POSIX_C:-$ROOT/src/libc/posix.c}
STDIO_C=${STDIO_C:-$ROOT/src/libc/stdio.c}
NAME=libc-stdio-eof-host-test
mkdir -p "$WORK/names" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"

LIBRARY_FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -ffreestanding -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT -I$ROOT/include -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
SOURCES="$POSIX_C $STDIO_C $ROOT/src/libc/stdio-extra.c $ROOT/src/libc/wide.c $ROOT/src/libc/wide-extra.c $ROOT/src/libc/scan.c $ROOT/src/libc/openbsd.c $ROOT/src/libc/memstream.c"

# The public names the files define, found by compiling them once.  The three
# after them are the test's own.
defines="-Dmbrtowc=zed_mbrtowc -Dmbsinit=zed_mbsinit -D__libc_mb_cur_max=zed_mb_cur_max"
for source in $SOURCES; do
	plain=$WORK/names/$(basename "$source" .c).o
	cc $LIBRARY_FLAGS -c "$source" -o "$plain" || exit 2
	for symbol in $(nm --defined-only -g "$plain" | awk 'NF == 3 { print $3 }'); do
		defines="$defines -D$symbol=zed_$symbol"
	done
done

# The library under its new names.
objects=
for source in $SOURCES; do
	object=$WORK/$(basename "$source" .c).o
	cc $LIBRARY_FLAGS $defines -c "$source" -o "$object" || exit 2
	objects="$objects $object"
done

# The test uses the host's headers.  What the library names and no case reaches stays unresolved.
cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -fno-pie -I"$ROOT/include" -c "$ROOT/tests/$NAME.c" -o "$WORK/test.o" || exit 2
cc -no-pie "$WORK/test.o" $objects -Wl,--unresolved-symbols=ignore-all -o "$WORK/test" || exit 2
if timeout 60 "$WORK/test"; then
	echo "$NAME: PASS"
	exit 0
fi
echo "$NAME: FAIL"
exit 1
