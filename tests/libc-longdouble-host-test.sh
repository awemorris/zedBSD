#!/bin/sh
# Builds the long double code of src/libc for the host and runs the tests of
# tests/libc-longdouble against it.
#
#   sh tests/libc-longdouble-host-test.sh [PART...]
#
# PART is one of the names in the table below; without one every part runs.
# The library's files are compiled with the headers of zedBSD, and every public
# name they define is changed to zed_<name>, so the host's C library is left
# alone.  Each part is built and run with gcc and with clang, plain and under
# AddressSanitizer and UndefinedBehaviorSanitizer.  The expected values come
# from MPFR, which the host must have.
#
# Environment:
#   WORK=DIR    where the objects and the logs go (build/tmp/libc-longdouble)
#   SOURCE=DIR  a tree whose src/ is looked at before that of this tree; a
#               file it does not have is taken from here (for changed copies)
#   ZCC=FILE    a zcc for x86_64: the library's files are built with it as well
#   VARIANTS=   which of gcc, gcc-san, clang, clang-san and zcc to run
#
# The last line is `libc-longdouble-host-test: PASS`, `FAIL` (exit 1), or
# `INCOMPLETE` (exit 3) when a part has no test yet; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${WORK:-$ROOT/build/tmp/libc-longdouble}
SOURCE=${SOURCE:-$ROOT}
TESTS=$ROOT/tests/libc-longdouble
NAME=libc-longdouble-host-test
mkdir -p "$WORK" || exit 2
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"

# The library's flags are those of the target's build, with the host's pointer size.
LIBRARY_FLAGS="-std=gnu11 -g -Wall -Wextra -Werror -ffreestanding -fno-builtin -nostdinc -isystem $ROOT/include/libc -I$SOURCE -I$ROOT -I$ROOT/include -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64"
# What the library asks of the environment is answered by stub.c.
RENAMES="-Dferaiseexcept=zed_feraiseexcept -Dfegetround=zed_fegetround -D__libc_errno_location=zed_errno_location"
# The tests are ordinary programs of the host.
TEST_FLAGS="-std=gnu11 -g -Wall -Wextra -Werror -frounding-math -I$SOURCE -I$ROOT"
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"

# The library's files of each part; its test is tests/libc-longdouble/PART-test.c.
part_sources() {
	core="src/libc/fpformat.c src/libc/math/long-double-support.c"
	case $1 in
	oracle) echo "src/libc/fpformat.c" ;;
	format) echo "$core" ;;
	convert) echo "src/libc/fpformat.c src/libc/float-parse.c" ;;
	print) echo "src/libc/fpformat.c tests/libc-longdouble/print-hook.c" ;;
	classify) echo "$core src/libc/math/long-double-classify.c" ;;
	round) echo "$core src/libc/math/long-double-round.c" ;;
	remainder) echo "$core src/libc/math/long-double-remainder.c" ;;
	arith) echo "$core src/libc/math/long-double-arith.c" ;;
	scan) echo "src/libc/fpformat.c src/libc/float-parse.c src/libc/scan.c src/libc/wide-extra.c src/libc/format.c" ;;
	wrapper) echo "$core src/libc/math/long-double-classify.c src/libc/math/long-double-round.c src/libc/math/long-double-remainder.c src/libc/math/long-double-arith.c src/libc/math/long-double.c" ;;
	roundtrip) echo "src/libc/fpformat.c src/libc/float-parse.c tests/libc-longdouble/print-hook.c" ;;
	*) echo "$NAME: no part $1" >&2; return 1 ;;
	esac
}
ALL="oracle format convert print classify round remainder arith scan wrapper roundtrip"

# Prints the path of a source: that of SOURCE when it is there.
find_source() {
	if [ -f "$SOURCE/$1" ]; then
		echo "$SOURCE/$1"
	else
		echo "$ROOT/$1"
	fi
}

# build_and_run PART VARIANT: 0 passed, 1 failed, 2 cannot build.
build_and_run() {
	part=$1
	variant=$2
	out=$WORK/$part-$variant
	mkdir -p "$out" || return 2
	extra="-O2"
	link=
	case $variant in
	gcc) library_cc=gcc; test_cc=gcc ;;
	clang) library_cc=clang; test_cc=clang ;;
	gcc-san) library_cc=gcc; test_cc=gcc; extra="-O1 $SANITIZE"; link=$SANITIZE ;;
	clang-san) library_cc=clang; test_cc=clang; extra="-O1 $SANITIZE"; link=$SANITIZE ;;
	zcc) library_cc=$ZCC; test_cc=gcc; extra="-O2 --target=x86_64-unknown-zedbsd -fPIC" ;;
	*) echo "$NAME: no variant $variant" >&2; return 2 ;;
	esac

	# The public names the files define, found by compiling them once with gcc.
	sources=$(part_sources "$part") || return 2
	defines=
	for source in $sources; do
		plain=$out/plain-$(basename "$source" .c).o
		gcc $LIBRARY_FLAGS -O1 -c "$(find_source "$source")" -o "$plain" || return 2
		for symbol in $(nm --defined-only -g "$plain" | awk 'NF == 3 && $3 !~ /^__zedbsd_|^__libm_ld_|^zed_/ { print $3 }'); do
			defines="$defines -D$symbol=zed_$symbol"
		done
	done

	# The library's files and the stub, then the test with the headers of the host.
	objects=
	for source in $sources; do
		object=$out/$(basename "$source" .c).o
		$library_cc $LIBRARY_FLAGS $extra $defines $RENAMES -c "$(find_source "$source")" -o "$object" || return 2
		objects="$objects $object"
	done
	$test_cc $LIBRARY_FLAGS -O2 $link $RENAMES -c "$TESTS/stub.c" -o "$out/stub.o" || return 2
	$test_cc $TEST_FLAGS -O2 $link -c "$TESTS/testlib.c" -o "$out/testlib.o" || return 2
	$test_cc $TEST_FLAGS -O2 $link -c "$TESTS/$part-test.c" -o "$out/test.o" || return 2
	$test_cc $link "$out/test.o" "$out/testlib.o" "$out/stub.o" $objects -lmpfr -lgmp -lm -o "$out/test" || return 2

	# A time limit, because a wrong loop must not hold the script.
	timeout 900 "$out/test" > "$out/run.log" 2>&1
	result=$?
	tail -n 60 "$out/run.log" | sed "s/^/[$variant] /"
	if [ "$result" -ne 0 ]; then
		echo "[$variant] $part: exit status $result"
		return 1
	fi
	return 0
}

if ! echo '#include <mpfr.h>' | gcc -E -x c - > /dev/null 2>&1; then
	echo "$NAME: this host has no MPFR headers"
	exit 2
fi
VARIANTS=${VARIANTS:-gcc gcc-san clang clang-san${ZCC:+ zcc}}
status=0
missing=
for part in ${*:-$ALL}; do
	part_sources "$part" > /dev/null || exit 2
	if [ ! -f "$TESTS/$part-test.c" ]; then
		missing="$missing $part"
		continue
	fi
	for variant in $VARIANTS; do
		build_and_run "$part" "$variant"
		result=$?
		if [ "$result" -eq 2 ]; then
			echo "$NAME: cannot build $part with $variant"
			exit 2
		fi
		if [ "$result" -ne 0 ]; then
			status=1
		fi
	done
done
if [ "$status" -ne 0 ]; then
	echo "$NAME: FAIL"
	exit 1
fi
if [ -n "$missing" ]; then
	echo "$NAME: no test yet:$missing"
	echo "$NAME: INCOMPLETE"
	exit 3
fi
echo "$NAME: PASS"
exit 0
