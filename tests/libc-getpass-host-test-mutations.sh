#!/bin/sh
# Mutation check of tests/libc-getpass-host-test.c.
#
#   sh tests/libc-getpass-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/getpass.c; the test
# must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did not
# build.  The unchanged source must pass first.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-getpass-mut}
survived=0
n=0

mkdir -p "$WORK"

# build SOURCE OUT: compiles the test with SOURCE as getpass.c.
build() {
	cc -std=gnu11 -O2 -Wall -Wextra -Werror -fno-builtin -nostdinc \
	    -isystem "$ROOT/include/libc" -I"$ROOT/include" -I"$ROOT" \
	    -Dgetpass=zed_getpass -Dreadpassphrase=stub_readpassphrase \
	    -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
	    "$1" "$ROOT/tests/libc-getpass-host-test.c" -o "$2"
}

if ! build "$ROOT/src/libc/getpass.c" "$WORK/base" >"$WORK/base.log" 2>&1 ||
    ! timeout 60 "$WORK/base" >>"$WORK/base.log" 2>&1; then
	echo "BASE: the unchanged source does not pass"
	exit 1
fi

# mutate ID PERL-EXPRESSION
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	src=$WORK/$id.c
	cp "$ROOT/src/libc/getpass.c" "$src"
	perl -0pi -e "$expr" "$src"
	if cmp -s "$ROOT/src/libc/getpass.c" "$src"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! build "$src" "$WORK/$id" >"$WORK/$id.build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL: ' "$WORK/$id.log") checks failed)"
	fi
}

mutate M1 's/RPP_ECHO_OFF\);/RPP_ECHO_ON);/'
mutate M2 's/sizeof\(getpass_buffer\)/GETPASS_LENGTH_MAX/'
mutate M3 's/return readpassphrase\([^;]*\);/(void)readpassphrase(prompt, getpass_buffer, sizeof(getpass_buffer), RPP_ECHO_OFF);\n\treturn NULL;/'
mutate M4 's/readpassphrase\(prompt,/readpassphrase(prompt && 0 ? prompt : (const char *)0,/'
mutate M5 's/GETPASS_LENGTH_MAX \+ 1\]/GETPASS_LENGTH_MAX + 2]/'
mutate M6 's/RPP_ECHO_OFF\)/RPP_ECHO_OFF | RPP_STDIN)/'

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
