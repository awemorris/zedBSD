#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the compiler runtime's integer, conversion, complex-arithmetic and power files (the binary128 ones too, on the
# host's own binary128 type) with the host
# compiler three ways, runs the table test against each, and checks which
# object defines which name.  The last line is `rt-test: PASS (N vectors)` on
# success.
#
# Usage: sh run-host.sh [vectors-file...]
# Without arguments every table is run: vectors-int.txt, vectors-conv.txt, vectors-complex.txt and vectors-powi.txt, and the
# binary128 ones vectors-conv-tf.txt, vectors-complex-tf.txt and vectors-powi-tf.txt.

set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
rt="$root/src/libc/rt"
if [ $# -gt 0 ]; then
	vectors="$*"
else
	vectors="$here/vectors-int.txt $here/vectors-conv.txt $here/vectors-complex.txt $here/vectors-powi.txt $here/vectors-conv-tf.txt $here/vectors-complex-tf.txt $here/vectors-powi-tf.txt"
fi
work=${TMPDIR:-$root/build/tmp}/rt-test
cc=${CC:-gcc}

# The host's long double is the x87 type, so the binary128 files and the test name the host's _Float128 as the binary128 type.
cflags="-DRT_TF_TYPE=_Float128 -std=c11 -O1 -Wall -Wextra -Werror -Wmissing-prototypes -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-builtin -fno-tree-loop-distribute-patterns -ffp-contract=off -I$rt"
members="rt-helpers rt-conv-helpers rt-int32 rt-int64-div rt-int64 rt-int128 rt-trapv rt-conv rt-conv-xf rt-complex rt-complex-xf rt-powi rt-powi-xf rt-conv-tf rt-complex-tf rt-powi-tf"

fail() {
	echo "rt-test: FAIL: $*"
	exit 1
}

# Builds one variant: the runtime flags, the test flags, and the output directory.
build_variant() {
	variant=$1
	rt_extra=$2
	test_extra=$3
	dir="$work/$variant"
	mkdir -p "$dir"
	objects=""
	for member in $members; do
		$cc $cflags $rt_extra -c -o "$dir/$member.o" "$rt/$member.c" || fail "compile $member ($variant)"
		objects="$objects $dir/$member.o"
	done
	$cc $cflags $test_extra -c -o "$dir/rt-test.o" "$here/rt-test.c" || fail "compile rt-test ($variant)"
	$cc $cflags -o "$dir/rt-test" "$dir/rt-test.o" $objects || fail "link ($variant)"
}

rm -rf "$work"
mkdir -p "$work"

# A: the compiler's 128-bit types on both sides.
build_variant a "" ""
# B: the runtime on the two-half type, called with the two-half type.
build_variant b "-DRT_FORCE_PAIR" "-DRT_FORCE_PAIR"
# C: the runtime on the two-half type, called with the compiler's 128-bit types.
build_variant c "-DRT_FORCE_PAIR" "-DRT_TEST_CALL_INT128"

# The 64-bit division member defines the same names as the C library's file.
# That file is not part of the runtime, so it is compiled with the strict flags first and, if they reject it, plainly with a warning.
if ! $cc $cflags -c -o "$work/libc-int64.o" "$root/src/libc/int64.c" > "$work/libc-int64.log" 2>&1; then
	echo "rt-test: warning: libc int64.c is rejected by the strict flags ($(grep -c 'error:' "$work/libc-int64.log") errors, see $work/libc-int64.log); compiling it with -std=c11 -O1 only" >&2
	$cc -std=c11 -O1 -c -o "$work/libc-int64.o" "$root/src/libc/int64.c" || fail "compile libc int64.c"
fi
nm -g --defined-only "$work/a/rt-int64-div.o" | awk '{ print $3 }' | sort > "$work/names-rt-int64-div.txt"
nm -g --defined-only "$work/libc-int64.o" | awk '{ print $3 }' | sort > "$work/names-libc-int64.txt"
if ! diff "$work/names-rt-int64-div.txt" "$work/names-libc-int64.txt" > "$work/names-diff.txt"; then
	cat "$work/names-diff.txt"
	fail "rt-int64-div.o and libc int64.o define different names"
fi

# Either file can win a link, so the C library's file passes the same table as the runtime's: the table test is linked with
# it in the place of the runtime's member.
grep '^__\(div\|udiv\|mod\|umod\|mul\)di3 \|^__u\{0,1\}divmoddi4 \|^__\(ashl\|ashr\|lshr\)di3 ' "$here/vectors-int.txt" > "$work/vectors-libc-int64.txt"
[ -s "$work/vectors-libc-int64.txt" ] || fail "no vectors for the 64-bit functions"
objects=""
for member in $members; do
	if [ "$member" != rt-int64-div ]; then
		objects="$objects $work/a/$member.o"
	fi
done
$cc $cflags -o "$work/rt-test-libc" "$work/a/rt-test.o" "$work/libc-int64.o" $objects || fail "link with libc int64.o"
out=$("$work/rt-test-libc" "$work/vectors-libc-int64.txt") || { echo "$out" | tail -20; fail "libc int64.c differs from the runtime"; }
echo "libc int64.c: $out"

# The floating-point members need no library function, libm included: they refer to nothing but the compiler's own instrumentation.
for variant in a b c; do
	for member in rt-complex rt-complex-xf rt-powi rt-powi-xf; do
		if nm -u "$work/$variant/$member.o" | awk '{ print $2 }' | grep -v '^__\(asan\|ubsan\|sanitizer\)' > "$work/undefined.txt"; then
			cat "$work/undefined.txt"
			fail "$member ($variant) refers to a name it does not define"
		fi
	done
done

# The binary128 members refer only to the arithmetic and the comparisons of the type (which the compiler calls on a target
# without hardware for it), to the runtime's own helpers, and to the compiler's instrumentation.
for variant in a b c; do
	for member in rt-conv-tf rt-complex-tf rt-powi-tf; do
		nm -u "$work/$variant/$member.o" | awk '{ print $2 }' | grep -v '^__\(asan\|ubsan\|sanitizer\)' | grep -v '^__\(add\|sub\|mul\|div\)tf3$' | grep -v '^__\(eq\|ne\|lt\|le\|gt\|ge\|unord\)tf2$' | grep -v '^__\(fixtfsi\|floatditf\|floatsitf\)$' | grep -v '^__zedbsd_rt_' > "$work/undefined.txt" || true
		if [ -s "$work/undefined.txt" ]; then
			cat "$work/undefined.txt"
			fail "$member ($variant) refers to a name it should not"
		fi
	done
done

# No object defines a name that begins with rt_; the helpers carry the reserved prefix.
for variant in a b c; do
	for member in $members; do
		if nm --defined-only "$work/$variant/$member.o" | awk '{ print $3 }' | grep '^rt_' > "$work/plain.txt"; then
			cat "$work/plain.txt"
			fail "$member ($variant) defines a name that starts with rt_"
		fi
	done
done

# The runtime's own definitions are the ones in the test program, not the host library's.
for variant in a b c; do
	dir="$work/$variant"
	names=$(nm -g --defined-only $dir/rt-*.o | awk '$3 ~ /^__(div|udiv|mod|umod|mul|ashl|ashr|lshr|neg|cmp|ucmp|clz|ctz|ffs|parity|popcount|bswap|add|sub|abs|float|fix|powi)/ { print $3 }' | sort -u)
	trace=""
	for name in $names; do
		trace="$trace -Wl,-y,$name"
	done
	member_objects=""
	for member in $members; do
		member_objects="$member_objects $dir/$member.o"
	done
	$cc $cflags -o "$dir/rt-test-trace" "$dir/rt-test.o" $member_objects $trace > "$dir/trace.txt" 2>&1 || fail "link with trace ($variant)"
	for name in $names; do
		grep "definition of $name\$" "$dir/trace.txt" | grep -q "/rt-[a-z0-9-]*\.o" || fail "$name is not defined by a runtime object ($variant)"
	done
	if grep "definition of" "$dir/trace.txt" | grep -v "/rt-[a-z0-9-]*\.o" > "$dir/foreign.txt"; then
		cat "$dir/foreign.txt"
		fail "a traced name is defined outside the runtime ($variant)"
	fi
done

# Runs the table test on each variant.
total=""
for variant in a b c; do
	out=$("$work/$variant/rt-test" $vectors) || { echo "$out"; fail "variant $variant"; }
	echo "variant $variant: $out"
	total=$out
done

echo "$total"
