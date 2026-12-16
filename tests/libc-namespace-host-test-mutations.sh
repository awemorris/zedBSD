#!/bin/sh
# Mutation check of tests/libc-namespace-host-test.sh.
#
#   sh tests/libc-namespace-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of include/ (a gate of a header
# or of features.h); the runner must FAIL for it.  The runner must PASS the
# unchanged headers first.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last
# line with the count; exits 1 if the unchanged headers fail, or any mutation
# survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/libc-namespace-mut}
RUNNER=$ROOT/tests/libc-namespace-host-test.sh
survived=0
n=0

mkdir -p "$WORK"

# Runs the runner on the headers in $1 (a copy of include/) with the work
# directory $2, for the headers $3 (a word list of table names).
run() {
	set -- "$1" "$2" $3
	include=$1
	work=$2
	shift 2
	headers=
	for name in "$@"; do
		headers="$headers --header $name"
	done
	# shellcheck disable=SC2086
	sh "$RUNNER" --include "$include" --work "$work" --cc host-clang --first-fail $headers
}

# The headers as they are must pass.
run "$ROOT/include" "$WORK/base" "float limits math stddef stdlib" >"$WORK/base.log" 2>&1
if [ $? -ne 0 ]; then
	echo "BASE: FAILED ($(tail -n 1 "$WORK/base.log"))"
	exit 1
fi
echo "BASE: $(tail -n 1 "$WORK/base.log")"

# mutate ID FILE HEADERS PERL-EXPRESSION: applies the expression to a copy of
# include/libc/FILE, then runs the runner for the table names HEADERS.
mutate() {
	id=$1
	file=$2
	tables=$3
	expr=$4
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir"
	cp -R "$ROOT/include" "$dir/"
	perl -0pi -e "$expr" "$dir/include/libc/$file"
	if cmp -s "$ROOT/include/libc/$file" "$dir/include/libc/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if run "$dir/include" "$dir/work" "$tables" >"$dir/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep '^FAIL: ' "$dir/run.log" | head -n 1 | cut -c1-90))"
	fi
}

# M1: math.h shows its C99 names to every mode.
mutate M1 math.h math 's/#if __LIBC_C99_VISIBLE\n/#if 1\n/'
# M2: math.h shows no C99 name to any mode.
mutate M2 math.h math 's/#if __LIBC_C99_VISIBLE\n/#if 0\n/'
# M3: stddef.h shows max_align_t to every mode.
mutate M3 stddef.h stddef 's/#if __LIBC_C11_VISIBLE\n/#if 1\n/'
# M4: stdlib.h shows lldiv_t and the C99 names to every mode.
mutate M4 stdlib.h stdlib 's/#if __LIBC_C99_VISIBLE\ntypedef struct/#if 1\ntypedef struct/'
# M5: stdlib.h shows the C11 names to every mode.
mutate M5 stdlib.h stdlib 's/#if __LIBC_C11_VISIBLE\nvoid \*aligned_alloc/#if 1\nvoid *aligned_alloc/'
# M6: stdlib.h shows atoll to every mode.
mutate M6 stdlib.h stdlib 's/#if __LIBC_C99_VISIBLE\nlong long atoll/#if 1\nlong long atoll/'
# M7: float.h shows DECIMAL_DIG and FLT_EVAL_METHOD to every mode.
mutate M7 float.h float 's/#if __LIBC_C99_VISIBLE\n/#if 1\n/'
# M8: limits.h shows LLONG_MAX and the others to every mode.
mutate M8 limits.h limits 's/#if __LIBC_C99_VISIBLE\n/#if 1\n/'
# M9: features.h does not ask for C99 names by _POSIX_C_SOURCE 200112.
mutate M9 features.h "math stdlib" 's/#elif defined\(_POSIX_C_SOURCE\) && \(_POSIX_C_SOURCE - 0\) >= 200112L\n#define __LIBC_C99_VISIBLE\t1\n//'
# M10: features.h does not ask for C11 names by POSIX.1-2024.
mutate M10 features.h "stddef stdlib" 's/#elif __KERN_POSIX_2024_VISIBLE\n#define __LIBC_C11_VISIBLE\t1\n//'
# M11: math.h's C90 name HUGE_VAL is hidden from strict C90 (inside the C99 block).
mutate M11 math.h math 's/#define HUGE_VAL \(\(double\)__builtin_inff\(\)\)\n/#if __LIBC_C99_VISIBLE\n#define HUGE_VAL ((double)__builtin_inff())\n#endif\n/'

echo "mutations: $n, survived or not applied: $survived"
[ "$survived" -eq 0 ]
