#!/bin/sh
# Mutation check of tests/shutdown-give-up-host-test.c.
#
#   sh tests/shutdown-give-up-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the kernel sources; the
# scenarios named for it must FAIL.  A scenario is named PROGRAM:NAME, where
# PROGRAM is "pass" (the test's own page write-back) or "objects" (the
# kernel's).  Prints `NAME: KILLED` or `NAME: SURVIVED` and a last line with
# the count; exits 1 if any mutation survived or did not apply.  The
# unmutated copy must PASS first.  The mutations of the disk layer's report
# are run against tests/ufs-bad-sector-host-test.c, which links the whole of
# src/kern/block/disk.c.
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
	WORK=$(mktemp -d "$ROOT/build/tmp/shutdown-give-up-mut.XXXXXX") || exit 1
fi
TREE=$WORK/tree
LIMIT=src/kern/vfs/shutdown-limit.c
MOUNT=src/kern/vfs/mount.c
SHUTDOWN=src/kern/shutdown.c
WRITEBACK=src/kern/block/writeback.c
OBJECTS=src/kern/vm/object-sync.c
BUF_LAYER=src/kern/block/buf.c
DISK_LAYER=src/kern/block/disk.c
survived=0
n=0

# The copy the mutations are made in.
mkdir -p "$TREE/src/kern/vfs" "$TREE/src/kern/block" "$TREE/src/kern/vm"
cp -R "$ROOT/include" "$TREE/include"
for file in "$LIMIT" "$MOUNT" "$SHUTDOWN" "$WRITEBACK" "$OBJECTS" \
    src/kern/vm/object-internal.h src/kern/vm/reclaim-internal.h \
    src/kern/block/io.c src/kern/block/disk.c src/kern/block/buf.c; do
	cp "$ROOT/$file" "$TREE/$file"
done

# run_test NAME [SCENARIOS]: runs the test against the copy, all of it or the
# scenarios named; its status is the test's.
run_test() {
	ONLY=${2:-} TREE=$TREE sh "$ROOT/tests/shutdown-give-up-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
}

# mutate ID FILE PERL-EXPRESSION SCENARIO...: applies the expression to the
# copy of FILE, runs the test, and expects each SCENARIO to fail.
mutate() {
	id=$1
	file=$2
	expr=$3
	shift 3
	n=$((n + 1))
	perl -0pi -e "$expr" "$TREE/$file"
	if cmp -s "$ROOT/$file" "$TREE/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	run_test "$id" "$*"
	missed=""
	for scenario in "$@"; do
		grep -q "^${scenario%%:*} ${scenario#*:}: FAIL" "$WORK/$id.log" ||
		    missed="$missed $scenario"
	done
	if grep -q "^BUILD FAILED" "$WORK/$id.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif [ -n "$missed" ]; then
		echo "$id: SURVIVED (not failed:$missed)"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($*)"
	fi

	# Puts the copy back for the next mutation.
	cp "$ROOT/$file" "$TREE/$file"
}

# mutate_disk ID PERL-EXPRESSION: applies the expression to the copy of the
# disk layer, and expects the scenario of its report to fail.
mutate_disk() {
	id=$1
	n=$((n + 1))
	perl -0pi -e "$2" "$TREE/$DISK_LAYER"
	if cmp -s "$ROOT/$DISK_LAYER" "$TREE/$DISK_LAYER"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	DISK=$TREE/$DISK_LAYER sh "$ROOT/tests/ufs-bad-sector-host-test.sh" "$WORK/$id" line-shutdown-bio >"$WORK/$id.log" 2>&1
	if grep -q "^BUILD FAILED" "$WORK/$id.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif grep -q "^line-shutdown-bio: FAIL" "$WORK/$id.log"; then
		echo "$id: KILLED (line-shutdown-bio)"
	else
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	fi

	# Puts the copy back for the next mutation.
	cp "$ROOT/$DISK_LAYER" "$TREE/$DISK_LAYER"
}

# mutate_bad ID SUITE FILE PERL-EXPRESSION SCENARIO: applies the expression to
# the copy of FILE (the limit, the shutdown or the buffer cache), and expects SCENARIO of
# tests/SUITE-bad-sector-host-test.c to fail.
mutate_bad() {
	id=$1
	suite=$2
	file=$3
	scenario=$5
	n=$((n + 1))
	perl -0pi -e "$4" "$TREE/$file"
	if cmp -s "$ROOT/$file" "$TREE/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	LIMIT_C=$TREE/$LIMIT BUF=$TREE/$BUF_LAYER SHUTDOWN_C=$TREE/$SHUTDOWN \
	    sh "$ROOT/tests/$suite-bad-sector-host-test.sh" "$WORK/$id" "$scenario" >"$WORK/$id.log" 2>&1
	if grep -q "^BUILD FAILED" "$WORK/$id.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif grep -q "^$scenario: FAIL" "$WORK/$id.log"; then
		echo "$id: KILLED ($scenario)"
	else
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	fi

	# Puts the copy back for the next mutation.
	cp "$ROOT/$file" "$TREE/$file"
}

