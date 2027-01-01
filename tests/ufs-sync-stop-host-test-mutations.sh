#!/bin/sh
# Mutation check of tests/ufs-sync-stop-host-test.c.
#
#   sh tests/ufs-sync-stop-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/fs/ufs.c, of
# src/kern/vfs/mount.c or of src/kern/block/buf.c; the scenarios named for it must FAIL.  Prints
# `NAME: KILLED` or `NAME: SURVIVED` and a last line with the count; exits 1
# if any mutation survived or did not apply.  The unmutated copy must PASS
# first.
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
	WORK=$(mktemp -d "$ROOT/build/tmp/ufs-sync-stop-mut.XXXXXX") || exit 1
fi
echo "work directory: $WORK"
COPY=$WORK/copy
U=src/kern/fs/ufs.c
V=src/kern/vfs/mount.c
B=src/kern/block/buf.c
survived=0
n=0

# The copies the mutations are made in.
mkdir -p "$COPY/src/kern/fs" "$COPY/src/kern/vfs" "$COPY/src/kern/block"
cp "$ROOT/$U" "$COPY/$U"
cp "$ROOT/$V" "$COPY/$V"
cp "$ROOT/$B" "$COPY/$B"

# run_test NAME [SCENARIOS]: runs the test against the copies; its status is the test's.
run_test() {
	name=$1
	shift
	SCENARIOS="$*" UFS=$COPY/$U MOUNT=$COPY/$V BUF=$COPY/$B sh "$ROOT/tests/ufs-sync-stop-host-test.sh" "$WORK/$name" >"$WORK/$name.log" 2>&1
}

# mutate ID FILE PERL-EXPRESSION SCENARIO...: applies the expression to the
# copy of FILE, runs the test, and expects each SCENARIO to fail.  An
# expression with more than one substitution dies when one of them matches
# nothing.
mutate() {
	id=$1
	file=$2
	expr=$3
	shift 3
	if [ -n "${MUTATIONS:-}" ]; then
		case " $MUTATIONS " in
		*" $id "*) ;;
		*) return ;;
		esac
	fi
	n=$((n + 1))
	if ! perl -0pi -e "$expr" "$COPY/$file" || cmp -s "$ROOT/$file" "$COPY/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		cp "$ROOT/$file" "$COPY/$file"
		return
	fi
	run_test "$id" "$@"
	missed=""
	for name in "$@"; do
		grep -q "^$name: FAIL" "$WORK/$id.log" || missed="$missed $name"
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
	cp "$ROOT/$file" "$COPY/$file"
}

if ! run_test unmutated; then
	echo "the unmutated copy does not pass (see $WORK/unmutated.log)"
	exit 1
fi
echo "unmutated: PASS"

# The stop is not recorded against the mount.
mutate no-record $U 's/\tif \(io_error_record != NULL\)\n\t\tio_error_record\(&mountp->m_write_error, EIO\);\n//' \
    commit-hook tail truncate-flusher
# The stop is recorded only after it has been logged.
mutate record-after-log $U 's/\tif \(io_error_record != NULL\)\n\t\tio_error_record\(&mountp->m_write_error, EIO\);\n\n// or die "no match\n"; s/(\t\t  reason,\n\t\t  error\);\n)\}/$1\tif (io_error_record != NULL)\n\t\tio_error_record(&mountp->m_write_error, EIO);\n}/ or die "no match\n"' \
    in-log
# A disk that refuses writes does not stop the volume.
mutate no-stop-on-erofs $U 's/if \(\(error == EROFS \|\| written == EROFS\) && !stopped\)/if ((error == -1 || written == -1) \&\& !stopped)/' \
    refused refused-umount refused-plain refused-through refused-hook
# A volume that had stopped is stopped again by the refusal it meets.
mutate stop-after-stopped $U 's/if \(\(error == EROFS \|\| written == EROFS\) && !stopped\)/if (error == EROFS || written == EROFS)/' \
    readonly-log
# The line about the writes is left out for a medium that is gone.
mutate skip-line-when-gone $U 's/(\tif \(!was_writable\)\n\t\treturn;\n\n)(\t\/\* A begin waiting for lines sees the stop at once\. \*\/\n)/$1\tif (mountp->m_disk != NULL \&\& disk_media_status(mountp->m_disk) != 0)\n\t\treturn;\n\n$2/' \
    stop-gone
