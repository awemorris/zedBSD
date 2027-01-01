#!/bin/sh
# Mutation check of tests/shutdown-volumes-host-test.c.
#
#   sh tests/shutdown-volumes-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing of system_shutdown_volumes() in a copy of
# src/kern/shutdown.c; the scenarios named for it must FAIL.  Prints
# `NAME: KILLED` or `NAME: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived or did not apply.  The unmutated copy must PASS first.
#
# No file of the tree is changed and nothing is removed: without a WORKDIR a
# new directory is made under build/tmp each run.  A WORKDIR given by name
# must not exist yet.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir "$WORK" || exit 1
else
	WORK=$(mktemp -d "$ROOT/build/tmp/shutdown-volumes-mut.XXXXXX") || exit 1
fi
SOURCE=$ROOT/src/kern/shutdown.c
survived=0
n=0

# run_test NAME: runs the whole test against a copy; its status is the test's.
run_test() {
	SHUTDOWN_C=$WORK/$1.c sh "$ROOT/tests/shutdown-volumes-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
}

# mutate ID PERL-EXPRESSION SCENARIO...: applies the expression to a copy of the
# source, runs the test, and expects each SCENARIO to fail.
mutate() {
	id=$1
	expr=$2
	shift 2
	n=$((n + 1))
	cp "$SOURCE" "$WORK/$id.c"
	perl -0pi -e "$expr" "$WORK/$id.c"
	if cmp -s "$SOURCE" "$WORK/$id.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	run_test "$id"
	missed=""
	for name in "$@"; do
		grep -q "^$name: FAIL" "$WORK/$id.log" || missed="$missed $name"
	done
	if grep -q "^FAIL (build)" "$WORK/$id.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif [ -n "$missed" ]; then
		echo "$id: SURVIVED (not failed:$missed)"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($*)"
	fi
}

cp "$SOURCE" "$WORK/base.c"
run_test base || {
	echo "unmutated source fails"
	cat "$WORK/base.log"
	exit 1
}

# Where the function the mutations change begins.
VOLUMES='(\nsystem_shutdown_volumes\(\n.*?)'

# The writeback is ended instead of let go again.
mutate ends-writeback "s/${VOLUMES}writeback_shutdown_finish\\(0\\)/\$1writeback_shutdown_finish(1)/s" written
# The last try leaves the disks unflushed where a volume failed.
mutate no-last-flush "s/${VOLUMES}if \\(error == 0 \\|\\| last\\)/\$1if (error == 0)/s" fails-last
# A try that is not the last one flushes too.
mutate early-flush "s/${VOLUMES}if \\(error == 0 \\|\\| last\\)/\$1if (error == 0 || !last || last)/s" fails-once
# Another try is always announced.
mutate always-again "s/${VOLUMES}shutdown_limit_end\\(again\\)/\$1shutdown_limit_end(again | 1)/s" written fails-last
# Another try is never announced.
mutate never-again "s/${VOLUMES}shutdown_limit_end\\(again\\)/\$1shutdown_limit_end(again & 0)/s" fails-once
# The preparation is never given back.
mutate kept-claim "s/${VOLUMES}\\tshutdown_readers_restore\\(\\);\\n/\$1/s" written fails-once
# A prepared shutdown is not looked for.
mutate no-claim-check "s/${VOLUMES}\\tif \\(!claimed\\)\\n\\t\\treturn 0;\\n/\$1\\t(void)claimed;\\n/s" after-prepare

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
