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
DISK_LAYER=src/kern/block/disk.c
survived=0
n=0

# The copy the mutations are made in.
mkdir -p "$TREE/src/kern/vfs" "$TREE/src/kern/block" "$TREE/src/kern/vm"
cp -R "$ROOT/include" "$TREE/include"
for file in "$LIMIT" "$MOUNT" "$SHUTDOWN" "$WRITEBACK" "$OBJECTS" \
    src/kern/vm/object-internal.h src/kern/vm/reclaim-internal.h \
    src/kern/block/io.c src/kern/block/disk.c; do
	cp "$ROOT/$file" "$TREE/$file"
done

# run_test NAME: runs the whole test against the copy; its status is the test's.
run_test() {
	TREE=$TREE sh "$ROOT/tests/shutdown-give-up-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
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
	run_test "$id"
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

run_test base || {
	echo "unmutated sources fail"
	cat "$WORK/base.log"
	exit 1
}

# The writeback's drain does not ask the limit.
mutate begin-no-settle "$WRITEBACK" 's/error = shutdown_limit_settle\(policies\[index\]\.mount, error\);\n//' \
    pass:slow-failure pass:quick-failure pass:quick-flush pass:no-stop pass:no-stop-slow pass:long-gaps pass:slow-recovery
# A failure before the last sync skips it.
mutate no-final-after-failure "$SHUTDOWN" 's/if \(mount_sync_final != NULL\) \{/if (first_error == 0 && mount_sync_final != NULL) {/' \
    pass:others-written pass:unmount-stuck pass:readers-stuck
# A volume that wrote no more counts as one that did.
mutate progress-or-equal "$LIMIT" 's/left < limit->least/left <= limit->least/' \
    pass:quick-failure pass:quick-flush pass:progress pass:no-stop pass:late-reads pass:long-gaps
# What the volume wrote since is not looked at.
mutate progress-ignored "$LIMIT" 's/limit->failed == 0 \|\| left < limit->least/limit->failed == 0/' \
    pass:progress
# A gap counts however long it is.
mutate no-gap-cap "$LIMIT" 's/round_gap = gap_limit;/round_gap += 0;/' \
    pass:long-gaps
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
    pass:late-reads
# A writer with the pages of a volume given up is disposed of.
mutate not-stranded "$WRITEBACK" 's/ && !worker->gave_up\)/)/' \
    pass:no-stop pass:no-stop-slow
# The writer's pass is not cut.
mutate pass-not-cut "$WRITEBACK" 's/if \(workers\[index\]\.state != WB_LIVE\)\n\t\t\tends = 1;/if (workers[index].state != WB_LIVE)\n\t\t\tends = 0;/' \
    pass:pass-cut objects:pass-cut
# A volume that was written is looked at for its time all the same.
mutate success-checks-limit "$LIMIT" 's/if \(error == 0 && !limit->gave_up\)/if (error == 0 \&\& !limit->gave_up \&\& limit->told)/' \
    pass:short-recovered
# Another limit does not count the volume's time again.
mutate no-recount "$LIMIT" 's/if \(limit->counted_for != round_limit && /if (limit->counted_for == 0 \&\& /' \
    pass:short-after-long
# The limit given is not the one used.
mutate argument-ignored "$LIMIT" 's/round_limit = limit_ms;/round_limit = limit_ms * 0 + SHUTDOWN_LIMIT_MS;/' \
    pass:short-slow-recovery
# The kernel's pass does not leave the rest to whoever waits for it.
mutate objects-no-pass-ends "$OBJECTS" 's/if \(ends\) \{/if (ends \&\& mount == NULL) {/' \
    objects:pass-cut
# The kernel's pass goes on past a volume given up that cannot be stopped.
mutate objects-no-over "$OBJECTS" 's/if \(over && mount->m_type->stop == NULL\)/if (over \&\& mount == NULL)/' \
    objects:no-stop-slow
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

# A volume is judged between two files although nothing failed since the last look.
mutate judged-without-failure "$LIMIT" 's/if \(!limit->gave_up && pending == 0\)/if (!limit->gave_up \&\& pending == 0 \&\& limit == NULL)/' \
    pass:recovered-kept objects:recovered-kept
# What is left is not counted again before the volume is given up.
mutate give-up-without-count "$LIMIT" 's/advanced = note_progress\(mount, limit\);\n\tif \(advanced &&/advanced = 0;\n\tif (advanced \&\&/' \
    pass:writing-again-kept objects:writing-again-kept
# That a volume wrote on in this preparation is forgotten once looked at.
mutate progress-forgotten "$LIMIT" 's/if \(limit->advanced != round_number\)\n/if (limit->advanced != round_number || (limit->advanced = 0))\n/' \
    pass:writing-again-kept
# The time of a success is not taken out of a failure beside it.
mutate success-not-accounted "$LIMIT" 's/\t(\/\* Success or not[^\n]*\n)\tcounted_until = now;\n/\t$1\tif (error != 0)\n\t\tcounted_until = now;\n/' \
    pass:parallel-success objects:parallel-success
# The time of a volume given up is still counted.
mutate counted-after-give-up "$LIMIT" 's/(\tif \(limit->gave_up\) \{\n)\t\tpending = 0;\n/$1\t\tlimit->failing += pending;\n\t\tpending = 0;\n/' \
    pass:late-reads objects:late-reads
# The disk layer reports no request.
mutate_disk bio-not-reported 's/shutdown_limit_request\(bio->b_submitted, error\);\n/;\n/'
# The disk layer reports only the failed ones.
mutate_disk bio-success-not-reported 's/if \(shutdown_limit_request != NULL\)/if (error != 0 \&\& shutdown_limit_request != NULL)/'

# A sync of the mount out of memory takes the place of a failure nobody was
# told of.
mutate nomem-recorded "$MOUNT" 's/(.*)!passes && /$1passes >= 0 && /s' \
    pass:nomem-keeps-eio objects:nomem-keeps-eio
# So does a barrier of the file system's alone.
mutate nomem-recorded-backend "$MOUNT" 's/!passes && /passes >= 0 && /' \
    pass:nomem-keeps-eio-backend objects:nomem-keeps-eio-backend

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