# The line about the writes is never logged.
mutate never-said $U 's/(\tif \(!was_writable\)\n\t\treturn;\n\n)(\t\/\* A begin waiting for lines sees the stop at once\. \*\/\n)/$1\tif (error != -1)\n\t\treturn;\n\n$2/' \
    stop-said stop-gone
# A read-only mount is said to have stopped.
mutate no-readonly-line $U 's/if \(\(mountp->m_flags & MOUNT_READ_ONLY\) != 0\) \{\n(\t\t\t\tkern_logf\("ufs: %s: a sync of the read-only)/if ((mountp->m_flags \& MOUNT_READ_ONLY) != 0 \&\& error < 0) {\n$1/' \
    readonly-log
# Only a volume with the batched journal is let go after its stop.
mutate keep-j3-active $U 's/if \(error != 0 && stopped\) \{/if (error != 0 && stopped && ms->j3.active) {/' \
    refused-plain refused-through tail readonly
# A stop during the sync is taken for one before it.
mutate stopped-at-end $U 's/if \(error != 0 && stopped\) \{/if (error != 0 && !writable) {/' \
    commit-worker
# A sync during which the volume stopped, and that met no error, succeeds.
mutate silent-midway $U 's/(\} else if \(error == 0 && !stopped && !writable)\)/$1 \&\& 0)/' \
    commit-race
# A poisoned journal of a stopped volume is checked again.
mutate ignore-poisoned $U 's/if \(!ms->journal.poisoned \|\| writable\)\n\t\t/if (1 || writable)\n\t\t/' \
    tail
# A file's sync without the batched journal takes a stopped volume as durable.
mutate no-fsync-check $U 's/if \(!writable && \(mountp->m_flags & MOUNT_READ_ONLY\) == 0\)/if (!writable && 0)/' \
    fsync-race
# A file's sync on a read-only mount fails.
mutate fsync-ignores-ro $U 's/if \(!writable && \(mountp->m_flags & MOUNT_READ_ONLY\) == 0\)/if (!writable)/' \
    readonly
# A truncate that could not record the new size succeeds for a refused write.
mutate truncate-by-errno $U 's/if \(error != 0 && !run\.settled\)/if (error != 0 \&\& !run.settled \&\& error != EROFS)/' \
    truncate-through
# A size that was not recorded stays in the cache's line, to be written later.
mutate truncate-no-restore $U 's/(\t\t \*\/\n)\t\t\(void\)persist_inode\(inode\);\n(\t\treturn error;\n\t\}\n\t\*settled = 1;\n)/$1$2/' \
    truncate-through truncate-tail
# A failure met while the sync wrote, and told to another sync, is forgotten.
mutate no-before-compare $V 's/if \(error == 0 && snapshot.sequence != before.sequence\)/if (error == 0 \&\& snapshot.sequence != before.sequence \&\& 0)/' \
    two-syncs
# A refusal while the unmount closes the journal does not stop the volume.
mutate no-unmount-close-stop $U 's/(\t\t\t\/\* A disk that refuses writes stops the volume, so that the next unmount ends. \*\/\n\t\t\tif \(error == )EROFS/$1 -1/' \
    readonly-later writes-refused
# A refusal of the clean mark does not stop the volume.
mutate no-unmount-clean-stop $U 's/(\t\/\* A disk that refuses writes stops the volume, so that the next unmount ends. \*\/\n\tif \(error == )EROFS(\) \{\n\t\tstop_writing)/$1 -1$2/' \
    readonly-later-plain writes-refused-plain writes-refused-through
# The page cache is told a discarded journal before it is told that the volume takes no write.
mutate map-discard-first $U 's/(\t\/\*\n\t \* A volume that takes no write refuses.*?return EROFS;\n\n)(\t\/\* A volume whose journal was discarded after a stop maps nothing.*?return EIO;\n\n)/$2$1/s' \
    discarded
