#!/bin/sh
# Mutation check of tests/init-child-wake-host-test.c.
#
#   sh tests/init-child-wake-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of init's child-wake.c; the test
# must FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did not
# build.  Nothing is removed: the copies stay under WORKDIR.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/init-child-wake-mut}
survived=0
n=0
src=$ROOT/userland/base/init/child-wake.c

# mutate ID PERL-EXPRESSION: applies the expression to a copy of child-wake.c and runs the test on it.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir"
	cp "$src" "$dir/child-wake.c"
	perl -0pi -e "$expr" "$dir/child-wake.c"
	if cmp -s "$src" "$dir/child-wake.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	result=$(cd "$ROOT" && CHILD_WAKE_C="$dir/child-wake.c" sh tests/init-child-wake-host-test.sh "$dir/out" 2>&1 | tail -1)
	case $result in
	FAIL*) echo "$id: KILLED ($result)" ;;
	*) echo "$id: SURVIVED ($result)"; survived=$((survived + 1)) ;;
	esac
}

# M1: SA_RESTART is not set: a blocking waitpid and read fail with EINTR.
mutate M1 's/SA_RESTART \| SA_NOCLDSTOP/SA_NOCLDSTOP/'
# M2: the pipe is not read: the next wait returns at once, and a flood stays.
mutate M2 's/\tfound = 0;\n\n\t\/\* Reads until/\treturn 1;\n\n\t\/* Reads until/'
# M3: SIGCHLD is not taken: init sleeps its whole time (the old sleep(1)).
mutate M3 's/error = sigaction\(SIGCHLD, &action, NULL\);/error = 0;/'
# M4: the handler writes nothing.
mutate M4 's/\(void\)write\(descriptor, &byte, 1\);/(void)byte, (void)descriptor;/'
# M5: the pipe is emptied before the wait, so a SIGCHLD that came earlier is lost.
mutate M5 's/(\tready = poll\(waited, count, milliseconds\);)/\tchild_wake_drain();\n$1/'
# M6: the others that ended are not handed to the collector.
mutate M6 's/if \(collect != NULL\)\n\t\t\tcollect\(reaped, status, context\);/(void)collect;\n\t\t(void)context;/'
# M7: a target that is not init'"'"'s is not found gone.
mutate M7 's/if \(reaped < 0 && errno == ECHILD\)\n\t\t\t\treturn 1;\n\t\t\treturn 0;/return 0;/'
# M8: the children are collected by the kernel (SA_NOCLDWAIT).
mutate M8 's/SA_RESTART \| SA_NOCLDSTOP/SA_RESTART | SA_NOCLDSTOP | SA_NOCLDWAIT/'
# M9: the handler does not keep errno.
mutate M9 's/\n\terrno = saved;\n/\n\t(void)saved;\n/'
# M10: the wait does not report the end of a child.
mutate M10 's/if \(child_wake_drain\(\)\)\n\t\t\t\tresult \|= CHILD_WAKE_CHILD;/child_wake_drain();/'
# M11: only the given child is collected (the other orphans stay zombies).
mutate M11 's/reaped = waitpid\(-1, &status, WNOHANG\);\n\t\tif \(reaped < 0\) \{/reaped = waitpid(target, &status, WNOHANG);\n\t\tif (reaped < 0) {/'
# M12: a socket that cannot be waited on makes the wait return at once (a spin).
mutate M12 's/\(waited\[listener_index\]\.revents & \(POLLERR \| POLLNVAL\)\) != 0/0/'

echo "mutations: $n, survived: $survived"
[ "$survived" -eq 0 ]
