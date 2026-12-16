#!/bin/sh
# Mutation check of tests/x86-entry-cld-static-check.sh.
#
#   sh tests/x86-entry-cld-static-check-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the x86 entry sources; the
# static check must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and
# a last line with the count; exits 1 if any mutation survived or did not
# apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/x86-entry-cld-mut}
I386=src/hal/i386/trap.S
X64=src/hal/x86_64/trap.S
DESC=src/hal/x86_64/descriptor.c
mkdir -p "$WORK"
survived=0
n=0

# Sanity: the unmodified sources pass.
if ! sh "$ROOT/tests/x86-entry-cld-static-check.sh" "$ROOT" >"$WORK/base.log" 2>&1; then
	echo "base: the check fails on the unmodified sources"
	exit 1
fi

# mutate ID FILE PERL-EXPRESSION: applies the expression to a copy of FILE and runs the check.
mutate() {
	id=$1
	file=$2
	expr=$3
	n=$((n + 1))
	rm -rf "${WORK:?}/$id"
	for f in $I386 $X64 $DESC; do
		mkdir -p "$WORK/$id/$(dirname "$f")"
		cp "$ROOT/$f" "$WORK/$id/$f"
	done
	perl -0pi -e "$expr" "$WORK/$id/$file"
	if cmp -s "$ROOT/$file" "$WORK/$id/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/x86-entry-cld-static-check.sh" "$WORK/$id" >"$WORK/$id/run.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id/run.log") checks failed)"
	fi
}

# M1: i386 general_int_handler does not clear DF.
mutate M1 $I386 's/\tcld\n//'
# M2: i386 clears DF after the call.
mutate M2 $I386 's/\tcld\n(.*?\tcall[^\n]*\n)/$1\tcld\n/s'
# M3: i386 trap.S gets a string instruction.
mutate M3 $I386 's/(\taddl\t\$4, %esp\n)/$1\trep movsl\n/'
# M4: i386 gets a second call to C.
mutate M4 $I386 's/(\taddl\t\$4, %esp\n)/$1\tcall\tEXT_C(int_handler)\n/'
# M5: an i386 stub does not go through the common handler.
mutate M5 $I386 's/(fault_0x03:.*?)jmp general_int_handler/$1jmp fault_0x04/s'
# M6: the x86_64 common entry does not clear DF (either layout: the first cld).
mutate M6 $X64 's/\tcld\n//'
# M7: the x86_64 paranoid entry does not clear DF (the layout that has it).
if grep -q '^amd64_paranoid_interrupt:' "$ROOT/$X64"; then
	mutate M7 $X64 's/(amd64_paranoid_interrupt:.*?)\tcld\n/$1/s'
else
	echo "M7: SKIPPED (no paranoid entry in this layout)"
fi
# M8: the x86_64 clears DF after the call.
mutate M8 $X64 's/\tcld\n(.*?\tcall int_handler\n)/$1\tcld\n/s'
# M9: the SYSCALL flag mask loses DF.
mutate M9 $DESC 's/0x00047700U/0x00047300U/'
# M10: the x86_64 trap.S gets a string instruction.
mutate M10 $X64 's/(\tcall int_handler\n)/$1\trep stosq\n/'

echo "mutations: $n, not killed: $survived"
test "$survived" -eq 0