# Only a write-back, not an allocation, is refused as a write.
mutate map-allocate-not-a-write $U 's/\(how == INODE_DATA_ALLOCATE \|\|\n\t     how == INODE_DATA_ALLOCATE_WRITEBACK \|\|\n\t     how == INODE_DATA_WRITEBACK\)\)\n\t\treturn EROFS;/(how == INODE_DATA_WRITEBACK))\n\t\treturn EROFS;/' \
    discarded
# A volume that takes no write refuses a read of its maps as well.
mutate map-read-refused $U 's/if \(!ms->writable &&\n\t    \(how == INODE_DATA_ALLOCATE \|\|\n\t     how == INODE_DATA_ALLOCATE_WRITEBACK \|\|\n\t     how == INODE_DATA_WRITEBACK\)\)/if (!ms->writable)/' \
    discarded

# Commits short of memory stop the volume after 120 seconds again.
mutate short-stop-120s $U 's/(\t\/\* Says now and then that the commits still wait\. \*\/\n)/$1\tif (now + 1U - j3->short_since >= kern_ms_to_ticks(120000U))\n\t\tstop_writing(mountp, reason, error);\n/' \
    short-long short-payload short-seal short-home
# Commits short of memory never log periodic wait lines.
mutate short-no-log $U 's/if \(now - j3->short_logged >= kern_ms_to_ticks\(J3_SHORT_LOG_MS\)\)/if (0 \&\& now - j3->short_logged >= kern_ms_to_ticks(J3_SHORT_LOG_MS))/' \
    short-long short-payload short-seal short-home
# A failure other than ENOMEM does not stop the volume either.
mutate short-no-stop-other $U 's/if \(error != ENOMEM\) \{\n\t\tstop_writing\(mountp, reason, error\);/if (error != ENOMEM \&\& error != EIO) {\n\t\tstop_writing(mountp, reason, error);/' \
    short-then-eio
# An ordinary begin ignores the 2-second memory-shortage bound.
mutate short-no-2s-bound $U 's/if \(clock_ticks\(\) - origin >= kern_ms_to_ticks\(bound\)\)\n\t\treturn ENOMEM;/if (0 \&\& clock_ticks() - origin >= kern_ms_to_ticks(bound))\n\t\treturn ENOMEM;/' \
    short-retry-gap short-writeback short-truncate
# Retry gap stays flat instead of backing off.
mutate short-no-backoff $U 's/\t\t\tretry_ms \*= 2U;/\t\t\tretry_ms = J3_ROOM_RETRY_MS;/' \
    short-retry-gap
# A page write-back allocation waits like an ordinary begin.
mutate short-no-writeback-noshort $U 's/if \(\(flags & J3_BEGIN_NOSHORT\) != 0\)\n\t\treturn ENOMEM;/if (0 \&\& (flags \& J3_BEGIN_NOSHORT) != 0)\n\t\treturn ENOMEM;/' \
    short-writeback short-queue
# A killed thread keeps waiting through a shortage.
mutate short-no-kill-exit $U 's/if \(signal_fatal_pending\(curthread\) != SIGNAL_FATAL_NONE\)\n\t\treturn ENOMEM;/if (0 \&\& signal_fatal_pending(curthread) != SIGNAL_FATAL_NONE)\n\t\treturn ENOMEM;/' \
    short-truncate-kill
# The steps of one truncate do not share its ten-second budget.
mutate short-no-truncate-total $U 's/\t\top->shortage_left -= slept;/\t\t(void)slept;/' \
    short-truncate-total
# An unlink waiting on the reclaim worker ignores the ten-second bound.
mutate short-no-backpressure-bound $U 's/if \(clock_ticks\(\) - origin >= kern_ms_to_ticks\(J3_RECLAIM_SHORT_MS\)\)\n\t\treturn ENOMEM;/if (0 \&\& clock_ticks() - origin >= kern_ms_to_ticks(J3_RECLAIM_SHORT_MS))\n\t\treturn ENOMEM;/' \
    short-backpressure short-unmount

# Unwritten-block checks disabled.
mutate unwritten-no-map $U 's/mutex_lock\(&j3->lock\);\n\tmap = j3_ordered_unwritten_map\(j3, sector, sectors\);\n\tmutex_unlock\(&j3->lock\);/mutex_lock(\&j3->lock);\n\tmap = 0; (void)sector; (void)sectors;\n\tmutex_unlock(\&j3->lock);/' \
    unwritten-read unwritten-write unwritten-truncate unwritten-reload unwritten-seal-fail unwritten-readahead
