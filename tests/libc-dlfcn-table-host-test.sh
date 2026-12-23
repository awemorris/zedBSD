#!/bin/sh
# Host test of how the C library's dlsym() and dlvsym() use the loader's table
# of functions, whose size says which functions it has.
#
#   sh tests/libc-dlfcn-table-host-test.sh [WORKDIR]
#
# Builds tests/libc-dlfcn-table-host-test.c and src/libc/dlfcn.c from $TREE
# (default: this tree) as libc.so is built, and runs them with a table of this
# tree's size, one that ends before dlsym_from, and one that ends inside it.
# The last two end at a page that cannot be read.  x86_64 Linux only.  Needs
# clang; nothing is removed.  Without a WORKDIR a new directory is made under
# build/tmp, and its path is printed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
CC=${CC:-clang}
if [ "$(uname -sm)" != "Linux x86_64" ]; then
	echo "SKIP: the test needs an x86_64 Linux host"
	exit 0
fi
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/libc-dlfcn-table.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

FAILED=0
COUNT=0

# The library's names get a prefix so that the host's dynamic loader keeps its
# own.  The table's members keep their places.
NAMES=
for name in dlopen dlsym dlvsym dladdr dlclose dlerror dl_iterate_phdr; do
	NAMES="$NAMES -D$name=zed_$name"
done
LIBC="-std=gnu11 -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 -DKERN_DYNAMIC_LIBC
    -nostdinc -I$TREE/include/libc -I$TREE/include -I$TREE/src
    -ffreestanding -fno-builtin -fno-stack-protector -Os -g -Wall -Wextra -Werror"

# The test itself uses the host's headers, and the tree's for the table.
{ $CC $LIBC $NAMES -c "$TREE/src/libc/dlfcn.c" -o "$WORK/dlfcn.o" &&
    $CC -std=gnu11 -D_GNU_SOURCE -I"$TREE" -I"$TREE/include" -O1 -g -Wall -Wextra -Werror \
	-c "$ROOT/tests/libc-dlfcn-table-host-test.c" -o "$WORK/table.o" &&
    $CC "$WORK/table.o" "$WORK/dlfcn.o" -o "$WORK/table"; } >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}

# check CASE WANTED: runs the case and compares the line it writes.
check() {
	COUNT=$((COUNT + 1))
	got=$(timeout 60 "$WORK/table" "$1" 2>&1)
	status=$?
	[ $status = 0 ] || got="$got (status $status)"
	if [ "$got" = "$2" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1: wanted '$2', got '$got'"
		FAILED=$((FAILED + 1))
	fi
}

# The table of this tree takes the caller; a missing or empty version does not.
check current "dlsym:from dlvsym:from dlvsym-null:dlvsym dlvsym-empty:dlvsym "
# An older table, and one that ends inside the new member, get the older calls.
check old "dlsym:dlsym dlvsym:dlvsym dlvsym-null:dlvsym dlvsym-empty:dlvsym "
check partial "dlsym:dlsym dlvsym:dlvsym dlvsym-null:dlvsym dlvsym-empty:dlvsym "

echo "$COUNT checks, $FAILED failed"
[ "$FAILED" -eq 0 ] || exit 1
exit 0
