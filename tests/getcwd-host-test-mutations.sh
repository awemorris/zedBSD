#!/bin/sh
# Mutation check of tests/getcwd-host-test.c (BUG-802).
#
#   sh tests/getcwd-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/posix.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with the
# count; exits 1 if any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/getcwd-mut}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression with perl -0pe and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	perl -0pe "$expr" "$ROOT/src/libc/posix.c" > "$WORK/$id.c"
	if cmp -s "$ROOT/src/libc/posix.c" "$WORK/$id.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/getcwd-host-test.sh" "$WORK/$id.c" "$WORK/$id" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	fi
}

# M1: a kernel failure is not turned into NULL (the original bug).
mutate M1 's/\tif \(result == -1\) \{\n\t\tif \(p == NULL\)\n\t\t\tfree\(buffer\);\n\t\treturn NULL;\n\t\}\n//'
# M2: a null buffer is not allocated but handed to the kernel.
mutate M2 's/\tif \(p == NULL\) \{\n\t\tif \(n == 0\)\n\t\t\tsize = PATH_MAX;\n\t\tbuffer = malloc\(size\);/\tif (0) {\n\t\tif (n == 0)\n\t\t\tsize = PATH_MAX;\n\t\tbuffer = malloc(size);/'
# M3: a size of 0 for a caller's buffer is not EINVAL.
mutate M3 's/\tif \(p != NULL && n == 0\) \{\n\t\terrno = EINVAL;\n\t\treturn NULL;\n\t\}\n//'
# M4: a failed kernel call leaks the allocated buffer.
mutate M4 's/\t\tif \(p == NULL\)\n\t\t\tfree\(buffer\);\n//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