run_test base || {
	echo "unmutated sources fail"
	cat "$WORK/base.log"
	exit 1
}

# A failure before the last sync skips it.
mutate no-final-after-failure "$SHUTDOWN" 's/if \(mount_sync_final != NULL\) \{/if (first_error == 0 && mount_sync_final != NULL) {/' \
    pass:unmount-stuck pass:readers-stuck
# A volume that wrote no more counts as one that did.
mutate progress-or-equal "$LIMIT" 's/left < limit->least/left <= limit->least/' \
    pass:quick-failure pass:quick-flush pass:progress pass:no-stop pass:late-reads pass:long-gaps
# What the volume wrote since is not looked at.
mutate progress-ignored "$LIMIT" 's/if \(left < limit->least \|\| lines < limit->least_lines\)/if (limit->failed == 0)/' \
    pass:progress pass:writing-again-kept pass:each-once-slow pass:each-once pass:each-once-few \
    pass:advanced-then-broken objects:each-once objects:advanced-then-broken
# A gap counts however long it is.
mutate no-gap-cap "$LIMIT" 's/round_gap = gap_limit;/round_gap += 0;/' \
    pass:long-gaps pass:late-single-failure
# The time between the tries counts for nothing.
mutate no-gap "$LIMIT" 's/limit->waiting \+= round_gap;/limit->waiting += 0;/' \
    pass:quick-failure pass:quick-flush pass:progress pass:no-stop pass:late-reads pass:long-gaps
# The time of a failed request counts for nothing.
mutate no-failing "$LIMIT" 's/pending \+= now - submitted;/pending += 0;/' \
    pass:slow-failure pass:slow-failure-plain pass:parallel pass:no-stop-slow pass:other-thread \
    pass:slow-recovery pass:slow-recovery-flush
# Requests that ran at the same time count each.
mutate no-overlap "$LIMIT" 's/submitted = counted_until;/submitted += 0;/' \
    pass:parallel
# Any thread's requests count.
mutate any-thread "$LIMIT" 's/if \(thread != current\)/if (thread != current && current == NULL)/' \
    pass:other-thread
# What failed before a volume's turn is charged to it.
mutate pending-kept "$LIMIT" 's/(limit = &mount->m_shutdown;\n)\tpending = 0;\n/$1/' \
    pass:stop-waits objects:stop-waits
# A writer with the pages of a volume given up is disposed of.
mutate not-stranded "$WRITEBACK" 's/ && !worker->gave_up\)/)/' \
    pass:no-stop pass:no-stop-slow
# The writer's pass is not cut.
mutate pass-not-cut "$WRITEBACK" 's/if \(workers\[index\]\.state != WB_LIVE\)\n\t\t\tends = 1;/if (workers[index].state != WB_LIVE)\n\t\t\tends = 0;/' \
    pass:pass-cut objects:pass-cut
# A volume that was written is looked at for its time all the same.  Only a
# volume with nothing to write shows it: one that wrote its pages shows
# progress, and is not given up when judged either.
mutate success-checks-limit "$LIMIT" 's/if \(error == 0 && !limit->gave_up\)/if (error == 0 \&\& !limit->gave_up \&\& limit->told)/' \
    pass:short-recovered-clean
# Another limit does not count the volume's time again.
mutate no-recount "$LIMIT" 's/if \(limit->counted_for != round_limit && /if (limit->counted_for == 0 \&\& /' \
    pass:short-after-long-stuck
# The limit given is not the one used.
mutate argument-ignored "$LIMIT" 's/round_limit = limit_ms;/round_limit = limit_ms * 0 + SHUTDOWN_LIMIT_MS;/' \
    pass:short-after-long
# The kernel's pass does not leave the rest to whoever waits for it.
mutate objects-no-pass-ends "$OBJECTS" 's/if \(ends\) \{/if (ends \&\& mount == NULL) {/' \
    objects:pass-cut
