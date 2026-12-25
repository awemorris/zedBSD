#!/bin/sh
# Builds zedBSD make on the host both with default headers (no _GNU_SOURCE)
# and with -D_GNU_SOURCE under -Wall -Wextra -Werror, and verifies $(wildcard)
# behavior through the directory cache.
#
#   sh tests/make-host-glob-types-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 2
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK" || exit 2
else
	WORK=$(mktemp -d "$ROOT/build/tmp/make-host-glob.XXXXXX") || exit 2
fi
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"
BIN="$WORK/bin"
TREE="$WORK/tree"
mkdir -p "$BIN" "$TREE/sub" || exit 2

CC=${CC:-cc}
BASE_FLAGS="-O1 -Wall -Wextra -Werror -I$ROOT -I$ROOT/userland/base/common -include $ROOT/tests/host-getprogname.h"
SRCS="$ROOT/userland/base/make/dircache.c $ROOT/userland/base/make/expand.c $ROOT/userland/base/make/function.c $ROOT/userland/base/make/job.c $ROOT/userland/base/make/main.c $ROOT/userland/base/make/read.c $ROOT/userland/base/make/rule.c $ROOT/userland/base/make/update.c $ROOT/userland/base/make/util.c $ROOT/userland/base/make/variable.c $ROOT/userland/base/common/command.c"

# 1. Build without -D_GNU_SOURCE (must compile with zero warnings).
$CC $BASE_FLAGS $SRCS -o "$BIN/make-default" || exit 1

# 2. Guard case 1: build with -D_GNU_SOURCE (must also compile with zero warnings).
$CC $BASE_FLAGS -D_GNU_SOURCE $SRCS -o "$BIN/make-gnu" || exit 1

: > "$TREE/a.c"
: > "$TREE/b.c"
: > "$TREE/sub/c.c"
ln -s a.c "$TREE/link.c"

cat > "$WORK/Makefile" << EOF
all:
	@echo "C:\$(sort \$(wildcard $TREE/*.c))"
	@echo "SUB:\$(sort \$(wildcard $TREE/*/*.c))"
	@echo "NONE1:\$(wildcard $TREE/no_such_dir/*)"
	@echo "NONE2:\$(wildcard $TREE/no_such_file*)"
EOF

bad=0
all=0
check_eq() {
	name=$1
	want=$2
	got=$3
	all=$((all + 1))
	if [ "$want" != "$got" ]; then
		bad=$((bad + 1))
		echo "FAIL $name: want [$want] got [$got]"
	fi
}

want=$(printf 'C:%s/a.c %s/b.c %s/link.c\nSUB:%s/sub/c.c\nNONE1:\nNONE2:' "$TREE" "$TREE" "$TREE" "$TREE")
got_def=$("$BIN/make-default" -f "$WORK/Makefile")
got_gnu=$("$BIN/make-gnu" -f "$WORK/Makefile")
check_eq "wildcard-default" "$want" "$got_def"
check_eq "wildcard-gnu" "$want" "$got_gnu"

# Guard case 3: cache invalidation after a recipe creates a new file.
cat > "$WORK/Makefile.flush" << EOF
all:
	@echo "BEFORE:\$(sort \$(wildcard $TREE/new*.txt))"
	@touch $TREE/new1.txt
	@\$(MAKE) -s -f $WORK/Makefile.flush after
after:
	@echo "AFTER:\$(sort \$(wildcard $TREE/new*.txt))"
EOF
got_flush=$("$BIN/make-default" -s -f "$WORK/Makefile.flush")
want_flush=$(printf 'BEFORE:\nAFTER:%s/new1.txt' "$TREE")
check_eq "wildcard-flush" "$want_flush" "$got_flush"

if [ "$bad" -ne 0 ]; then
	echo "make-host-glob-types-test: FAIL ($bad/$all)"
	exit 1
fi
echo "make-host-glob-types-test: PASS ($all/$all)"
exit 0
