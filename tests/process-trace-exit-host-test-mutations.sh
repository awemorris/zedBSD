#!/bin/sh
# Mutation check of tests/process-trace-exit-host-test.c.
#
#   sh tests/process-trace-exit-host-test-mutations.sh [WORKDIR]
#
# It covers how a change of session or group, and the end of a tracer, look
# for orphaned process groups, what counts there as a stopped member, and who
# takes what a tracer leaves.  Each mutation changes one thing in a copy of
# src/kern/proc/process.c; the test, built against the copy, must FAIL (its log
# holds a "FAIL" line; a build that fails does not count as killed).  Prints
# `omN: KILLED` or `omN: SURVIVED` and a last line with the count; exits 1 if
# any mutation survived, did not apply, or did not build.  The unmutated source
# must PASS first.  The tree's source is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/kern/proc/process.c
WORK=${1:-${TMPDIR:-build/tmp}/process-trace-exit-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.  Returns
# 0 if it passes, 1 if it fails, 2 if it does not build.
build_run() {
	$CC -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$($CC -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DKERN_PROCESS_TEST -DKERN_TEST_CHECKPOINTS -I"$ROOT/src/kern/proc" \
		-DPROCESS_TRACE_EXIT_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" \
		"$ROOT/tests/process-trace-exit-host-test.c" -o "$WORK/$1" \
		>"$WORK/$1.log" 2>&1 || return 2
	timeout 60 "$WORK/$1" >>"$WORK/$1.log" 2>&1 && return 0
	return 1
}

# mutate ID OLD NEW: replaces the first OLD (an exact string) with NEW in a
# copy and runs the test.
mutate() {
	id=$1
	n=$((n + 1))
	if ! OLD=$2 NEW=$3 SRC=$SRC OUT=$WORK/$id.c /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"], 1))
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	build_run "$id" "$WORK/$id.c"
	case $? in
	0)
		echo "$id: SURVIVED"
		survived=$((survived + 1))
		;;
	1)
		if grep -q '^FAIL ' "$WORK/$id.log"; then
			echo "$id: KILLED ($(grep -m1 '^FAIL ' "$WORK/$id.log"))"
		else
			echo "$id: FAILED WITHOUT A CHECK"
			survived=$((survived + 1))
		fi
		;;
	*)
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		;;
	esac
}

build_run base "$SRC" || { echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

# om1: a new session does not look at the groups of the children.
mutate om1 '		if (parent == process)
			process_group_recheck_locked(member->session, member->pgrp, 1);' '		if (parent == NULL)
			process_group_recheck_locked(member->session, member->pgrp, 1);'
# om2: a new session orphans the group of a child without telling it.
mutate om2 '		if (parent == process)
			process_group_recheck_locked(member->session, member->pgrp, 1);' '		if (parent == process)
			process_group_recheck_locked(member->session, member->pgrp, 0);'
# om3: a new session takes the tracer for the parent of a traced process.
mutate om3 '		parent = member->parent;
		if (member->traced)
			parent = member->trace_parent;
		if (parent == process)' '		parent = member->parent;
		if (parent == process)'
# om4: a process brings the flag of its old group into the one it joins.
mutate om4 '			target->flags &= ~PROCESS_PGRP_ORPHANED;
			target->flags |= member->flags & PROCESS_PGRP_ORPHANED;' ''
# om5: a process takes the flag of the group it leaves for that of the one it joins.
mutate om5 '			    member->pgrp != pgid)
				continue;
			target->flags &=' '			    member->pgrp != old_pgrp)
				continue;
			target->flags &='
# om6: the group that is joined is not told what the move changed.
mutate om6 '		process_group_recheck_locked(target->session, pgid, 1);' '		process_group_recheck_locked(target->session, pgid, 0);'
# om7: a stop for a tracer counts as a stopped member.
mutate om7 '		if (!member->traced &&
		    (member->state == PROCESS_STOPPED || stop_begun != 0))' '		if ((member->state == PROCESS_STOPPED || stop_begun != 0))'
# om8: the group that is left is not told what the move changed.
mutate om8 '		process_group_recheck_locked(target->session, old_pgrp, 1);' '		process_group_recheck_locked(target->session, old_pgrp, 0);'
# om9: a stop that has only begun does not count.
mutate om9 '		    (member->state == PROCESS_STOPPED || stop_begun != 0))' '		    (member->state == PROCESS_STOPPED || (0 && stop_begun != 0)))'
# om10: the new group of a session is not told that it is orphaned.
mutate om10 '	process_group_recheck_locked(process->session, process->pgrp, 1);' '	process_group_recheck_locked(process->session, process->pgrp, 0);'
# om11: what cannot go back to its parent stays a child of the dying tracer.
mutate om11 '		if (adopter != &process0) {
			trace_reparent_locked(child, adopter);' '		if (0 && adopter != &process0) {
			trace_reparent_locked(child, adopter);'
# om12: what goes to init is not looked at, so that its job is not told.
mutate om12 '	process_group_recheck_locked(child->session, child->pgrp, 1);

	/* Reports that a process was let go. */' '	process_group_recheck_locked(child->session, child->pgrp, 0);

	/* Reports that a process was let go. */'
# om13: the kernel process takes a child without the mark that has it reaped.
mutate om13 '		if (adopter != &process0) {
			trace_reparent_locked(child, adopter);' '		if (1) {
			trace_reparent_locked(child, adopter);'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