# The kernel's pass goes on where the shutdown ends it.
mutate objects-pass-goes-on "$OBJECTS" 's/if \(over\)\n\t\t\treturn first_error;/if (over \&\& mount == NULL)\n\t\t\treturn first_error;/' \
    objects:no-stop-slow objects:healthy-first
# The pages the kernel's write-back gives up are not counted.
mutate objects-no-dropped "$OBJECTS" 's/\(void\)atomic_u64_fetch_add_relaxed\(&object->inode->i_mount->m_pages_dropped, dropped\);/(void)atomic_u64_fetch_add_relaxed(&object->inode->i_mount->m_pages_dropped, 0);/' \
    objects:slow-failure objects:slow-failure-plain
# The kernel counts no dirty page of a mount.
mutate objects-no-count "$OBJECTS" 's/\t\t\tcount\+\+;\n/\t\t\tcount += 0;\n/' \
    objects:no-stop
# A disk whose lines could not be written is not flushed.
mutate flush-skipped "$SHUTDOWN" 's/flush_error = bio_flush\(disk\);/flush_error = 0;\n\t\t\tif (error == 0)\n\t\t\t\tflush_error = bio_flush(disk);/' \
    pass:unflushed-lines

# The shutdown waits for whoever holds the writeback's policy.
mutate begin-waits "$WRITEBACK" 's/\tacquired = mutex_trylock\(&policy_control\);/\tacquired = 1;\n\tmutex_lock(\&policy_control);/' \
    pass:unmount-in-sync objects:unmount-in-sync
# So does the end of a shutdown that never closed the writeback.
mutate finish-waits "$WRITEBACK" 's/\tif \(atomic_load_acquire\(&policy_shutdown\) != 1\)\n\t\treturn;\n\tmutex_lock\(&policy_control\);/\tmutex_lock(\&policy_control);\n\tif (atomic_load_acquire(\&policy_shutdown) != 1) {\n\t\tmutex_unlock(\&policy_control);\n\t\treturn;\n\t}/' \
    pass:unmount-in-sync objects:unmount-in-sync
# A shutdown refused because of an unmount keeps the policy.
mutate begin-keeps-policy "$WRITEBACK" 's/(if \(workers\[index\]\.unmount != NULL\) \{\n)\t\t\tmutex_unlock\(&policy_control\);\n(\t\t\treturn EBUSY;\n\t\t\}\n\t\}\n\n\tatomic_store_release\(&policy_shutdown, 1\))/$1$2/' \
    pass:unmount-in-sync objects:unmount-in-sync

# A volume is judged after a file that did not fail.
mutate judged-without-failure "$LIMIT" 's/if \(error == 0 \|\| limit->gave_up\)/if ((error == 0 \&\& limit == NULL) \|\| limit->gave_up)/' \
    pass:retried-kept objects:retried-kept
# What is left is not counted again before the volume is given up.
mutate give-up-without-count "$LIMIT" 's/advanced = note_progress\(mount, limit\);\n\tif \(advanced\)/advanced = 0;\n\tif (advanced)/' \
    pass:writing-again-kept objects:writing-again-kept pass:advanced-then-broken pass:flush-after-progress
# That a volume wrote on in this preparation is forgotten once looked at.
mutate progress-forgotten "$LIMIT" 's/if \(limit->advanced != round_number\) \{\n/if (limit->advanced != round_number || (limit->advanced = 0)) {\n/' \
    pass:writing-again-kept pass:flush-after-progress
# The time of a success is not taken out of a failure beside it.
mutate success-not-accounted "$LIMIT" 's/\t(\/\* Success or not[^\n]*\n)\tcounted_until = now;\n/\t$1\tif (error != 0)\n\t\tcounted_until = now;\n/' \
    pass:parallel-success objects:parallel-success
# The time of a volume given up is still counted.
mutate counted-after-give-up "$LIMIT" 's/(\tif \(limit->gave_up\) \{\n)\t\tpending = 0;\n/$1\t\tlimit->failing += pending;\n\t\tpending = 0;\n/' \
    pass:passing-then-broken objects:passing-then-broken
# The disk layer reports no request.
# The lines of the buffer cache are not looked at.
mutate lines-not-counted "$LIMIT" 's/lines = buf_dirty_lines\(mount->m_disk\);/lines = 0;/' \
    pass:lines-after-pages objects:lines-after-pages
mutate_bad lines-not-counted-ufs ufs "$LIMIT" 's/lines = buf_dirty_lines\(mount->m_disk\);/lines = 0;/' lines-once
mutate_bad lines-not-counted-fat fat "$LIMIT" 's/lines = buf_dirty_lines\(mount->m_disk\);/lines = 0;/' \
    fat-lines-thrice
