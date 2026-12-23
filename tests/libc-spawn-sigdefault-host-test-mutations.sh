#!/bin/sh
# Mutation check of tests/libc-spawn-sigdefault-host-test.sh.
#
#   sh tests/libc-spawn-sigdefault-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/libc/posix.c; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED`/`NOT APPLIED` and a last
# line with the count; exits 1 if any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-spawn-sigdefault-mut}
mkdir -p "$WORK" || exit 2
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of posix.c and runs the test.
mutate() {
	id=$1
	expr=$2
	mkdir -p "$WORK/$id"
	perl -0pe "$expr" "$ROOT/src/libc/posix.c" > "$WORK/$id/posix.c"
	if cmp -s "$ROOT/src/libc/posix.c" "$WORK/$id/posix.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/libc-spawn-sigdefault-host-test.sh" "$WORK/$id/posix.c" "$ROOT/src/libc/signal.c" "$WORK/$id/work" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	fi
}

# M1: SETSIGDEF in the child goes through sigaction, which drops the parent's handler from the set.
mutate M1 's/__libc_sigaction_nocatch\(\(int\)index,\s*&action,\s*NULL\)/sigaction((int)index, &action, NULL)/'
# M2: the reset loop of the child goes through sigaction.
mutate M2 's/\(void\)__libc_sigaction_nocatch\(signo, &action, NULL\);/(void)sigaction(signo, &action, NULL);/'
# M3: the reset loop does not reset the noted signals.
mutate M3 's/if \(caught == 1\)\n\t\t\t\(void\)__libc_sigaction_nocatch/if (caught == 2)\n\t\t\t(void)__libc_sigaction_nocatch/'
# M4: SETSIGDEF resets nothing.
mutate M4 's/if \(sigismember\(&attr->sigdefault,/if (0 && sigismember(&attr->sigdefault,/'
# M5: a descriptor duplicated onto itself keeps FD_CLOEXEC.
mutate M5 's/a->descriptor == a->new_descriptor/0/'
# M6: every duplicate has its flags cleared once more.
mutate M6 's/a->descriptor == a->new_descriptor/1/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived survived or not applied"
exit 1
