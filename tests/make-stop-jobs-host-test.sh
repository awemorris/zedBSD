#!/bin/sh
# Host test of make's errors that stop it at once while recipes run: the
# recipes end before make does, and the tokens of the jobserver go back.
#
#   sh tests/make-stop-jobs-host-test.sh [WORKDIR]
#
# Builds make for the host from this tree under ASan and UBSan and runs small
# makefiles in WORKDIR (default: a new directory under build/tmp, whose path
# is printed).  MAKE_DIR names another directory of make's source to test.
# The host's glob_t has callbacks typed differently from zedBSD's, so that
# warning is not an error here.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/make-stop.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
# make frees little before it ends; only errors of memory use count here.
ASAN_OPTIONS=detect_leaks=0
export ASAN_OPTIONS
unset MAKEFLAGS MFLAGS MAKELEVEL

SOURCE=${MAKE_DIR:-$ROOT/userland/base/make}
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Wno-incompatible-pointer-types \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$SOURCE"/*.c -o "$WORK/make" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}
MAKE=$WORK/make

FAILED=0
# check NAME WANT GOT: PASS when the two are the same.
check() {
	if [ "$3" = "$2" ]; then
		echo "PASS: $1"
	else
		echo "FAIL: $1"
		echo "  expected: $2"
		echo "  got:      $3"
		FAILED=1
	fi
}

# lines FILE: its lines in one.
lines() {
	tr '\n' ' ' <"$1" | sed 's/ $//'
}

# One recipe runs when another one's line has an error: the first ends, with
# all its lines, before make does.
D=$WORK/one
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: slow bad
slow:
	@sleep 1; echo first >>out.txt
	@echo second >>out.txt
bad:
	@echo $(error no more)
EOF
printf '' >"$D/out.txt"
(cd "$D" && timeout 20 "$MAKE" -j2) >"$D/log" 2>&1
check "one: status" 2 $?
check "one: the other recipe ended" "first second" "$(lines "$D/out.txt")"
check "one: the message" 1 "$(grep -c 'no more\.  Stop\.' "$D/log")"
check "one: says that it waits" 1 "$(grep -c 'Waiting for unfinished jobs' "$D/log")"

# Another recipe has an error in its turn, met while make waits for the rest.
D=$WORK/again
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: slow later bad
slow:
	@sleep 2; echo slow >>out.txt
later:
	@sleep 1; echo later >>out.txt
	@echo $(error one more)
bad:
	@echo $(error no more)
EOF
printf '' >"$D/out.txt"
(cd "$D" && timeout 20 "$MAKE" -j3) >"$D/log" 2>&1
check "again: status" 2 $?
check "again: the other recipes ended" "later slow" "$(lines "$D/out.txt")"

# A make below another stops: its tokens are there for what the other runs
# next.  The four recipes at the end meet only when all four jobs are free.
D=$WORK/tokens
mkdir -p "$D"
cat >"$D/Makefile" <<'EOF'
all: m1 m2 m3 m4
below:
	-@$(MAKE) -f below.mk
m1 m2 m3 m4: below
	@sh meet.sh
EOF
cat >"$D/below.mk" <<'EOF'
all: s1 s2 bad
s1 s2:
	@sleep 1
bad:
	@echo $(error no more)
EOF
cat >"$D/meet.sh" <<'EOF'
echo start >>out.txt
n=0
while [ "$n" -lt 50 ]; do
	here=$(grep -c start out.txt)
	if [ "$here" -ge 4 ]; then
		echo met >>out.txt
		exit 0
	fi
	sleep 0.1
	n=$((n + 1))
done
EOF
printf '' >"$D/out.txt"
(cd "$D" && timeout 60 "$MAKE" -j4) >"$D/log" 2>&1
check "tokens: status" 0 $?
check "tokens: the four jobs are free again" 4 "$(grep -c met "$D/out.txt")"

# With nothing running an error ends make as before.
D=$WORK/none
mkdir -p "$D"
printf '$(error stop here)\nall: ;\n' >"$D/Makefile"
(cd "$D" && timeout 20 "$MAKE") >"$D/log" 2>&1
check "none: status" 2 $?
check "none: the message" "Makefile:1: *** stop here.  Stop." "$(lines "$D/log")"

if [ "$FAILED" -ne 0 ]; then
	echo FAIL
	exit 1
fi
echo PASS