# As many lines as before count as fewer.
mutate lines-or-equal "$LIMIT" 's/lines < limit->least_lines/lines <= limit->least_lines/' \
    pass:lines-in-turn pass:quick-failure pass:no-stop
# The lines are not counted anew when fewer pages are left.
mutate lines-kept-past-pages "$LIMIT" 's/limit->least_lines = lines;\n\t\tlimit->advanced/if (lines < limit->least_lines)\n\t\t\tlimit->least_lines = lines;\n\t\tlimit->advanced/' \
    pass:lines-after-pages
# The fewest lines follow every count.
mutate lines-follow "$LIMIT" 's/\n\tif \(limit->advanced != round_number\)/\n\tlimit->least_lines = lines;\n\tif (limit->advanced != round_number)/' \
    pass:lines-in-turn
# The lines of the whole disk are counted, a neighbour's too.
mutate_bad lines-of-the-leaf ufs "$BUF_LAYER" 's/if \(buffer->b_block \+ buffer->b_block_count <= start\)\n\t\t\tcontinue;\n\t\tif \(buffer->b_block >= end\)\n\t\t\tcontinue;\n\t\tcount\+\+;/(void)start;\n\t\t(void)end;\n\t\tcount++;/' \
    lines-of-the-range
# The last tries of a disk's lines.
mutate_bad rest-error-kept ufs "$SHUTDOWN" 's/if \(\*lines != 0\)\n\t\treturn error;/if (*lines != 0 || left.flush_error == 0)\n\t\treturn error;/' \
    line-rest-written
mutate_bad rest-flush-dropped ufs "$SHUTDOWN" 's/return left\.flush_error;/return left.flush_error * 0;/' \
    line-rest-flush-last
mutate_bad rest-count-unsaid ufs "$SHUTDOWN" 's/error != 0 && error != ENXIO && lines != 0/error != 0 \&\& error != ENXIO \&\& lines == 0/' \
    line-rest-lost
mutate_bad rest-screen-hidden ufs "$SHUTDOWN" 's/kern_text_reveal\(\);/(void)0;/' \
    line-rest-lost
mutate_bad rest-not-written ufs "$SHUTDOWN" 's/buf_write_left\(disk, SHUTDOWN_LINES_MS, &left\);/left.flush_error = 0;/' \
    line-rest-written

# The lines on the screen.
# How long nothing was written is not looked at.
mutate idle-not-looked-at "$LIMIT" 's/if \(idle >= SHUTDOWN_NOTICE_FIRST_MS\)/if (0)/' \
    pass:notice-names pass:notice-written
# Every try counts the seconds and the bytes anew.
mutate seconds-per-try "$LIMIT" 's/if \(round_number == 0 \|\| round_gap > fresh_limit\)/if (round_gap <= fresh_limit \|\| round_gap > fresh_limit)/' \
    pass:notice-next-try
# A try long after the last goes on counting.
mutate never-fresh "$LIMIT" 's/round_number == 0 \|\| round_gap > fresh_limit/round_number == 0 \|\| (round_gap > fresh_limit && 0)/' \
    pass:notice-next-try
# The files left are not said.
mutate left-unsaid "$LIMIT" 's/if \(files != 0\) \{/if (0) {/' \
    pass:notice-next-try objects:notice-next-try
# Another thread's writes count.
mutate others-written "$LIMIT" \
    's/\/\* Another thread.s writes are not the shutdown.s. \*\/\n\tmeasured = preparing\(\);/measured = 1;/' \
    pass:notice-written
# What is left adds up over the tries.
mutate round-left-kept "$LIMIT" 's/\tround_left = 0;\n/\t;\n/' \
    pass:notice-two-tries
# A request that was not a write counts as written, and one that failed.
mutate_disk any-request-written 's/error == 0 \&\& bio->b_op == BIO_WRITE\)/error == 0)/'
mutate_disk failed-write-written 's/error == 0 \&\& bio->b_op == BIO_WRITE\)/bio->b_op == BIO_WRITE)/'
mutate_disk bio-not-reported 's/shutdown_limit_request\(bio->b_submitted, error\);\n/;\n/'
# The disk layer reports only the failed ones.
mutate_disk bio-success-not-reported 's/if \(shutdown_limit_request != NULL\)/if (error != 0 \&\& shutdown_limit_request != NULL)/'