mutate unwritten-no-find $U 's/\tufs_ordered_unwritten_stretch\(j3->ordered, j3->ordered_count, sector, sectors, skip, length\);\n\tufs_ordered_unwritten_stretch\(j3->closed_ordered, j3->closed_ordered_count, sector, sectors, skip, length\);/\t(void)sector; (void)skip; (void)length;/' \
    unwritten-read
mutate unwritten-always-lock $U 's/if \(!__atomic_load_n\(&j3->ordered_pages, __ATOMIC_ACQUIRE\)\)\n\t\treturn 0;/if (0 \&\& !__atomic_load_n(\&j3->ordered_pages, __ATOMIC_ACQUIRE))\n\t\treturn 0;/' \
    unwritten-fast

# Unmount ordering, last-commit discard, and undo checks.
mutate close-old-order $U 's/if \(!stopped\) \{\n(\t\t\t\terror = j3_record_applied)/if (!stopped \&\& 0) {\n$1/ or die "no match\n"; s/if \(record && error != 0\)\n\t\tstop_writing\(mountp, "the journal could not be recorded as applied", error\);/;/ or die "no match\n"' \
    short-close-replay
mutate close-no-stop $U 's/if \(record && error != 0\)\n\t\tstop_writing\(mountp, "the journal could not be recorded as applied", error\);/;/' \
    short-close-replay
mutate close-skips-late $U 's/j3->sequence == sequence &&\n\t    !j3_commit_pending\(j3\)\)\n/(j3->sequence == sequence || 1))\n/' \
    short-close-replay
mutate close-nomem-writes $U 's/stop_writing\(mountp, "the journal.s last commit failed", error\);/;/ or die "no match\n"; s/if \(record && error != 0\)\n\t\tstop_writing\(mountp, "the journal could not be recorded as applied", error\);/;/ or die "no match\n"' \
    unwritten-close-nomem
mutate close-waits-worker $U 's/(\t\terror = j3_reclaim_shortage\(j3, start\);\n\t\tif \(error != 0\)\n\t\t\tbreak;\n\t\tj3_gate_sleep\(j3, &j3->reclaim_idle, 0\);\n\t\}\n\n\tmutex_unlock\(&j3->lock\);\n\n\t\/\* Reports why the queue did not empty)/\t\t(void)start;\n\t\tj3_gate_sleep(j3, &j3->reclaim_idle, 0);\n\t}\n\n\tmutex_unlock(&j3->lock);\n\n\t\/* Reports why the queue did not empty/' \
    short-unmount
mutate close-no-discard $U 's/\t\t\tif \(j3_discard\(mountp, ms\) != 0\) \{\n\t\t\t\tbuf_reserve_leave\(&use\);\n\t\t\t\treturn error;\n\t\t\t\}\n/\t\t\tj3->read_poisoned = 1;\n/' \
    close-fail-remount close-fail-busy
mutate close-busy-down $U 's/if \(j3_discard\(mountp, ms\) != 0\) \{\n\t\t\t\tbuf_reserve_leave\(&use\);\n\t\t\t\treturn error;\n\t\t\t\}/(void)j3_discard(mountp, ms);/' \
    close-fail-busy
mutate record-no-stop $U 's/\t\t\tj3_commit_failed\(mountp, j3, "the journal could not be recorded as applied", error\);/\t\t\t;/' \
    record-applied-eio
# A busy disk stops an unmount's volume at once.
mutate record-busy-stops $U 's/\t\t\tj3_commit_failed\(mountp, j3, ("the journal could not be recorded as applied"), error\);/\t\t\tstop_writing(mountp, $1, error);/' \
    busy-unmount
# A home that a busy disk refused stops the volume.
mutate busy-home-stops $U 's/redo = j3_error_passes\(home_error\);/redo = home_error == ENOMEM;/' \
    busy-stages
# A busy disk, and one that is late, stop the volume at the first try.
mutate busy-stops $U 's/(\tpasses = )j3_error_passes\(error\);(\n\tif \(!passes\) \{\n\t\tstop_writing)/$1error == ENOMEM;$2/' \
    busy-stages busy-gives-up busy-recovers busy-begin busy-begin-stop busy-unmount
