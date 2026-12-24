#!/bin/sh
# Builds tests/libc-thread-exit-hw-test.c and its two libraries.
#
#   sh tests/libc-thread-exit-hw-test.sh host [WORKDIR]
#   sh tests/libc-thread-exit-hw-test.sh BUILD [WORKDIR]
#
# With "host" they are built for this machine and run.  With BUILD, the build
# directory of an x86_64 tree whose sysroot is made (build/x86_64), they are
# built for zedBSD and not run: copy the three files of WORKDIR to one directory
# of the system and run ./libc-thread-exit-hw-test there.
#
# The program is linked with the shared C library, and is the test of the ld.so
# and the libc.so of the system it runs on.  CLANG and LLD name other tools.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
if [ $# -lt 1 ]; then
	echo "usage: sh $0 host|BUILD [WORKDIR]" >&2
	exit 2
fi
KIND=$1
WORK=${2:-$ROOT/build/tmp/libc-thread-exit}
PROGRAM=$ROOT/tests/libc-thread-exit-hw-test.c
LIBRARY=$ROOT/tests/libc-thread-exit-hw-lib.c
WARNINGS="-std=c11 -O1 -g -Wall -Wextra -Werror"
mkdir -p "$WORK" || exit 2

# The sizes of the thread-local storage: less than a page, and five pages.
SMALL=-DLIBRARY_SIZE=64
LARGE=-DLIBRARY_SIZE=20000

if [ "$KIND" = host ]; then
	CC=${CC:-cc}
	$CC $WARNINGS -D_GNU_SOURCE $SMALL -fPIC -shared "$LIBRARY" -o "$WORK/libthreadexit1.so" || exit 2
	$CC $WARNINGS -D_GNU_SOURCE $LARGE -fPIC -shared "$LIBRARY" -o "$WORK/libthreadexit2.so" || exit 2
	$CC $WARNINGS -D_GNU_SOURCE -pthread "$PROGRAM" -o "$WORK/libc-thread-exit-hw-test" -ldl || exit 2
	"$WORK/libc-thread-exit-hw-test"
	exit $?
fi

CLANG=${CLANG:-$ROOT/build/llvm/bin/clang}
LLD=${LLD:-$ROOT/build/llvm/bin/ld.lld}
SYSROOT=$KIND/sysroot
LIB=$SYSROOT/usr/lib
if [ ! -f "$LIB/libc.so" ]; then
	echo "no sysroot in $KIND" >&2
	exit 2
fi
FLAGS="$WARNINGS --target=x86_64-unknown-zedbsd -mno-red-zone -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64
    -nostdinc -isystem $SYSROOT/usr/include -fPIC -fno-stack-protector -ftls-model=global-dynamic"

# library NUMBER SIZE: one of the two libraries.
library() {
	$CLANG $FLAGS "$2" -c "$LIBRARY" -o "$WORK/lib$1.o" || exit 2
	"$LLD" -m elf_x86_64 -shared -soname "libthreadexit$1.so" --hash-style=both -z now -z relro \
	    -o "$WORK/libthreadexit$1.so" "$WORK/lib$1.o" "$LIB/libc.so" || exit 2
}
library 1 "$SMALL"
library 2 "$LARGE"
$CLANG $FLAGS -c "$PROGRAM" -o "$WORK/program.o" || exit 2
"$LLD" -m elf_x86_64 -pie --allow-shlib-undefined --dynamic-linker /lib/ld.so --hash-style=both -z now -z relro -z stack-size=0x100000 \
    -o "$WORK/libc-thread-exit-hw-test" "$LIB/crt1.o" "$WORK/program.o" "$LIB/libc.so" || exit 2
echo "built in $WORK"
