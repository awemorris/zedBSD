#!/bin/sh
# Builds the stdio of src/libc for the host over a small stand-in kernel and
# runs tests/libc-stdio-signal-host-test.c against it: what a stream does when a
# signal cuts a read short.
#
#   sh tests/libc-stdio-signal-host-test.sh
#
# The library's files are compiled with the headers of zedBSD, and every public
# name they define is changed to zed_<name>, so that the host's C library is
# left alone.
#
# Environment:
#   WORK=DIR       where the objects go (build/tmp/libc-stdio-signal)
#   VARIANTS=LIST  which of gcc, clang, gcc-san and clang-san to run (all four)
#   POSIX_C=FILE   the posix.c to test (the mutation check gives a copy)
#   OPENBSD_C=FILE, STDIO_EXTRA_C=FILE, WIDE_C=FILE, WIDE_EXTRA_C=FILE,
#   SCAN_C=FILE    the other files that read, in the same way
#
# The last line is `libc-stdio-signal-host-test: PASS` or `FAIL` (exit 1);
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${WORK:-$ROOT/build/tmp/libc-stdio-signal}
VARIANTS=${VARIANTS:-gcc clang gcc-san clang-san}
POSIX_C=${POSIX_C:-$ROOT/src/libc/posix.c}
OPENBSD_C=${OPENBSD_C:-$ROOT/src/libc/openbsd.c}
STDIO_EXTRA_C=${STDIO_EXTRA_C:-$ROOT/src/libc/stdio-extra.c}
WIDE_C=${WIDE_C:-$ROOT/src/libc/wide.c}
WIDE_EXTRA_C=${WIDE_EXTRA_C:-$ROOT/src/libc/wide-extra.c}
SCAN_C=${SCAN_C:-$ROOT/src/libc/scan.c}
NAME=libc-stdio-signal-host-test
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"

LIBRARY_FLAGS="-std=gnu11 -O1 -g -Wall -Wextra -ffreestanding -fno-builtin -fno-pie -nostdinc -isystem $ROOT/include/libc -I$ROOT -I$ROOT/include -I$ROOT/src/libc -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
SOURCES="$POSIX_C $ROOT/src/libc/stdio.c $STDIO_EXTRA_C $WIDE_C $WIDE_EXTRA_C $SCAN_C $OPENBSD_C $ROOT/src/libc/memstream.c"

# run VARIANT: builds the library and the test with one compiler and runs it.
run() {
	variant=$1
	out=$WORK/$variant
	compiler=${variant%-san}
	extra=
	case $variant in
	*-san)
		extra=$SANITIZE
		;;
	esac
	mkdir -p "$out/names" || return 2

	# The public names the files define, found by compiling them once.  The
	# three after them are the test's own.
	defines="-Dmbrtowc=zed_mbrtowc -Dmbsinit=zed_mbsinit -D__libc_mb_cur_max=zed_mb_cur_max"
	for source in $SOURCES; do
		plain=$out/names/$(basename "$source" .c).o
		"$compiler" $LIBRARY_FLAGS -c "$source" -o "$plain" || return 2
		for symbol in $(nm --defined-only -g "$plain" | awk 'NF == 3 { print $3 }'); do
			defines="$defines -D$symbol=zed_$symbol"
		done
	done

	# The library under its new names.
	objects=
	for source in $SOURCES; do
		object=$out/$(basename "$source" .c).o
		"$compiler" $LIBRARY_FLAGS $extra $defines -c "$source" -o "$object" || return 2
		objects="$objects $object"
	done

	# The test uses the host's headers.  What the library names and no case
	# reaches stays unresolved.
	"$compiler" -std=gnu11 -O1 -g -Wall -Wextra -Werror -fno-pie $extra -I"$ROOT/include" -c "$ROOT/tests/$NAME.c" -o "$out/test.o" || return 2
	"$compiler" -no-pie $extra "$out/test.o" $objects -Wl,--unresolved-symbols=ignore-all -o "$out/test" || return 2
	timeout 60 "$out/test"
}

bad=0
for variant in $VARIANTS; do
	echo "== $variant"
	run "$variant"
	status=$?
	if [ "$status" -eq 2 ]; then
		echo "$NAME: cannot build with $variant"
		exit 2
	fi
	if [ "$status" -ne 0 ]; then
		bad=1
	fi
done

if [ "$bad" -eq 0 ]; then
	echo "$NAME: PASS"
	exit 0
fi
echo "$NAME: FAIL"
exit 1
