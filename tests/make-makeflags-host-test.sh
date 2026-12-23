#!/bin/sh
# Host test of the options a makefile adds to MAKEFLAGS (MAKEFLAGS += -r),
# which work in the make that reads it too, and of those of the command line
# that a recursive make inherits through it.
#
#   sh tests/make-makeflags-host-test.sh [WORKDIR]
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/make-makeflags.XXXXXX")}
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

# makefile NAME: a new directory D with the makefile of standard input.
makefile() {
	D=$WORK/$1
	mkdir -p "$D"
	cat >"$D/Makefile"
}

# -r: the built-in rules are gone; the makefile's own suffix rules stay.
makefile rules <<'EOF'
MAKEFLAGS += -r
.SUFFIXES: .in .out
.in.out:
	@echo "own $@ [$(CC)]"
all: x.out x.o
EOF
: >"$D/x.c"
: >"$D/x.in"
expect "-r: a built-in rule" "$D" \
"make: *** No rule to make target 'x.o'.  Stop." x.o
expect "-r: a rule of the makefile" "$D" "own x.out [cc]" x.out
expect "-r: with a variable on the command line" "$D" "own x.out [a]" CC=a x.out

# -R: the built-in variables are empty, and the rules are gone with them.
makefile variables <<'EOF'
MAKEFLAGS += -R
AR = myar
all: ; @echo "[$(CC)] [$(AR)] [$(SHELL)]"
EOF
: >"$D/x.c"
expect "-R: variables" "$D" "[] [myar] [/bin/sh]"
expect "-R: an environment or command line value stays" "$D" \
"[a] [myar] [/bin/sh]" CC=a
expect "-R: rules" "$D" "make: *** No rule to make target 'x.o'.  Stop." x.o

# The options that say how recipes run.
makefile silent <<'EOF'
MAKEFLAGS += -s
all:
	echo hi
EOF
expect "-s" "$D" "hi"
makefile dry <<'EOF'
MAKEFLAGS += -n
all:
	touch made
EOF
expect "-n" "$D" "touch made"
if [ -e "$D/made" ]; then
	echo "FAIL: -n ran the recipe"
	FAILED=1
fi
makefile keep <<'EOF'
MAKEFLAGS += -k
all: a b
a: ; @false
b: ; @echo b
EOF
expect "-k" "$D" "make: *** [Makefile:3: a] Error 1
b
make: Target 'all' not remade because of errors."
makefile directory <<'EOF'
MAKEFLAGS += --no-print-directory
all: ; @echo hi
EOF
expect "--no-print-directory" "$D" "hi" -C .

# -j: two recipes that need each other run at once; a number on the
# command line wins.
makefile jobs <<'EOF'
MAKEFLAGS += -j2
all: a b
a: ; @sleep 0.4; echo a
b: ; @echo b
EOF
expect "-j" "$D" "b
a"
expect "-j: the command line's wins" "$D" "a
b" -j1

# Options of other makes are skipped, here and in a recursive make, and a
# variable is only for the latter.
makefile unknown <<'EOF'
MAKEFLAGS += --warn-undefined-variables --output-sync=target -Otarget
MAKEFLAGS += B=2 --no-print-directory
all: ; @echo "[$(B)]"; $(MAKE) -f sub.mk
EOF
printf 'all: ; @echo "sub [$(B)]"\n' >"$D/sub.mk"
expect "options make does not have" "$D" "[]
sub [2]"

# -I, -w and --no-print-directory reach a recursive make, also one more
# level down.
makefile inherit <<'EOF'
all: ; @$(MAKE) -f sub.mk
EOF
mkdir -p "$D/in c" "$D/other"
printf 'include found.mk\nall: ; @$(MAKE) -f sub2.mk\n' >"$D/sub.mk"
printf 'include found.mk other.mk\nall: ; @echo "$(F) $(O) [$(MAKEFLAGS)]"\n' \
    >"$D/sub2.mk"
echo 'F = found' >"$D/in c/found.mk"
echo 'O = other' >"$D/other/other.mk"
expect "inherited: -I and --no-print-directory" "$D" \
"found other [ -Iin\\ c -Iother --no-print-directory -- A=1]" \
    --no-print-directory -I "in c" -Iother -Iother A=1
makefile inheritw <<'EOF'
all: ; @echo "$(MAKEFLAGS)"
EOF
expect "inherited: -w" "$D" "make: Entering directory '$(cd "$D" && pwd -P)'
kw
make: Leaving directory '$(cd "$D" && pwd -P)'" -w -k

if [ "$FAILED" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
