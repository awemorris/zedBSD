#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks the shape of the C compiler tools' tree: the manifest, frozen
# headers, headers that compile alone, warning-free sources with gcc and
# clang, and comments free of development records.
#
# usage: [BASE=<commit>] sh userland/base/cc/tests/check-skeleton.sh
#
# 1. Every file of manifest.txt exists, and no source, header, script,
#    list, test data or man page under userland/base/cc is missing from it.
# 2. With BASE, no header of the manifest differs from BASE.
# 3. Every header compiles alone with gcc and clang.
# 4. Every .c file but the conformance test programs (tests/c90, c99, c17,
#    and the OpenMP programs of tests/omp) compiles with gcc and clang with
#    no warning, tests/omprun_tls.c as C11 and the others as C89.
# 5. The remaining unwritten bodies are counted (judged by stub-map.sh).
# 6. No comment or string names design documents, sections, questions,
#    requests, phases or plan paths.
# The last line is "check-skeleton: PASS" or "check-skeleton: FAIL <why>".
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
cc_dir=$(cd "$script_dir/.." && pwd)
tree=$(cd "$cc_dir/../../.." && pwd)
outdir=$tree/build/ws425-skeleton
flags="-std=c89 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -I $cc_dir"
failures=

mkdir -p "$outdir"
cd "$cc_dir" || exit 2

# 1. The manifest against the files.
missing=0
for file in $(cat tests/manifest.txt); do
	if [ ! -f "$file" ]; then
		echo "missing: $file"
		missing=$((missing + 1))
	fi
done
extra=0
for file in $(find . -type f \( -name '*.c' -o -name '*.h' -o -name '*.sh' -o -name '*.txt' -o -name '*.list' -o -name '*.ir' -o -name '*.s' -o -name '*.expect' -o -name Makefile -o -name '*.1' \) | sed 's|^\./||' | LC_ALL=C sort); do
	if ! grep -qx "$file" tests/manifest.txt; then
		echo "not in the manifest: $file"
		extra=$((extra + 1))
	fi
done
if [ $missing -ne 0 ] || [ $extra -ne 0 ]; then
	failures="$failures manifest"
fi

# 2. The headers against BASE (a header added since BASE is not frozen yet).
if [ -n "${BASE:-}" ]; then
	if ! git -C "$tree" diff --quiet --diff-filter=a "$BASE" -- $(grep '\.h$' tests/manifest.txt | sed "s|^|userland/base/cc/|"); then
		git -C "$tree" diff --stat --diff-filter=a "$BASE" -- $(grep '\.h$' tests/manifest.txt | sed "s|^|userland/base/cc/|")
		failures="$failures frozen-headers"
	fi
fi

# 3. Every header alone, with both compilers.
for header in $(grep '\.h$' tests/manifest.txt | grep -v '^tests/c[0-9][0-9]/'); do
	for compiler in gcc clang; do
		if ! printf '#include "%s"\n' "$header" | $compiler $flags -fsyntax-only -x c - > "$outdir/header.log" 2>&1; then
			echo "header does not compile alone with $compiler: $header"
			cat "$outdir/header.log"
			failures="$failures header:$header"
		fi
	done
done

# 4. Every source, with both compilers, warnings as errors.
for source in $(grep '\.c$' tests/manifest.txt | grep -v -e '^tests/c[0-9][0-9]/' -e '^tests/omp/' -e '^tests/omprun_tls\.c$'); do
	object=$outdir/$(echo "$source" | tr / _ | sed 's/\.c$/.o/')
	for compiler in gcc clang; do
		if ! $compiler $flags -c "$source" -o "$object" > "$outdir/source.log" 2>&1; then
			echo "source does not compile cleanly with $compiler: $source"
			cat "$outdir/source.log"
			failures="$failures source:$source"
		fi
	done
done
for compiler in gcc clang; do
	if ! $compiler $(echo "$flags" | sed 's/-std=c89/-std=c11/') -c tests/omprun_tls.c -o "$outdir/tests_omprun_tls.o" > "$outdir/source.log" 2>&1; then
		echo "source does not compile cleanly with $compiler: tests/omprun_tls.c"
		cat "$outdir/source.log"
		failures="$failures source:tests/omprun_tls.c"
	fi
done

# 5. The remaining unwritten bodies.
stubs=$(grep -c 'ZC_STUB()' $(grep '\.c$' tests/manifest.txt) | awk -F: '{ n += $2 } END { print n }')
statics=$(grep -c 'ZC_STUB_STATIC' $(grep '\.c$' tests/manifest.txt) | awk -F: '{ n += $2 } END { print n }')
todos=$(grep -c 'CHECK_TODO()' $(grep '\.c$' tests/manifest.txt) | awk -F: '{ n += $2 } END { print n }')
echo "check-skeleton: ZC_STUB() $stubs, ZC_STUB_STATIC $statics, CHECK_TODO() $todos"

# 6. Development records in the sources.
if grep -nE '\.md|§|(^|[^\\A-Za-z0-9_])U[0-9]+\b|section [0-9]|request [0-9]|\bp0[0-9][0-9]\b|plan/' $(grep -E '\.(c|h|sh)$' tests/manifest.txt | grep -vx 'tests/check-skeleton.sh') > "$outdir/records.log"; then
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
