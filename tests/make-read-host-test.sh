#!/bin/sh
# Host test of how make reads the lines of a makefile: what a # starts, which
# blanks a value keeps, which characters a backslash escapes in a rule, and
# what a directive says of text after it.
#
#   sh tests/make-read-host-test.sh [WORKDIR]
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/make-read.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR
# make frees little before it ends; only errors of memory use count here.
ASAN_OPTIONS=detect_leaks=0
export ASAN_OPTIONS
unset MAKEFLAGS MFLAGS MAKELEVEL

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
COUNT=0
# check NAME EXPECTED [ARGS...]: runs make on the makefile of standard input
# in a new directory; PASS when what it writes (stdout and stderr) is EXPECTED.
check() {
	name=$1
	want=$2
	shift 2
	COUNT=$((COUNT + 1))
	D=$WORK/$COUNT
	mkdir -p "$D"
	cat >"$D/Makefile"
	got=$(cd "$D" && "$MAKE" "$@" 2>&1)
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

# A # inside $(...) or ${...} is a character of the reference, wherever the
# line is; the first one after it starts the comment.
check "comment: # in a reference" "[a#b] [a#b] [x#y]" <<'EOF'
a := $(subst ;,#,a;b)# comment
b = ${subst x,#,axb}# comment (
c := $(shell echo 'x#y')# comment
$(info [$(a)] [$(b)] [$(c)])# comment $(
all: ; @:
EOF
check "comment: # in the reference of a rule" "<a#b>
[a#b] [1#2]" <<'EOF'
all: V := $(subst x,#,1x2)# comment
all: $(subst x,#,axb)# comment
	$(info [$^] [$(V)]) @:
$(subst x,#,axb): ; $(info <$@>) @:
EOF
check "comment: # in the reference of a condition" "yes" <<'EOF'
ifeq ($(subst x,#,axb),a\#b)# comment
$(info yes)
endif
all: ; @:
EOF

# As when it expands, only brackets of the reference's own kind nest in it,
# and brackets outside a reference hide nothing.
check "comment: brackets" "[a#b] [(a] [\$(a] [a#(b)]" <<'EOF'
a := $(subst },#,a}b)# comment
b := (a# comment)
c := $$(a# comment)
d := $(subst x,#,ax$(subst x,(b),x))# comment
$(info [$(a)] [$(b)] [$(c)] [$(d)])
all: ; @:
EOF

# Backslashes count only before a # outside a reference: two are one, and an
# odd one makes the # a character.
check "comment: backslashes" "[x#y] [x\\] [x\\#y] [x\\\\y] [x\\#y]" <<'EOF'
a := x\#y# comment
b := x\\# comment
c := x\\\#y# comment
d := x\\y# comment
e := $(subst z,\#,xzy)# comment
$(info [$(a)] [$(b)] [$(c)] [$(d)] [$(e)])
all: ; @:
EOF
check "comment: after a dollar" "[\$#y] [\$#y# comment]" <<'EOF'
a = $\#y# comment
b = $#y\# comment
$(info [$(value a)] [$(value b)])
all: ; @:
EOF

# A reference that nothing closes has no comment after it.
check "comment: an unclosed reference" \
"Makefile:1: *** unterminated variable reference.  Stop." <<'EOF'
a := $(subst x,#,axb # comment
all: ; @:
EOF

if [ "$FAILED" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
