#!/bin/sh
# Mutation check of tests/nvrtx-fault-host-test.c.
#
#   sh tests/nvrtx-fault-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of
# src/drivers/gpu/nvrtx/fault.c; the test must FAIL for it.  Prints `Mn:
# KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if any
# mutation survived or did not apply or did not build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
BASE=${TMPDIR:-$ROOT/build/tmp}
WORK=${1:-$BASE/nvrtx-fault-mut}
SRC=src/drivers/gpu/nvrtx/fault.c
CC=${CC:-clang}
mkdir -p "$WORK"
survived=0
n=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the source and runs the test.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	mkdir -p "$WORK/$id/src/drivers/gpu/nvrtx" "$WORK/$id/tests"
	cp "$ROOT/$SRC" "$WORK/$id/$SRC"
	cp "$ROOT/tests/nvrtx-fault-host-test.c" "$WORK/$id/tests/nvrtx-fault-host-test.c"
	perl -0pi -e "$expr" "$WORK/$id/$SRC"
	if cmp -s "$ROOT/$SRC" "$WORK/$id/$SRC"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if ! $CC -std=gnu11 -O1 -Wall -Wextra \
	    -I"$ROOT/include" -I"$ROOT/src" \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    "$WORK/$id/tests/nvrtx-fault-host-test.c" -o "$WORK/$id/test" \
	    >"$WORK/$id/build.log" 2>&1; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		return
	fi
	if timeout 60 "$WORK/$id/test" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: a record equal to the one before is judged like a new one.
mutate M1 's/if \(before != NULL &&/if (0 \&\& before != NULL \&\&/'
# M2: the BAR1 engine is taken to be 4.
mutate M2 's/engine == NVRTX_FAULT_ENGINE_BAR1/engine == 4U/'
# M3: the address may equal the console's end.
mutate M3 's/now->address < console_size/now->address <= console_size/'
# M4: the client is not checked.
mutate M4 's/\(client == NVRTX_FAULT_CLIENT_CPU \|\| client == NVRTX_FAULT_CLIENT_CPU_POSTED\) &&/1 \&\&/'
# M6: the information word's validity is not looked at when a record is waited for.
mutate M6 's/if \(\(record->info & NVRTX_FAULT_INFO_VALID\) != 0U\)\n\t\treturn 1;//'
# M7: a record with only the information word set is no record.
mutate M7 's/ && now->info == 0U\)/)/'
# M8: the engine is read from the information word.
mutate M8 's/engine = now->instance &/engine = now->info \&/'
# M9: the CPU's posted write is not the console's.
mutate M9 's/ \|\| client == NVRTX_FAULT_CLIENT_CPU_POSTED//'
# M10: the CPU's read is not the console's.
mutate M10 's/client == NVRTX_FAULT_CLIENT_CPU \|\| //'
# M11: the old record is judged without its instance word.
mutate M11 's/ &&\n\t    before->instance == now->instance//'
# M12: the old record is judged without its address.
mutate M12 's/ &&\n\t    before->address == now->address//'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
