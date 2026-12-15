#!/bin/sh
# Mutation check of tests/pcat-early-log-host-test.c.
#
#   sh tests/pcat-early-log-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# src/hal/x86_64/bsp-pcat/early-log.c; the test must FAIL for it.  Exits 1 if
# any mutation survived, did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/pcat-early-log-mut}
SRC=src/hal/x86_64/bsp-pcat/early-log.c
survived=0
n=0

mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id"
	cp "$ROOT/$SRC" "$WORK/$id/early-log.c"
	perl -0pi -e "$expr" "$WORK/$id/early-log.c"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/early-log.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! cc -std=gnu11 -O1 -Wall -Wextra -I"$ROOT/include" -I"$ROOT/src" \
	    -I"$ROOT/src/hal/x86_64/bsp-pcat" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/early-log.c" "$ROOT/tests/pcat-early-log-host-test.c" \
	    -o "$WORK/$id/test" >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

# M1: a NUL is kept.
mutate M1 's/\tif \(character == 0\)\n\t\treturn;\n\n//'
# M2: a character past the end is kept (the copy overruns).
mutate M2 's/log->used >= PCAT_EARLY_LOG_BYTES/log->used > PCAT_EARLY_LOG_BYTES/'
# M3: a character past the end is not counted.
mutate M3 's/\t\tif \(log->lost != UINT32_MAX\)\n\t\t\tlog->lost\+\+;\n//'
# M4: the count wraps.
mutate M4 's/if \(log->lost != UINT32_MAX\)/if (1)/'
# M5: the text does not end in a NUL.
mutate M5 's/\tlog->text\[log->used\] = .\\0.;\n//'
# M6: the first character is changed.
mutate M6 's/log->text\[log->used\] = \(char\)character;/log->text[log->used] = (char)character;\n\tif (log->used == 0)\n\t\tlog->text[0] = (char)(character + 1);/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
