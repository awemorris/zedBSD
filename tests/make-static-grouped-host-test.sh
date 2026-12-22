#!/bin/sh
# Host test of make's static pattern rules (targets: pattern: prerequisites)
# and grouped targets (targets &: prerequisites).
#
#   sh tests/make-static-grouped-host-test.sh [WORKDIR]
#
# Builds make for the host from this tree under ASan and UBSan and runs small
# makefiles in WORKDIR (default: a new directory under build/tmp, whose path
# is printed).  Nothing is removed.  The host's glob_t has callbacks typed
# differently from zedBSD's, so that warning is not an error here.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/make-static.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR
# make frees little before it ends; only errors of memory use count here.
ASAN_OPTIONS=detect_leaks=0
export ASAN_OPTIONS

$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Wno-incompatible-pointer-types \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$ROOT"/userland/base/make/*.c -o "$WORK/make" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
MAKE=$WORK/make

FAILED=0
# expect NAME DIR EXPECTED ARGS...: runs make in DIR; PASS when what it
# writes (stdout and stderr) is EXPECTED.
expect() {
	name=$1
	dir=$2
	want=$3
	shift 3
	got=$(cd "$dir" && "$MAKE" "$@" 2>&1)
	if [ "$got" = "$want" ]; then
		echo "PASS: $name"
	else
		echo "FAIL: $name"
		echo "  expected:"
		printf '%s\n' "$want" | sed 's/^/    /'
		echo "  got:"
		printf '%s\n' "$got" | sed 's/^/    /'
		FAILED=1
	fi
}

# A static pattern rule in the form libc.mk uses: $<, $* and $|.  The
# header named before the rule does not become $<.
D=$WORK/static
mkdir -p "$D/src/sub"
: >"$D/src/a.c"
: >"$D/src/sub/b.c"
: >"$D/x.h"
cat >"$D/Makefile" <<'EOF'
OBJ := out
OBJS := $(patsubst %.c,$(OBJ)/static/%.o,src/a.c src/sub/b.c)
all: $(OBJS)
$(OBJ)/static/src/a.o: x.h
$(OBJS): $(OBJ)/static/%.o: %.c | dir
	@echo "< $<" "* $*" "| $|"
	@mkdir -p $(dir $@) && touch $@
dir: ; @:
EOF
expect "static: automatic variables" "$D" \
"< src/a.c * src/a | dir
< src/sub/b.c * src/sub/b | dir"
expect "static: up to date" "$D" ""
touch "$D/x.h"
expect "static: a header remakes one" "$D" \
"< src/a.c * src/a | dir"

# A target the pattern does not match is warned about and gets nothing
# from the patterns; a colon in a recipe after ; is not a pattern.
D=$WORK/static2
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: a.o b.x c.o
a.o b.x c.o: %.o: %.src ; @echo "$@ from '$<' a:b"
%.src: ; @:
EOF
expect "static: no match, colon in recipe" "$D" \
"Makefile:2: target 'b.x' doesn't match the target pattern
a.o from 'a.src' a:b
b.x from '' a:b
c.o from 'c.src' a:b"

# A target pattern without % is an error.
D=$WORK/static3
mkdir -p "$D"
printf 'a: b: c\n\t@:\n' >"$D/Makefile"
expect "static: pattern without %" "$D" \
"Makefile:1: *** target pattern contains no '%'.  Stop."

# A grouped rule runs its recipe once for all its targets.
D=$WORK/grouped
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: a b c
a b c &: src
	@echo "make $@"; sleep 1; touch a b c
src: ; @touch src
EOF
expect "grouped: -j4 runs the recipe once" "$D" "make a" -j4
expect "grouped: up to date" "$D" ""
rm -f "$D/b"
expect "grouped: one missing" "$D" "make b"
touch "$D/src"
expect "grouped: -n" "$D" 'echo "make a"; sleep 1; touch a b c' -n
rm -f "$D/a" "$D/b" "$D/c"
expect "grouped: -t touches all" "$D" "touch a
touch b
touch c" -t
expect "grouped: after -t" "$D" ""

if [ "$FAILED" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
