#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds and runs the host tests of the OpenMP runtime libzomp.
#
# usage: sh userland/base/zomp/tests/run-host.sh [-c CC] [-o OUTDIR] [-t] [-j] [-n] NAME... | all
#
# The runtime's sources and the test hooks (zomp_test.c) are compiled with
# the host compiler (default cc) as C11 with ZOMP_TEST defined, under
# AddressSanitizer and UndefinedBehaviorSanitizer, or under
# ThreadSanitizer with -t.  -j also defines ZOMP_TEST_JITTER (random
# yields between the runtime's steps).  -n defines ZOMP_TEST_WS_NARROW (the
# counters of worksharing 32 bits wide, as on a 32-bit target).  Each NAME (with or without the
# "test_zomp_" prefix) is tests/test_zomp_NAME.c, linked with those
# objects and run under timeout; it is judged by the last line of its
# output ("test_zomp_NAME: PASS n", "... TODO t" or "... FAIL f of n").
# "all" runs every test but the measurement (bench), which runs only by
# name.  The tests build and run one after another; a test program runs
# teams of at most four threads unless ZOMP_TEST_BIG=1 is set.
#
# The last line is "run-host: PASS (N tests, T todo)" or
# "run-host: FAIL (F failed)".
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
zomp_dir=$(cd "$script_dir/.." && pwd)
tree=$(cd "$zomp_dir/../../.." && pwd)

compiler=${HOSTCC:-cc}
outdir=
sanitizer=address,undefined
jitter=0
narrow=0
timeout_seconds=600

while getopts c:o:tjn option; do
	case $option in
	c) compiler=$OPTARG ;;
	o) outdir=$OPTARG ;;
	t) sanitizer=thread; timeout_seconds=1200 ;;
	j) jitter=1 ;;
	n) narrow=1 ;;
	*) echo "usage: run-host.sh [-c CC] [-o OUTDIR] [-t] [-j] [-n] NAME... | all" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))
if [ $# -eq 0 ]; then
	echo "usage: run-host.sh [-c CC] [-o OUTDIR] [-t] [-j] [-n] NAME... | all" >&2
	exit 2
fi

# Chooses the output directory from the build's kind unless one was given.
if [ -z "$outdir" ]; then
	outdir=$tree/build/zomp-host
	if [ "$sanitizer" = thread ]; then
		outdir=$outdir-tsan
	fi
	if [ $jitter -eq 1 ]; then
		outdir=$outdir-jitter
	fi
	if [ $narrow -eq 1 ]; then
		outdir=$outdir-narrow
	fi
fi
case $outdir in
/*) ;;
*) outdir=$(pwd)/$outdir ;;
esac

flags="-std=c11 -pedantic -D_POSIX_C_SOURCE=200809L -DZOMP_TEST -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer -pthread -fsanitize=$sanitizer -fno-sanitize-recover=all -I $zomp_dir"
if [ $jitter -eq 1 ]; then
	flags="$flags -DZOMP_TEST_JITTER"
fi
if [ $narrow -eq 1 ]; then
	flags="$flags -DZOMP_TEST_WS_NARROW"
fi

# The runtime's sources, in the order of the package's Makefile, and the test hooks.
sources="zomp_icv.c zomp_bar.c zomp_thr.c zomp_ws.c zomp_sync.c zomp_lock.c zomp_api.c zomp_test.c"

mkdir -p "$outdir/obj" "$outdir/bin" "$outdir/log"

# Compiles the runtime.
objects=
for source in $sources; do
	object=$outdir/obj/$(basename "$source" .c).o
	if ! $compiler $flags -c "$zomp_dir/$source" -o "$object" > "$outdir/log/$(basename "$source" .c).build" 2>&1; then
		cat "$outdir/log/$(basename "$source" .c).build"
		echo "run-host: FAIL (build of $source)"
		exit 1
	fi
	objects="$objects $object"
done

# Builds and runs one test; prints NAME PASS, TODO or FAIL and returns 0, 2 or 1.
run_test() {
	name=$1
	source=$script_dir/test_zomp_$name.c
	program=$outdir/bin/test_zomp_$name
	if [ ! -f "$source" ]; then
		echo "$name FAIL (no tests/test_zomp_$name.c)"
		return 1
	fi
	if ! $compiler $flags -o "$program" "$source" $objects > "$outdir/log/test_zomp_$name.build" 2>&1; then
		echo "$name FAIL (build, see $outdir/log/test_zomp_$name.build)"
		return 1
	fi
	timeout "$timeout_seconds" "$program" > "$outdir/log/test_zomp_$name.out" 2>&1
	status=$?
	last=$(tail -n 1 "$outdir/log/test_zomp_$name.out")
	case $last in
	"test_zomp_$name: PASS "*)
		if [ $status -eq 0 ]; then
			echo "$name PASS"
			return 0
		fi
		;;
	"test_zomp_$name: TODO "*)
		if [ $status -eq 0 ]; then
			echo "$name TODO"
			return 2
		fi
		;;
	esac
	echo "$name FAIL (status $status: $last)"
	return 1
}

# Chooses the tests to run.
names=
if [ "$1" = all ]; then
	for file in "$script_dir"/test_zomp_*.c; do
		name=$(basename "$file" .c)
		name=${name#test_zomp_}
		if [ "$name" = bench ]; then
			continue
		fi
		names="$names $name"
	done
else
	for name in "$@"; do
		name=${name#test_zomp_}
		names="$names $name"
	done
fi

# Runs the tests one after another and counts the outcomes.
passed=0
todo=0
failed=0
for name in $names; do
	run_test "$name"
	case $? in
	0) passed=$((passed + 1)) ;;
	2) todo=$((todo + 1)) ;;
	*) failed=$((failed + 1)) ;;
	esac
done

# Reports the result.
if [ $failed -ne 0 ]; then
	echo "run-host: FAIL ($failed failed)"
	exit 1
fi
echo "run-host: PASS ($((passed + todo)) tests, $todo todo)"
exit 0
