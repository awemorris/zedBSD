#!/bin/sh
# Builds src/libc's printf core and the stdio functions on top of it for the
# host, and runs tests/libc-printf-stdio-host-test.c against them: what each
# function does with a text of more than INT_MAX bytes.
#
#   sh tests/libc-printf-stdio-host-test.sh
#
# The library's files are compiled with the headers of zedBSD, and every public
# name they define is changed to zed_<name>.  The program is built twice: with
# AddressSanitizer and UndefinedBehaviorSanitizer for the cases that need no
# large memory, and plain for those that write INT_MAX bytes (the host needs
# about 4 GiB free for them).
#
# Environment:
#   WORK=DIR    where the objects go (build/tmp/libc-printf-stdio)
#
# The last line is `libc-printf-stdio-host-test: PASS` or `FAIL` (exit 1);
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${WORK:-$ROOT/build/tmp/libc-printf-stdio}
NAME=libc-printf-stdio-host-test
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"

LIBRARY_FLAGS="-std=gnu11 -g -Wall -Wextra -Werror -ffreestanding -fno-builtin -nostdinc -isystem $ROOT/include/libc -I$ROOT -I$ROOT/include -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
RENAMES="-Dferaiseexcept=zed_feraiseexcept -Dfegetround=zed_fegetround -D__libc_errno_location=zed_errno_location"
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
SOURCES="src/libc/format.c src/libc/fpformat.c src/libc/stdio.c src/libc/stdio-extra.c"

# The public names the files define, found by compiling them once; stub.c's
# errno function is renamed by RENAMES.
mkdir -p "$WORK/names" || exit 2
defines=
for source in $SOURCES; do
	plain=$WORK/names/$(basename "$source" .c).o
	gcc $LIBRARY_FLAGS -O1 -c "$ROOT/$source" -o "$plain" || exit 2
	for symbol in $(nm --defined-only -g "$plain" | awk 'NF == 3 && $3 !~ /^__zedbsd_|^zed_/ && $3 != "__libc_errno_location" { print $3 }'); do
		defines="$defines -D$symbol=zed_$symbol"
	done
done

# build VARIANT FLAGS...
build() {
	out=$WORK/$1
	shift
	mkdir -p "$out" || return 2
	objects=
	for source in $SOURCES; do
		object=$out/$(basename "$source" .c).o
		gcc $LIBRARY_FLAGS "$@" $defines $RENAMES -c "$ROOT/$source" -o "$object" || return 2
		objects="$objects $object"
	done
	gcc $LIBRARY_FLAGS "$@" $RENAMES -c "$ROOT/tests/libc-longdouble/stub.c" -o "$out/stub.o" || return 2
	gcc -std=gnu11 -g -Wall -Wextra -Werror -I"$ROOT" "$@" -c "$ROOT/tests/libc-printf-stdio-host-test.c" -o "$out/test.o" || return 2
	gcc "$@" "$out/test.o" "$out/stub.o" $objects -lm -o "$out/test" || return 2
}

build san -O1 $SANITIZE || { echo "$NAME: cannot build"; exit 2; }
build plain -O2 || { echo "$NAME: cannot build"; exit 2; }

status=0
timeout 300 "$WORK/san/test" || status=1
timeout 900 "$WORK/plain/test" large || status=1
if [ "$status" -ne 0 ]; then
	echo "$NAME: FAIL"
	exit 1
fi
echo "$NAME: PASS"
exit 0
