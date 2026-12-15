#!/bin/sh
# Mutation check of tests/sh-job-reap-host-test.sh.
#
#   sh tests/sh-job-reap-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the sh sources; the test must
# FAIL for it.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line with the
# count; exits 1 if any mutation survived or did not apply.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/sh-job-reap-mut}
mkdir -p "$WORK" || exit 2
survived=0

# mutate ID PERL-EXPRESSION: applies the expression to a copy of jobs.c and runs the test.
mutate() {
	id=$1
	expr=$2
	mkdir -p "$WORK/$id/src"
	cp "$ROOT"/userland/base/sh/*.c "$WORK/$id/src/"
	perl -0pe "$expr" "$ROOT/userland/base/sh/jobs.c" > "$WORK/$id/src/jobs.c"
	if cmp -s "$ROOT/userland/base/sh/jobs.c" "$WORK/$id/src/jobs.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/sh-job-reap-host-test.sh" "$WORK/$id/src" "$WORK/$id/work" >"$WORK/$id.log" 2>&1; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(grep -c '^FAIL' "$WORK/$id.log") checks failed)"
	fi
}

# M1: the foreground wait no longer collects the ended background jobs.
mutate M1 's/(\/\* Collects the background jobs that ended while this one ran\. \*\/\n)\tsh_job_poll\(\);\n/$1/'
# M2: the wait for a process of no job no longer collects them.
mutate M2 's/(\/\* Collects the background jobs that ended while the process ran\. \*\/\n)\tsh_job_poll\(\);\n/$1/'
# M3: the kill builtin no longer collects them.
mutate M3 's/(kill -0 sees a finished job as gone rather than as a zombie\.\n\t \*\/\n)\tsh_job_poll\(\);\n/$1/'
# M4: the poll asks after nothing.
mutate M4 's/\t\t\tif \(state == PROCESS_DONE\)\n\t\t\t\tcontinue;\n/\t\t\tcontinue;\n/'
# M5: the poll forgets to record what it reaped (the status is lost).
mutate M5 's/(\t\t\tif \(pid <= 0\)\n\t\t\t\tcontinue;\n)\t\t\tprocess_record\(&job->processes\[member\], status\);\n/$1/'

if [ "$survived" -eq 0 ]; then
	echo "mutations: all killed"
	exit 0
fi
echo "mutations: $survived survived or not applied"
exit 1