# The volumes are written in the order they are mounted, whatever failed before.
mutate unsorted "$MOUNT" 's/mount_order_by_failure\(snapshot, count\);/mount_order_by_failure(snapshot, 0);/' \
    pass:known-last objects:known-last
# A volume that failed is written again in the same preparation.
mutate asked-again "$MOUNT" 's/(\t\tmount_release\(snapshot\[index\]\);\n\t\}\n\n\t\/\* Reports the first error)/\t\t{\n\t\t\tstatic unsigned char again[MOUNT_MAX];\n\n\t\t\tif (final \&\& !again[index] \&\& mount_failed_before(snapshot[index])) {\n\t\t\t\tagain[index] = 1;\n\t\t\t\tindex--;\n\t\t\t\tcontinue;\n\t\t\t}\n\t\t}\n$1/' \
    pass:rest-next-time objects:rest-next-time
# A volume new to failing tries every file at once.
mutate first-failure-goes-on "$LIMIT" 's/if \(!failed\)\n\t\treturn 1;/if (!failed)\n\t\treturn 0;/' \
    pass:healthy-first objects:healthy-first
# A volume that failed before ends its pass at its first failed file too.
mutate second-failure-ends "$LIMIT" 's/(the pass goes on to the next file\. \*\/\n)\treturn 0;/$1\treturn 1;/' \
    pass:passing-then-broken objects:passing-then-broken
# The first preparation takes every volume for one that failed at the last.
mutate never-failed-counts "$LIMIT" 's/if \(limit->failed == 0\)\n\t\treturn 0;/if (limit->failed == 0 \&\& limit == NULL)\n\t\treturn 0;/' \
    pass:healthy-first objects:healthy-first
# The time of a file that was written is charged with the next failure.
mutate file-success-counted "$LIMIT" 's/(if \(error == 0 \|\| limit->gave_up\) \{\n)\t\tpending = 0;/$1\t\tif (limit->gave_up)\n\t\t\tpending = 0;/' \
    pass:retried-beside-broken objects:retried-beside-broken
# The time of a volume's sync that succeeded is charged.
mutate sync-success-counted "$LIMIT" 's/(if \(error == 0 && !limit->gave_up\) \{\n)\t\tpending = 0;/$1\t\tlimit->failing += pending;\n\t\tpending = 0;/' \
    pass:retried-kept pass:recovered-kept objects:retried-kept objects:recovered-kept
# A private volume that no bind shows is not written.
mutate private-left "$MOUNT" 's/if \(!private\)\n\t\t\tcontinue;/if (private >= 0)\n\t\t\tcontinue;/' \
    pass:private-writer objects:private-writer pass:private-sync
# Only a shutdown writes it.
mutate private-final-only "$MOUNT" 's/if \(!private\)\n\t\t\tcontinue;/if (!private || !final)\n\t\t\tcontinue;/' \
    pass:private-sync objects:private-sync
# A volume given up is written again.
mutate given-up-again "$MOUNT" 's/if \(gave_up\) \{\n\t\t\tmount_release/if (gave_up \&\& !final) {\n\t\t\tmount_release/' \
    pass:given-up-skipped objects:given-up-skipped
# The pages of a volume given up go with a barrier for each file.
mutate leave-with-barrier "$MOUNT" 's/\(void\)vm_object_writeback_mount\(mountp, NULL, 0\);/(void)vm_object_sync_mount_buffer(mountp, NULL, 0);/' \
    pass:stopped-barrier-slow
# A success between two failures forgets the waiting.
mutate waiting-reset "$LIMIT" 's/(\t\tlimit->failed = round_number;\n\t\}\n)/\t\tif (limit->failed != 0 \&\& limit->failed + 1U != round_number)\n\t\t\tlimit->waiting = 0;\n$1/' \
    pass:failing-in-turn objects:failing-in-turn
# The pass goes on past the file that gave the volume up.
mutate give-up-goes-on "$LIMIT" 's/if \(over\)\n\t\treturn 1;/if (over)\n\t\treturn 0;/' \
    pass:stopped-barrier-slow

# A sync of the mount out of memory takes the place of a failure nobody was
# told of.
mutate nomem-recorded "$MOUNT" 's/(.*)!passes && /$1passes >= 0 && /s' \
    pass:nomem-keeps-eio objects:nomem-keeps-eio
# So does a barrier of the file system's alone.
mutate nomem-recorded-backend "$MOUNT" 's/!passes && /passes >= 0 && /' \
    pass:nomem-keeps-eio-backend objects:nomem-keeps-eio-backend

