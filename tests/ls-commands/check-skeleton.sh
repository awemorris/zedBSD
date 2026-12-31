#!/bin/bash
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks that the public headers of the ls* commands keep their shape.
#
# Usage: BASE=<commit> check-skeleton.sh
#
# Against BASE, the commit that fixed the headers, it checks that every
# header of the list below is unchanged.  Without BASE the comparison is
# skipped and the script says so.
#
# Independent of BASE it checks:
#   - every header of the list compiles on its own with cc and clang
#     (-std=gnu11 -Wall -Wextra -Werror), and with the tree's clang for
#     x86_64-unknown-zedbsd when build/x86_64/sysroot exists;
#   - every host-built source of the list compiles without a warning with cc
#     and clang.
#
# The last line is "check-skeleton: PASS" or "check-skeleton: FAIL".

set -u

DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$DIR/../.." && pwd)
BASE=${BASE:-}
status=0

HEADERS="
userland/base/common/lstable.h
userland/base/lscpu/lscpu.h
userland/base/lscpu/x86-cpuid.h
userland/base/lsipc/lsipc.h
userland/base/lsblk/collect.h
"
SOURCES="
userland/base/common/lstable.c
userland/base/lscpu/summary.c
userland/base/lscpu/x86-cpuid.c
userland/base/lsipc/posix.c
userland/base/lsipc/mqueue.c
userland/base/lsblk/collect.c
"

fail() {
	echo "FAIL: $*"
	status=1
}

cd "$ROOT" || { echo "check-skeleton: FAIL"; exit 1; }

if [ -n "$BASE" ] && ! git rev-parse --verify --quiet "$BASE^{commit}" >/dev/null; then
	fail "BASE $BASE is not a commit"
	BASE=
fi
if [ -z "$BASE" ]; then
	echo "note: BASE is not set; the comparison with the base is skipped"
fi

# The headers are unchanged since BASE.
for h in $HEADERS; do
	if [ ! -f "$h" ]; then
		fail "$h is missing"
		continue
	fi
	if [ -n "$BASE" ] && ! git diff --quiet "$BASE" -- "$h"; then
		fail "$h differs from BASE"
	fi
done

FLAGS="-std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -fsyntax-only -I . -isystem include"

# The headers on their own and the sources, with the host's compilers.
for cc in cc clang; do
	for h in $HEADERS; do
		if ! out=$(printf '#include "%s"\n' "$h" | $cc $FLAGS -x c - 2>&1); then
			fail "$cc: $h does not compile on its own"
			printf '%s\n' "$out" | head -10
		fi
	done
	for c in $SOURCES; do
		if ! out=$($cc $FLAGS "$c" 2>&1); then
			fail "$cc: $c"
			printf '%s\n' "$out" | head -10
		fi
	done
done

# The headers on their own with the tree's compiler for the target.
SYSROOT=build/x86_64/sysroot
if [ -d "$SYSROOT/usr/include" ] && [ -x build/llvm/bin/clang ]; then
	for h in $HEADERS; do
		if ! out=$(printf '#include "%s"\n' "$h" | build/llvm/bin/clang --target=x86_64-unknown-zedbsd --sysroot="$SYSROOT" -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -fsyntax-only -I . -x c - 2>&1); then
			fail "target clang: $h does not compile on its own"
			printf '%s\n' "$out" | head -10
		fi
	done
else
	echo "note: $SYSROOT is missing; the target compile is skipped"
fi

if [ $status -ne 0 ]; then
	echo "check-skeleton: FAIL"
	exit 1
fi
echo "check-skeleton: PASS"
