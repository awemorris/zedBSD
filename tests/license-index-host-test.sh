#!/bin/sh
# Builds and runs tests/license-index-host-test.c against the reader of license indexes
# (userland/desktop/settings/licenses.c).
#
#   sh tests/license-index-host-test.sh [WORKDIR]
#
# 1. The builds: the reader as C89 with GCC and with Clang, all warnings errors, a build with AddressSanitizer
#    and UndefinedBehaviorSanitizer, and a 32-bit one with both (left out where the compiler cannot make 32-bit
#    programs).  The linker wraps malloc, calloc and realloc, so that the test can make them fail.
# 2. Every build reads the examples of tests/license-index/ and those that generate.py writes (the limits and the
#    files that cannot be opened) and compares with their expect, then runs the checks that have no example.
#
# A user that can open every file cannot have an unreadable file; the two cases of that are left out then.
# WORKDIR defaults to build/tmp/license-index-host and is reused.  The last line is `license-index-host-test: PASS`
# or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/license-index-host}
PY=${PYTHON:-/usr/bin/python3}
GCC=${GCC:-gcc}
CLANG=${CLANG:-clang}
SETTINGS=$ROOT/userland/desktop/settings
mkdir -p "$WORK/cases"
export ZEDBSD_DIRECT_PYTHON=1

# 1. The builds.
WARN="-Wall -Wextra -Wpedantic -Werror"
build()
{
	compiler=$1
	name=$2
	shift 2
	"$compiler" -std=c89 $WARN "$@" -c "$SETTINGS/licenses.c" -o "$WORK/$name.o"
	"$compiler" -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 $WARN "$@" -I "$SETTINGS" -c "$ROOT/tests/license-index-host-test.c" -o "$WORK/$name-test.o"
	"$compiler" "$@" -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc "$WORK/$name.o" "$WORK/$name-test.o" -o "$WORK/$name"
}
SANITIZE="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"
build "$GCC" gcc -O2
build "$CLANG" clang -O2
build "$GCC" asan $SANITIZE
names="gcc clang asan"
printf 'int main(void) { return 0; }\n' > "$WORK/probe.c"
if "$GCC" -m32 $SANITIZE "$WORK/probe.c" -o "$WORK/probe" 2> "$WORK/probe.log"; then
	build "$GCC" m32 -m32 $SANITIZE
	names="$names m32"
else
	echo "skip the 32-bit build: $GCC cannot make 32-bit programs"
fi
echo "ok   builds (warning free: $names)"

# 2. The examples.
"$PY" -I "$ROOT/tests/license-index/generate.py" "$WORK/cases"
root_user=0
if [ "$(id -u)" -eq 0 ]; then
	root_user=1
	echo "skip the unreadable cases: this user can open every file"
fi
set --
for expect in "$ROOT"/tests/license-index/*/expect "$WORK"/cases/*/expect; do
	directory=${expect%/expect}
	case "$root_user:$directory" in
	1:*/unreadable|1:*/unreadable-index) continue ;;
	esac
	set -- "$@" "$directory"
done

fail=0
for name in $names; do
	echo "== $name"
	ASAN_OPTIONS=detect_leaks=1 "$WORK/$name" "$@" || fail=1
	ASAN_OPTIONS=detect_leaks=1 "$WORK/$name" --unit || fail=1
done

# Leaves the cases with modes that can be copied and cleaned.
for leaf in "$WORK/cases/unreadable/D/LICENSE" "$WORK/cases/unreadable-index/D/+LICENSE"; do
	chmod 644 "$leaf"
done

if [ "$fail" -eq 0 ]; then
	echo "license-index-host-test: PASS"
else
	echo "license-index-host-test: FAIL"
	exit 1
fi