# The first line comes at once.
mutate notice-at-once "$LIMIT" 's/kern_ms_to_ticks\(SHUTDOWN_NOTICE_FIRST_MS\)/0/' \
    pass:notice-quick
# One sleep is taken for the whole wait.
mutate notice-one-sleep "$LIMIT" 's/(kern_thread_sleep_until\(deadline\);\n)\t\t\tcontinue;\n/$1/' \
    pass:notice-early-wake
# The screen is not taken back.
mutate notice-hidden "$LIMIT" 's/\t\t\tkern_text_reveal\(\);\n//' \
    pass:notice-long
# The screen is taken back after the first line.
mutate notice-revealed-late "$LIMIT" 's/\t\t\tkern_text_reveal\(\);\n\t\t\trevealed = 1;\n//; s/(\t\t\/\* The next line is counted)/\t\tif (!revealed) {\n\t\t\tkern_text_reveal();\n\t\t\trevealed = 1;\n\t\t}\n\n$1/' \
    pass:notice-long
# Every wake says it, however early.
mutate notice-every-wake "$LIMIT" 's/if \(now < deadline\) \{/if (now < deadline \&\& !revealed) {/' \
    pass:notice-long
# A thread of an earlier try goes on in the next.
mutate notice-other-round "$LIMIT" 's/if \(speaker != round\)/if (speaker != round \&\& speaker == 0)/' \
    pass:notice-retry
# The thread goes on after the preparation ended.
mutate notice-after-end "$LIMIT" 's/if \(!waited\)\n\t\treturn 0;/if (!waited \&\& round == 0)\n\t\treturn 0;/' \
    pass:notice-quick pass:quiet-request
# The name of a written volume stays.
mutate notice-name-stays "$LIMIT" 's/(\/\* The notice names no volume between two of them. \*\/\n)\t__atomic_store_n\(&writing, NULL, __ATOMIC_RELEASE\);\n/$1/' \
    pass:notice-names
# The preparation is not looked at again once the screen is back.
mutate notice-not-rechecked "$LIMIT" 's/(\/\* Showing it takes a while[^\n]*\n)\t\tcurrent = notice_current\(round\);\n\t\tif \(!current\)\n\t\t\treturn;\n/$1/' \
    pass:notice-late-end
# The measurement ends before the disks are flushed, and the notice with it.
mutate notice-ends-early "$SHUTDOWN" 's/(\tshutdown_disks_flush\(\);\n)/\tshutdown_limit_end(0);\n$1/' \
    pass:notice-flush

# A file written is not counted out of those left.
mutate count-kept "$LIMIT" 's/limit->files_left--;/limit->files_left -= 0;/' \
    pass:notice-first objects:notice-first
# The kernel counts no file with something to write.
mutate objects-no-file-count "$OBJECTS" 's/\(\*files\)\+\+;/(*files) += 0;/' \
    objects:notice-first objects:notice-next-try
# A file with nothing to write is counted out too.
mutate count-clean-file "$LIMIT" 's/error == 0 && \(what & SHUTDOWN_FILE_DIRTY\) != 0 && /error == 0 \&\& /' \
    objects:notice-first
# Nothing is said between two tries.
mutate silent-between "$LIMIT" 's/if \(!waited\)/if (!waited || round != 0)/' \
    pass:quiet-gaps objects:quiet-gaps
# A thread of an earlier try is never taken over.
mutate speaker-kept "$LIMIT" 's/__atomic_store_n\(&notice_speaker, round_number, __ATOMIC_RELEASE\);/if (notice_speaker == 0)\n\t\t\t__atomic_store_n(&notice_speaker, round_number, __ATOMIC_RELEASE);/' \
    pass:notice-retry
# The part is handed over even where no thread could be made.
mutate speaker-handed-anyway "$LIMIT" 's/\tif \(error == 0\) \{\n\t\t__atomic_store_n\(&notice_speaker, round_number, __ATOMIC_RELEASE\);\n/\t__atomic_store_n(&notice_speaker, round_number, __ATOMIC_RELEASE);\n\tif (error == 0) {\n/' \
    pass:quiet-one-thread pass:quiet-no-thread
# The thread kept from boot is not used.
mutate spare-not-used "$LIMIT" 's/if \(error != 0 && spare != NULL\)/if (error != 0 \&\& spare != NULL \&\& round_number == 0)/' \
    pass:quiet-no-thread pass:quiet-spare-then-made
# It is kept after it was used.
mutate spare-kept "$LIMIT" 's/\t\tspare = NULL;\n(\t\tspare_round = round_number;)/$1/' \
    pass:quiet-no-thread pass:quiet-spare-then-made
