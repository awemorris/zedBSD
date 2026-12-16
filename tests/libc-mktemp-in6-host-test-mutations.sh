#!/bin/sh
# Mutation check for tests/libc-mktemp-in6-host-test.sh: each mutant of
# mktemp or IN6_ARE_ADDR_EQUAL must make the test FAIL.
#
#   sh tests/libc-mktemp-in6-host-test-mutations.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-mktemp-in6-mut}
mkdir -p "$WORK/netinet" || exit 2
bad=0

run() {
	name=$1; tempnam=$2; indir=$3
	out=$(sh "$ROOT/tests/libc-mktemp-in6-host-test.sh" "$tempnam" "$indir" "$WORK/build" 2>&1 | tail -1)
	case $out in
	*FAIL*) echo "killed   $name" ;;
	*) echo "SURVIVED $name ($out)"; bad=1 ;;
	esac
}

# The unmodified sources pass.
out=$(sh "$ROOT/tests/libc-mktemp-in6-host-test.sh" "$ROOT/src/libc/tempnam.c" "$ROOT/include/libc" "$WORK/build" 2>&1 | tail -1)
case $out in
*PASS*) echo "baseline PASS" ;;
*) echo "baseline did not pass: $out"; exit 2 ;;
esac

sed 's/if (lstat(path, &status) != 0) {/if (lstat(path, \&status) == 0) {/' "$ROOT/src/libc/tempnam.c" > "$WORK/m1.c"
cmp -s "$WORK/m1.c" "$ROOT/src/libc/tempnam.c" && { echo "mutant 1 did not apply"; exit 2; }
run "mktemp lstat test reversed" "$WORK/m1.c" "$ROOT/include/libc"

sed 's/if (errno == ENOENT)/if (errno != ENOENT)/' "$ROOT/src/libc/tempnam.c" > "$WORK/m2.c"
cmp -s "$WORK/m2.c" "$ROOT/src/libc/tempnam.c" && { echo "mutant 2 did not apply"; exit 2; }
run "mktemp ENOENT test reversed" "$WORK/m2.c" "$ROOT/include/libc"

sed 's/memcmp(path + length - 6U, "XXXXXX", 6U) != 0/memcmp(path + length - 6U, "XXXXXX", 6U) == 0/' "$ROOT/src/libc/tempnam.c" > "$WORK/m3.c"
cmp -s "$WORK/m3.c" "$ROOT/src/libc/tempnam.c" && { echo "mutant 3 did not apply"; exit 2; }
run "mktemp template test reversed" "$WORK/m3.c" "$ROOT/include/libc"

# Three words compared instead of four.
awk '/IN6_ARE_ADDR_EQUAL/ { m = 1 } m && /s6_addr32\[3\]/ && !done { sub(/s6_addr32\[3\]/, "s6_addr32[2]"); n++; if (n == 2) done = 1 } { print }' "$ROOT/include/libc/netinet/in.h" > "$WORK/netinet/in.h"
cmp -s "$WORK/netinet/in.h" "$ROOT/include/libc/netinet/in.h" && { echo "mutant 4 did not apply"; exit 2; }
run "IN6_ARE_ADDR_EQUAL compares three words" "$ROOT/src/libc/tempnam.c" "$WORK"

[ $bad -eq 0 ] && echo "libc-mktemp-in6-host-test-mutations: PASS" || { echo "libc-mktemp-in6-host-test-mutations: FAIL"; exit 1; }
