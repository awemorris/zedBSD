#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks the shape of the OpenMP runtime's tree: frozen headers, headers
# that compile alone, warning-free sources with gcc and clang, the export
# list against the headers, and comments free of development records.
#
# usage: [BASE=<commit>] [ZOMP_CC=<cc> [ZOMP_CC_FLAGS=<flags>]]
#        sh userland/base/zomp/tests/check-skeleton.sh
#
# 1. With BASE, no header of userland/base/zomp differs from BASE (a header
#    added since BASE is not frozen yet).
# 2. Every header compiles alone with gcc and clang as C11; omp.h and
#    zomp.h also as C89 with -pedantic.  tests/check_omp_h.c (omp.h as a
#    program uses it) compiles with gcc and clang as C89, C99, C11, C17
#    and C23, with g++ and clang++ as C++11 and C++17, and, with ZOMP_CC,
#    with that compiler (the system's cc, given its flags such as
#    --sysroot in ZOMP_CC_FLAGS) as C89 to C23.
# 3. Every .c file (the runtime, the test hooks with ZOMP_TEST with and
#    without ZOMP_TEST_JITTER, the tests) compiles with gcc and clang with
#    no warning.
# 4. exports.map names exactly the routines omp.h and zomp.h declare and
#    __zomp_abi_v1.
# 5. The remaining unwritten bodies are counted (ZOMP_STUB(), CHECK_TODO()).
# 6. No comment or string names design documents, sections, questions,
#    phases or plan paths.
# The last line is "check-skeleton: PASS" or "check-skeleton: FAIL <why>".
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
zomp_dir=$(cd "$script_dir/.." && pwd)
tree=$(cd "$zomp_dir/../../.." && pwd)
outdir=$tree/build/zomp-skeleton
flags="-std=c11 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -pthread -I $zomp_dir"
failures=

mkdir -p "$outdir"
cd "$zomp_dir" || exit 2

headers=$(ls *.h)
sources=$(ls *.c tests/*.c)

# 1. The headers against BASE.
if [ -n "${BASE:-}" ]; then
	if ! git -C "$tree" diff --quiet --diff-filter=a "$BASE" -- $(for header in $headers; do echo "userland/base/zomp/$header"; done); then
		git -C "$tree" diff --stat --diff-filter=a "$BASE" -- $(for header in $headers; do echo "userland/base/zomp/$header"; done)
		failures="$failures frozen-headers"
	fi
fi

# 2. Every header alone, with both compilers.
for header in $headers; do
	for compiler in gcc clang; do
		if ! printf '#include "%s"\n' "$header" | $compiler $flags -fsyntax-only -x c - > "$outdir/header.log" 2>&1; then
			echo "header does not compile alone with $compiler: $header"
			cat "$outdir/header.log"
			failures="$failures header:$header"
		fi
	done
done
for header in omp.h zomp.h; do
	for compiler in gcc clang; do
		if ! printf '#include "%s"\n' "$header" | $compiler -std=c89 -pedantic -Wall -Wextra -Werror -I "$zomp_dir" -fsyntax-only -x c - > "$outdir/header.log" 2>&1; then
			echo "header does not compile alone as C89 with $compiler: $header"
			cat "$outdir/header.log"
			failures="$failures c89:$header"
		fi
	done
done
for compiler in gcc clang; do
	for standard in c89 c99 c11 c17 c2x; do
		if ! $compiler -std=$standard -pedantic -Wall -Wextra -Werror -fsyntax-only tests/check_omp_h.c > "$outdir/header.log" 2>&1; then
			echo "tests/check_omp_h.c does not compile as $standard with $compiler"
			cat "$outdir/header.log"
			failures="$failures $standard:omp.h"
		fi
	done
done
for compiler in g++ clang++; do
	for standard in c++11 c++17; do
		if ! $compiler -std=$standard -pedantic -Wall -Wextra -Werror -fsyntax-only -x c++ tests/check_omp_h.c > "$outdir/header.log" 2>&1; then
			echo "tests/check_omp_h.c does not compile as $standard with $compiler"
			cat "$outdir/header.log"
			failures="$failures $standard:omp.h"
		fi
	done
done
if [ -n "${ZOMP_CC:-}" ]; then
	for standard in c89 c99 c11 c17 c23; do
		if ! $ZOMP_CC ${ZOMP_CC_FLAGS:-} -std=$standard -Wall -Werror -c tests/check_omp_h.c -o "$outdir/check_omp_h.o" > "$outdir/header.log" 2>&1; then
			echo "tests/check_omp_h.c does not compile as $standard with $ZOMP_CC"
			cat "$outdir/header.log"
			failures="$failures zomp-cc-$standard:omp.h"
		fi
	done
fi

# 3. Every source, with both compilers, warnings as errors.
for source in $sources; do
	object=$outdir/$(echo "$source" | tr / _ | sed 's/\.c$/.o/')
	extra=
	case $source in
	zomp_test.c | tests/*) extra="-DZOMP_TEST -DZOMP_TEST_JITTER" ;;
	esac
	for compiler in gcc clang; do
		if ! $compiler $flags $extra -c "$source" -o "$object" > "$outdir/source.log" 2>&1; then
			echo "source does not compile cleanly with $compiler: $source"
			cat "$outdir/source.log"
			failures="$failures source:$source"
		fi
	done
done

# The test hooks also without the jitter, as the plain test build compiles them.
for compiler in gcc clang; do
	if ! $compiler $flags -DZOMP_TEST -c zomp_test.c -o "$outdir/zomp_test_plain.o" > "$outdir/source.log" 2>&1; then
		echo "source does not compile cleanly with $compiler without the jitter: zomp_test.c"
		cat "$outdir/source.log"
		failures="$failures source:zomp_test.c"
	fi
done

# 4. The export list against the declarations of the two public headers.
grep -oE '\b(omp_[a-z_]+|__zomp_[a-z0-9_]+)\(' omp.h zomp.h | sed 's/^[^:]*://; s/($//' > "$outdir/declared.list"
echo __zomp_abi_v1 >> "$outdir/declared.list"
LC_ALL=C sort -u "$outdir/declared.list" > "$outdir/declared.sorted"
sed -n 's/^[[:space:]]*\([A-Za-z_][A-Za-z0-9_]*\);$/\1/p' exports.map | LC_ALL=C sort -u > "$outdir/exported.sorted"
if ! cmp -s "$outdir/declared.sorted" "$outdir/exported.sorted"; then
	echo "exports.map differs from the declarations (< declared, > exported):"
	diff "$outdir/declared.sorted" "$outdir/exported.sorted"
	failures="$failures exports"
fi

# 5. The remaining unwritten bodies.
stubs=$(cat $sources | grep -c 'ZOMP_STUB()')
todos=$(cat $sources | grep -c 'CHECK_TODO()')
echo "check-skeleton: ZOMP_STUB() $stubs, CHECK_TODO() $todos"

# 6. Development records in the sources.
if grep -nE '\.md|§|(^|[^\\A-Za-z0-9_])U[0-9]+\b|section [0-9]|request [0-9]|\bp0[0-9][0-9]\b|plan/|\bWS[0-9]+|BUG-[0-9]+' $headers $sources tests/run-host.sh Makefile ../zomp-static/Makefile exports.map > "$outdir/records.log"; then
	cat "$outdir/records.log"
	failures="$failures records"
fi

# Reports the result.
if [ -n "$failures" ]; then
	echo "check-skeleton: FAIL$failures"
	exit 1
fi
echo "check-skeleton: PASS"
exit 0