# It is not told which preparation it speaks for.
mutate spare-round-unset "$LIMIT" 's/\t\tspare_round = round_number;\n//' \
    pass:quiet-no-thread pass:quiet-spare-then-made
# It is used although a thread could be made.
mutate spare-first "$LIMIT" 's/if \(error != 0 && spare != NULL\)/if (spare != NULL)/' \
    pass:spare-unused
# It is started at boot.
mutate spare-at-boot "$LIMIT" 's/(\t\tspare = NULL;\n)(\}\n)/$1\telse\n\t\tkern_thread_start_detached(spare);\n$2/' \
    pass:spare-unused
# The files of earlier tries stay in the count.
mutate round-files-kept "$LIMIT" 's/\tatomic_u64_store_release\(&round_files, 0\);\n//' \
    pass:notice-tries objects:notice-tries
# A clock set back is not looked for.
mutate clock-unchecked "$LIMIT" 's/(counts none\. \*\/\n\tfirst = atomic_u64_load_acquire\(&first_started\);\n\tseconds = 0;\n\t)if \(now > first\)/$1if (now != first)/' \
    pass:notice-clock
mutate retry-clock-unchecked "$LIMIT" 's/(now = clock_ticks\(\);\n\tfirst = atomic_u64_load_acquire\(&first_started\);\n\tseconds = 0;\n\t)if \(now > first\)/$1if (now != first)/' \
    pass:notice-clock
# Nothing is said while nothing is written.
mutate silent-idle "$LIMIT" 's/\t\tdoing = "trying to write";\n/\t\treturn;\n/' \
    pass:quiet-request objects:quiet-request

# A volume that wrote on keeps the time it was charged.
mutate rest-keeps-failing "$LIMIT" 's/limit->failing = 0;\n\t\treturn JUDGED_REST;/return JUDGED_REST;/' \
    pass:each-once-slow objects:each-once-slow
# A volume that wrote on goes on with its pass.
mutate rest-walks-on "$LIMIT" 's/(limit->failing = 0;\n\t\t)return JUDGED_REST;/$1return 0;/' \
    pass:advanced-then-broken objects:advanced-then-broken
# The first failure counts as progress.  Where a file fails, the walk judges
# the volume at once, and gives it up before the mark is looked at again.
mutate first-advances "$LIMIT" 's/(limit->least_lines = lines;\n)(\t\t\}\n\t\treturn 0;)/$1\t\t\tlimit->advanced = round_number;\n$2/' \
    pass:slow-recovery-flush
# A volume that wrote on is taken as written.
mutate rest-is-written "$LIMIT" 's/over == JUDGED_GIVEN_UP/over != 0/' \
    pass:flush-after-progress objects:flush-after-progress
# A volume that wrote no more starts its time again too.
mutate always-rest "$LIMIT" 's/if \(advanced\) \{\n(\t\t\/\* One that is only late)/if (advanced >= 0) {\n$1/' \
    pass:slow-failure pass:dead-many

# The order of a shutdown's walk and the rests.
# The files are taken in their own order.
mutate walk-unnumbered "$OBJECTS" 's/walk\.number = shutdown_limit_pass\(mount, &walk\.retry_first\);/walk.number = 0;/' \
    objects:one-broken objects:one-broken-slow objects:broken-run
# No walk is ended early.
mutate no-early-rest "$LIMIT" 's/early = 1;/early = 0;/' \
    objects:broken-run objects:twice-then-once objects:advanced-then-broken
# No rest at the limit.
mutate no-rest "$LIMIT" 's/if \(rest\) \{/if (rest \&\& early) {/' \
    objects:writing-again-kept objects:two-broken-late objects:random-orders
# No second rest.
mutate no-second-rest "$LIMIT" 's/fresh && !limit->retry_first/fresh \&\& !limit->retry_first \&\& limit->rested == 0/' \
    objects:two-broken-late objects:random-orders
# A second rest after a retried file that failed too.
mutate second-rest-any "$LIMIT" 's/else if \(fresh && !limit->retry_first\)/else if (!limit->retry_first)/' \
    objects:random-orders
# A second rest even when retries go first.
mutate second-rest-retrying "$LIMIT" 's/else if \(fresh && !limit->retry_first\)/else if (fresh)/' \
    objects:fail-twice-slow objects:passing-then-broken
