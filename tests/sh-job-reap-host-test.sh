#!/bin/sh
# Builds the zedBSD sh (userland/base/sh) for the host and checks that it
# collects the background jobs that have ended, without changing what wait,
# $!, jobs, job control and trap CHLD mean.
#
#   sh tests/sh-job-reap-host-test.sh [SRC [WORKDIR]]
#
# SRC is the directory of the sh sources (default userland/base/sh), WORKDIR is
# where the shim headers, objects and the shell binary go (default
# build/tmp/sh-job-reap).  Needs cc, libreadline, python3 (PYTHON, or
# /usr/bin/python3) and ps.
# The last line is `sh-job-reap-host-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=${1:-$ROOT/userland/base/sh}
WORK=${2:-$ROOT/build/tmp/sh-job-reap}
SH=$WORK/sh
mkdir -p "$WORK/shim/uapi" "$WORK/obj" || exit 2

# Stands in for the two zedBSD headers the host's libc does not have.
printf '#define KERN_CONSOLE_CLEAR 0\n' > "$WORK/shim/uapi/console.h"
printf '#include <stdio_ext.h>\n#define fpurge __fpurge\n' > "$WORK/shim/compat.h"

# Builds every source of the shell into one binary.
objects=
for source in "$SRC"/*.c; do
	object=$WORK/obj/$(basename "$source" .c).o
	cc -g -std=gnu11 -D_GNU_SOURCE -include stdio.h -include stddef.h \
		-include "$WORK/shim/compat.h" -I"$WORK/shim" -I"$ROOT" \
		-c "$source" -o "$object" || { echo "build failed: $source"; exit 2; }
	objects="$objects $object"
done
cc $objects -lreadline -o "$SH" || { echo "link failed"; exit 2; }

failures=0

# check NAME EXPECTED ACTUAL: compares the two and counts a failure.
check() {
	if [ "$2" = "$3" ]; then
		echo "PASS $1"
	else
		echo "FAIL $1: expected [$2] got [$3]"
		failures=$((failures + 1))
	fi
}

# run SECONDS SCRIPT: runs the script in the shell under test, with a time limit.
run() {
	timeout "$1" "$SH" -c "$2" 2>&1
}

# Count of zombie children of the shell, as the script's last line shows it.
zombies='ps -o stat= --ppid $$ | grep -c Z'

# T1: a loop that polls a background job with kill -0 and sleeps in the
# foreground ends once the job is gone (a zombie must not answer kill -0).
out=$(run 30 'sleep 1 & p=$!; t=0
while kill -0 $p 2>/dev/null && [ $t -lt 10 ]; do sleep 1; t=$((t+1)); done
[ $t -le 2 ] && echo t-small; wait $p; echo rc=$?')
check "T1 kill -0 loop with foreground sleep" "t-small
rc=0" "$out"

# T2: a loop of builtins only (nothing forks) also ends.
out=$(run 20 'sleep 1 & p=$!
while kill -0 $p 2>/dev/null; do :; done
echo gone; wait $p; echo rc=$?')
check "T2 builtin-only kill -0 loop" "gone
rc=0" "$out"

# T3: the status of a job that was collected early is still given by wait.
out=$(run 20 '(exit 3) & p=$!; sleep 1; true; wait $p; echo $?
(exit 5) & wait $!; echo $?
sleep 5 & p=$!; kill $p; sleep 1; wait $p 2>/dev/null; echo $?
wait 999999; echo $?')
check "T3 wait status after early collection" "3
5
143
127" "$out"

# T4: after the kill builtin has collected a killed job, kill -0 says it is
# gone and wait still has its status.
out=$(run 20 'sleep 5 & p=$!; kill -9 $p; sleep 1
kill -0 $p 2>/dev/null; echo alive=$?; wait $p 2>/dev/null; echo $?')
check "T4 kill -0 after kill -9" "alive=1
137" "$out"

# T5: command substitutions keep their status while background jobs end.
out=$(run 60 'n=0; while [ $n -lt 20 ]; do (sleep 0.0$((n % 9 + 1))) & n=$((n+1)); done
bad=0; n=0
while [ $n -lt 300 ]; do x=$(sleep 0.001; exit 4); [ $? -eq 4 ] || bad=$((bad+1)); n=$((n+1)); done
echo bad=$bad; wait; echo wait=$?')
check "T5 command substitution status" "bad=0
wait=0" "$out"

# T6: many background jobs end and no zombie is left after a foreground
# command.
out=$(run 60 'n=0; while [ $n -lt 100 ]; do : & n=$((n+1)); done
{ sleep 1; '"$zombies"'; }')
check "T6 no zombie after a foreground command" "0" "$out"

# T7: ... nor after a command substitution (one command, so that the shell's
# own collecting between commands does not hide the case).
out=$(run 60 'n=0; while [ $n -lt 100 ]; do : & n=$((n+1)); done
{ x=$(sleep 1; :); '"$zombies"'; }')
check "T7 no zombie after a command substitution" "0" "$out"

# T8: wait without operands, $!, and jobs keep their meaning.
out=$(run 30 '(exit 2) & (exit 3) & wait; echo wait=$?
: & a=$!; : & b=$!; [ "$a" != "$b" ] && echo distinct; wait
sleep 0.2 & sleep 0.6; jobs
wait; echo wait=$?')
check "T8 wait, \$! and jobs" "wait=0
distinct
[1] + Done                    sleep 0.2
wait=0" "$out"

# T9: trap CHLD still runs, and the status wait gives is not changed.
out=$(run 30 'trap "echo chld" CHLD
sleep 0.2 & q=$!; sleep 0.6; wait $q; echo rc=$?
(exit 5) & wait $!; echo rc=$?' | sort -u)
check "T9 trap CHLD" "chld
rc=0
rc=5" "$out"

# T10: job control on a terminal (a pseudo terminal), the same words as before.
out=$(timeout 60 "${PYTHON:-/usr/bin/python3}" -I "$ROOT/tests/sh-job-reap-host-test.py" "$SH" 2>&1)
check "T10 job control on a terminal" "done-reported
stopped-reported
terminated-reported
wait-status-3" "$out"

if [ "$failures" -eq 0 ]; then
	echo "sh-job-reap-host-test: PASS"
	exit 0
fi
echo "sh-job-reap-host-test: FAIL ($failures)"
exit 1
