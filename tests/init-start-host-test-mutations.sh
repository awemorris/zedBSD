#!/bin/sh
# Mutation check of tests/init-start-host-test.c.
#
#   sh tests/init-start-host-test-mutations.sh [WORKDIR]
#
# Each M mutation changes one thing in a copy of init's main.c; the test must
# run and FAIL for it.  Each G mutation takes one mock out of a copy of the
# test; the check of the objects must refuse it, and nothing is linked (the
# script is run with GATE_ONLY=1).  Prints `ID: KILLED` or `ID: SURVIVED` and
# a last line with the count; exits 1 if any mutation survived, did not apply
# or did not build.  Nothing is removed: the copies stay under WORKDIR.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/init-start-mut}
survived=0
n=0
main_c=$ROOT/userland/base/init/main.c
test_c=$ROOT/tests/init-start-host-test.c

# copy_with ID SOURCE PERL-EXPRESSION: makes a changed copy; reports whether it changed.
copy_with() {
	mkdir -p "$WORK/$1" || exit 1
	cp "$2" "$WORK/$1/$(basename "$2")" || exit 1
	perl -0pi -e "$3" "$WORK/$1/$(basename "$2")" || exit 1
	! cmp -s "$2" "$WORK/$1/$(basename "$2")"
}

# verdict ID RESULT EXPECTED: the last line of the run must be the expected kind of failure.
verdict() {
	case $2 in
	$3) echo "$1: KILLED ($2)" ;;
	*) echo "$1: SURVIVED ($2)"; survived=$((survived + 1)) ;;
	esac
}

# mutate ID PERL-EXPRESSION: a change of main.c that the test must fail for.
mutate() {
	n=$((n + 1))
	if ! copy_with "$1" "$main_c" "$2"; then
		echo "$1: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	result=$(cd "$ROOT" && INIT_MAIN_C="$WORK/$1/main.c" sh tests/init-start-host-test.sh "$WORK/$1/out" 2>&1 | tail -1)
	verdict "$1" "$result" 'FAIL'
}

# gate_mutate ID PERL-EXPRESSION: a test that lost a mock must be refused before it is linked.
gate_mutate() {
	n=$((n + 1))
	if ! copy_with "$1" "$test_c" "$2"; then
		echo "$1: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	result=$(cd "$ROOT" && GATE_ONLY=1 TEST_C="$WORK/$1/init-start-host-test.c" sh tests/init-start-host-test.sh "$WORK/$1/out" 2>&1 | tail -1)
	verdict "$1" "$result" 'FAIL (gate*'
}

# M1: the readiness wait does not see the request.
mutate M1 's/(ends the wait\. \*\/\n\t\tif \()action_requested != 0/${1}0/'
# M2: the readiness wait does not serve the control socket.
mutate M2 's/\t\tserve_while_waiting\(\);\n(\t\tusleep)/$1/'
# M3: a service given up for the request is ended and failed as one that broke.
mutate M3 's/error_local1 == ECANCELED/0/'
# M4: a request ends the wait before the record that is there is read.
mutate M4 's/(\tfor \(;;\) \{\n)(\t\t\/\* Continue until the operation reaches a terminal state\. \*\/\n\t\tfor \(;;\) \{\n\t\t\tcount = read)/$1\t\tif (action_requested != 0) {\n\t\t\terrno = ECANCELED;\n\t\t\treturn -1;\n\t\t}\n$2/'
# M5: a service is started after the request.
mutate M5 's/(nothing starts any more\. \*\/\n\tif \()action_requested != 0/${1}0/'
# M6: a service that ended after the request is given its pause.
mutate M6 's/if \(action_requested == 0 &&\n\t\t\t    /if (/'
# M7: a request in the pause before a restart is not answered.
mutate M7 's/\t\t\t\tserve_while_waiting\(\);\n//'
# M8: the service that another stood in for is let go after the request.
mutate M8 's/services_stopping \|\| action_requested != 0/services_stopping/'
# M9: nothing is started again at all.
mutate M9 's/if \(action_requested == 0 &&/if (0 \&\&/'
# M10: a start that comes during the readiness wait is carried out at once, not held.
mutate M10 's/case ZSV1_COMMAND_RELOAD:\n\t\t\tdispatch_request/case ZSV1_COMMAND_RELOAD:\n\t\tcase ZSV1_COMMAND_START:\n\t\t\tdispatch_request/'

# G1: kill reaches the real call.
gate_mutate G1 's/#define kill test_kill\n/#define kill(pid, number) ((void)test_kill, kill(pid, number))\n/'
# G2: fork reaches the real call.
gate_mutate G2 's/#define fork test_fork\n/#define fork() ((void)test_fork, fork())\n/'

echo "mutations: $n, survived: $survived"
[ "$survived" -eq 0 ]