mutate late-stops $U 's/\tif \(error == ETIMEDOUT\)\n\t\treturn 1;\n//' \
    busy-stages busy-gives-up
# The tries have no end.
mutate busy-for-ever $U 's/\t\tif \(last\) \{\n\t\t\tstop_writing\(mountp, reason, error\);/\t\tif (last) {\n\t\t\t;/' \
    busy-gives-up
# A commit that goes through leaves the count as it was.
mutate busy-count-kept $U 's/\t\tj3->busy_failures = 0;\n(\t\tkern_logf)/$1/' \
    busy-recovers
# A begin gives up with the first commit a busy disk refused.
mutate busy-begin-ends $U 's/\t\tpasses = j3_error_passes\(error\);/\t\tpasses = error == ENOMEM;/' \
    busy-begin busy-begin-stop
mutate hook-fail-commits $U 's/(error = buf_flusher_hook\(j3_hook, ms, 1\);\n\tif \(error != 0\) \{\n\t\t\(void\)j3_close\(mountp, ms, )0\)/${1}1)/' \
    open-hook-fail
mutate append-size-kept $U 's/\tinode->i_size = old_size;\n(\n\t\/\* Zeroes)/$1/' \
    short-append-read
mutate append-tail-kept $U 's/if \(grows && scratch != NULL && j3_writable\(ms\)\) \{/if (grows \&\& 0 \&\& scratch != NULL \&\& j3_writable(ms)) {/' \
    short-append-read
mutate allocate-size-kept $U 's/\t\tinode->i_size = before;\n(\t\tif \(published\))/$1/' \
    short-allocate-size
mutate rename-undo-ignored $U 's/if \(restored != 0\)\n\t\t\tstop_writing\(old_directory->i_mount, "a failed rename could not be undone", restored\);/(void)restored;/' \
    rename-undo

# The pointers of a journalled volume are waited for in the cache.
mutate map-waits $U 's/\tpast_cache = state\(mountp\)->j3\.active;/\tpast_cache = 0;/' \
    short-map
# A volume with no way past the cache does not wait either.
mutate map-plain-no-wait $U 's/\tpast_cache = state\(mountp\)->j3\.active;/\tpast_cache = 1;/ or die "no match\n"; s/if \(error == ENOMEM && past_cache\)/if (error == ENOMEM \&\& state(mountp)->j3.active)/ or die "no match\n"' \
    short-map-plain
# The mark is not left again.
mutate map-mark-kept $U 's/\tif \(past_cache\)\n\t\tbuf_reserve_leave\(&use\);/\t;/' \
    short-map-loop
# The mark holds for every disk, also for the one under a disk made of a file.
mutate no-wait-any-disk $B 's/thread->buf_reserve_use->no_wait == disk/thread->buf_reserve_use->no_wait != NULL/' \
    short-map-loop

# The mark names the partition, not the disk whose lines the cache holds.
mutate no-wait-partition $B 's/\t\tuse->no_wait = leaf;/\t\tuse->no_wait = disk;/' \
    short-map-partition
# A thread that does not wait looks for a line for ever.
mutate no-wait-looks-on $B 's/\t\t\*relief = BUF_NEEDED_RELIEF_TRIES;\n/\t\t(void)relief;\n/' \
    short-map
# The reserve of the operation before is not gone on with.
mutate no-wait-no-reserve $B 's/\t\tuse->reserve = use->outer->reserve;\n/\t\t;\n/' \
    map-reserve
# The lines taken without waiting are not counted for the operation.
mutate no-wait-not-counted $B 's/\t\tuse->outer->taken \+= use->taken;/\t\t;/' \
    map-reserve
# A pointer block that cannot be read is a hole.
mutate map-error-hole $U 's/(\tif \(past_cache\)\n\t\tbuf_reserve_leave\(&use\);\n)/$1\tif (error == EIO) {\n\t\t*result = 0;\n\t\treturn 0;\n\t}\n/' \
    map-read-error

echo "$((n - survived)) of $n mutations killed"
if [ "$survived" -ne 0 ]; then
	exit 1
fi