# A file left mapped is taken to have something left.
mutate mapped-left "$OBJECTS" 's/if \(object->writeback_error != 0\)\n\t\treturn 1;/if (object->writeback_error != 0 || object->store_mapped != 0)\n\t\treturn 1;/' \
    objects:mapped-files
# Rests without end.
mutate rest-unmarked "$LIMIT" 's/limit->rested = round_number;/limit->rested = 0;/' \
    objects:random-orders objects:dies-midway
# The walk keeps to one end of the files never tried.
mutate no-turn "$OBJECTS" 's/walk->from_new = !walk->from_new;/walk->from_new = 0;/' \
    objects:one-broken objects:broken-run
# A volume rests for the files left only once it has failed before.
mutate rest-needs-failed "$LIMIT" 's/\} else if \(limit->more\) \{/} else if (limit->more \&\& limit->failed != 0) {/' \
    objects:first-late-once objects:first-late-broken objects:slow-recovery objects:short-slow-recovery \
    objects:dead-times-40-90 objects:long-single objects:first-request-dead
# A file never tried that is dirty only through its mapping is not left.
mutate left-untried-mapped "$OBJECTS" 's/has = object_has_writeback_locked\(object\);/has = object_left_locked(object);/' \
    objects:mapped-behind-broken
# A next try that does not come is waited for without end.
mutate notice-waits-forever "$LIMIT" 's/if \(now > ended && now - ended > longest\)/if (now > ended \&\& now - ended > longest * 1000000U)/' \
    pass:notice-rest-ends objects:notice-rest-ends
# The files counted again when the volume is judged are not shown.
mutate judge-count-unshown "$LIMIT" 's/(over = judge\(mount, what\);\n)\n\t\/\* Judging may have counted its files again. \*\/\n\tshow_files\(limit\);\n/$1/' \
    objects:notice-recount
# One retried file only.  one-broken-last-few takes as long with one: the
# oldest file is then the one retried, and the walk still reaches the broken
# file in the same try, after only files that pass.
mutate one-retry "$OBJECTS" 's/walk\.retries = 2;/walk.retries = 1;/' \
    objects:one-broken-last objects:one-broken-anywhere
# The walk does not wait for its second retry.
mutate no-retry-wait "$LIMIT" 's/\(what & SHUTDOWN_FILE_RETRY\) != 0/(what \& SHUTDOWN_FILE_RETRY) != 0 \&\& allowed == 0/' \
    objects:one-broken-last objects:one-broken-last-few objects:one-broken-anywhere objects:many-pages objects:random-orders
# It waits after any file.
mutate any-retry-wait "$OBJECTS" 's/if \(walk->first_retry\)\n\t\t\twhat \|= SHUTDOWN_FILE_RETRY;/what |= SHUTDOWN_FILE_RETRY;/' \
    objects:broken-run objects:dead-times-40-6
# A volume that wrote on does not rest again.
mutate rest-kept "$LIMIT" 's/limit->rested = 0;\n\t\tlimit->retry_first = 0;\n\t\tif/limit->retry_first = 0;\n\t\tif/' \
    objects:advanced-then-broken objects:random-orders
# The files never tried always go first.
mutate untried-first "$OBJECTS" 's/\(walk->retry_first \|\| untried == NULL\)/(untried == NULL)/' \
    objects:twice-then-once objects:one-broken-last objects:each-once
# The walk leaves no mark.
mutate no-mark "$OBJECTS" 's/object->shutdown_tries\+\+;/object->shutdown_tries += 0;/' \
    objects:one-broken-slow objects:first-try-long objects:new-while-writing
# A rest starts the time again.
mutate rest-restarts "$LIMIT" 's/limit->rested = round_number;/limit->rested = round_number;\n\t\tlimit->failing = 0;/' \
    objects:broken-run objects:dead-times-40-6
# The first try is not measured from what the volume had.
mutate no-start-count "$LIMIT" 's/if \(left < limit->least \|\| lines < limit->least_lines\)/if (limit->failed != 0 \&\& (left < limit->least || lines < limit->least_lines))/' \
    objects:first-try-long-last
# Progress of the first try asks the retries to go first.
mutate first-retries "$LIMIT" 's/limit->retry_first = 0;\n\t\tif \(limit->failed != 0\)\n\t\t\tlimit->retry_first = 1;/limit->retry_first = 1;/' \
    objects:first-try-long objects:new-while-writing
# A walk is numbered by its preparation.
mutate walk-by-preparation "$LIMIT" 's/pass_number\+\+;\n\treturn pass_number;/return round_number + pass_number * 0U;/' \
    objects:two-walks

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
