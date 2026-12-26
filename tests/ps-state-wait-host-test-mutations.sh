#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Breaks userland/base/ps/state.c, include/kern/wait-summary.h and the system
# device's class of a thread in ways ps-state-wait-host-test.c must notice and
# reports each one the test fails on.  Run from the top of the tree with
# TMPDIR set; the work goes under
# $TMPDIR.  The last line is "ps-state-wait mutations: PASS" when every one
# was caught.

set -u
export PATH=/usr/bin:$PATH
work="${TMPDIR:?TMPDIR must be set}/ps-state-wait-mutants"
mkdir -p "$work"
missed=0

# mutate NAME SOURCE OLD NEW: replaces the one text OLD in SOURCE with NEW
# and runs the test against the changed copy.
mutate() {
	name=$1
	source=$2
	old=$3
	new=$4
	tree=$work/$name
	mkdir -p "$tree/include/kern" "$tree/userland/base/ps" "$tree/src/kern/dev"
	cp include/kern/wait-summary.h "$tree/include/kern/wait-summary.h"
	cp userland/base/ps/state.c userland/base/ps/state.h "$tree/userland/base/ps/"
	cp src/kern/dev/system-device.c "$tree/src/kern/dev/system-device.c"
	case $source in
	*wait-summary.h) target="$tree/include/kern/wait-summary.h" ;;
	*system-device.c) target="$tree/src/kern/dev/system-device.c" ;;
	*) target="$tree/userland/base/ps/state.c" ;;
	esac
	OLD=$old NEW=$new /usr/bin/python3 -I - "$target" <<'PY'
import os, sys
text = open(sys.argv[1]).read()
old, new = os.environ['OLD'], os.environ['NEW']
if text.count(old) != 1:
    sys.exit('mutation target not found exactly once: ' + old)
open(sys.argv[1], 'w').write(text.replace(old, new))
PY
	[ $? -eq 0 ] || { echo "SETUP FAIL $name"; missed=1; return; }
	if TREE=$tree WERROR= sh tests/ps-state-wait-host-test.sh "$tree/out" >"$work/$name.log" 2>&1; then
		echo "SURVIVED $name"
		missed=1
	elif grep -q '^FAIL\|FAIL (' "$work/$name.log"; then
		echo "killed $name"
	else
		echo "BUILD FAIL $name (see $work/$name.log)"
		missed=1
	fi
}

mutate no-sleep-branch state.c \
	'	return '"'"'S'"'"';
}' \
	'	return '"'"'R'"'"';
}'
mutate sleeping-needs-more state.c \
	'sleeping_threads < threads' \
	'sleeping_threads <= threads'
mutate no-d-branch state.c \
	'	if (!kernel && uninterruptible_threads > 0U)
		return '"'"'D'"'"';' \
	''
mutate no-r-guard-for-zero-threads state.c \
	'if (threads == 0U || sleeping_threads < threads)' \
	'if (sleeping_threads < threads)'
mutate kernel-not-excluded state.c \
	'if (!kernel && uninterruptible_threads > 0U)' \
	'if (uninterruptible_threads > 0U)'
mutate stopped-checked state.c \
	'	if (state != PS_STATE_RUNNING)
		return ps_state_letters[state];' \
	''
mutate zombie-counted-live wait-summary.h \
	'	if (state_class == WAIT_THREAD_GONE)
		return;' \
	''
mutate running-counted-asleep wait-summary.h \
	'	if (state_class != WAIT_THREAD_SLEEPS)
		return;' \
	''
mutate interruptible-inverted wait-summary.h \
	'	if (interruptible == 0U)
		summary->uninterruptible++;' \
	'	if (interruptible != 0U)
		summary->uninterruptible++;'
mutate first-pc-overwritten wait-summary.h \
	'	if (summary->first_pc == 0U && pc != 0U) {' \
	'	if (pc != 0U) {'
mutate first-pc-fixed-by-zero wait-summary.h \
	'	if (summary->first_pc == 0U && pc != 0U) {' \
	'	if (summary->first_pc == 0U) {'
mutate live-not-counted wait-summary.h \
	'	summary->live++;
	if' \
	'	if'

mutate new-counted-running system-device.c \
	'if (state == THREAD_RUNNABLE ||' \
	'if (state == THREAD_NEW || state == THREAD_RUNNABLE ||'

if [ $missed -eq 0 ]; then
	echo "ps-state-wait mutations: PASS"
else
	echo "ps-state-wait mutations: FAIL"
	exit 1
fi
