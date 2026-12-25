#!/bin/sh
# Mutation check of the last writes and the giving up of a volume's dirty
# lines, run with scenarios of tests/ufs-bad-sector-host-test.c.
#
#   sh tests/volume-discard-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/block/buf.c or of
# src/kern/fs/ufs.c; the scenarios named for it must FAIL.  Prints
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
	WORK=$(mktemp -d "$ROOT/build/tmp/volume-discard-mut.XXXXXX") || exit 1
fi
echo "work directory: $WORK"
COPY=$WORK/copy
B=src/kern/block/buf.c
U=src/kern/fs/ufs.c
survived=0
n=0

# The copies the mutations are made in.
mkdir -p "$COPY/src/kern/block" "$COPY/src/kern/fs"
cp "$ROOT/$B" "$COPY/$B"
cp "$ROOT/$U" "$COPY/$U"

# run_test NAME SCENARIO...: runs the scenarios against the copies.
run_test() {
	label=$1
	shift
	BUF=$COPY/$B UFS=$COPY/$U sh "$ROOT/tests/ufs-bad-sector-host-test.sh" "$WORK/$label" "$@" >"$WORK/$label.log" 2>&1
}

# mutate ID FILE PERL-EXPRESSION SCENARIO...: applies the expression to the
# copy of FILE, runs the scenarios, and expects each of them to fail.  An
# expression with more than one substitution dies when one of them matches
# nothing.
mutate() {
	id=$1
	file=$2
	expr=$3
	shift 3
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

if ! run_test unmutated close-discards-ranges left-slow left-timeout left-nomem \
    left-pages left-limit left-one-command left-one-command-timeout \
    left-two-commands left-refused left-gone-during left-dead-eio left-fast-bad \
    left-fast-bad-run left-leap left-busy-failing left-pinned left-flush-fails \
    line-discard line-discard-pinned line-discard-edge-start \
    line-discard-edge-end line-discard-edge-pinned line-discard-edge-stale-pin \
    line-discard-edge-gone line-discard-edge-bad-read line-discard-busy \
    line-discard-counts; then
	echo "the unmutated copy does not pass (see $WORK/unmutated.log)"
	exit 1
fi
echo "unmutated: PASS"

# The first failure ends the writes.
mutate stop-at-first $B 's/\Qerror = line_write_left(buffer, start, end, last, !failed);\E/error = line_write_left(buffer, start, end, last, !failed);\n\t\tif (error != 0)\n\t\t\tlast->ended = BUF_LEFT_TIME;/' \
    left-timeout
# A timeout ends the writes.
mutate stop-at-timeout $B 's/\Qif (last->failing >= last->limit)\E/if (error == ETIMEDOUT)\n\t\tlast->ended = BUF_LEFT_TIME;\n\tif (last->failing >= last->limit)/' \
    left-timeout
# The lines that had failed before are never written again.
mutate no-failed-rounds $B 's/\Qround < 4; round++\E/round < 2; round++/' \
    left-pages
# No line is jumped over.
mutate no-leap $B 's/\Qleap = 1;\E/leap = 0;/' \
    left-slow
# The last line jumped over is not tried at the end.
mutate no-last-passed $B 's/\Qif (passed == 0 || last->ended != 0)\E/if (passed == 0 || last->ended != 0 || 1)/' \
    left-leap
# The limit is not looked at.
mutate no-limit $B 's/\Qif (last->failing >= last->limit)\E/if (last->failing >= last->limit && 0)/' \
    left-limit
# The time of a write that works counts too.
mutate success-counted $B 's/\Qlast->written = 1;\E/{ last->written = 1; last->failing += clock_ticks() - began; }/g' \
    left-limit
# A line that was tried is tried again.
mutate tried-ignored $B 's/\Q(flags & BUF_TRIED) != 0 || \E//' \
    left-limit
# A journal's pinned blocks are written.
mutate pinned-written $B 's/(waiting = buffer->b_unjournaled;\n\t)if \(buffer->b_journal_pin == 0\)/${1}if (1)/' \
    left-pinned
# The ordinary blocks beside a pin are left.
mutate unjournaled-left $B 's/\Qwaiting = buffer->b_unjournaled;\E/waiting = 0;/' \
    left-pinned
# A line short of memory is not tried again.
mutate nomem-not-retried $B 's/\Qif (error != ENOMEM || !retry)\E/if (error != ENOMEM || !retry || 1)/' \
    left-nomem
# The whole line is given up, not the disk's own blocks.
mutate discard-all $B 's/\Qown = line_range_bits(buffer, start, end);\E/own = line_range_bits(buffer, start, end) | UINT32_MAX;/' \
    line-discard-edge-start line-discard-edge-end
# What is given up is neither marked nor read again.
mutate no-skipped $B 's/\Qbuffer->b_skipped |= lost;\E/;/ or die "no match\n"; s/\Qwhile (dirty &&\E/while (0 && dirty &&/ or die "no match\n"' \
    line-discard-edge-start
# The blocks read again are still not believed.
mutate skipped-stays $B 's/\Qbuffer->b_skipped &= ~buf_unjournaled_bits(first, run);\E/;/' \
    line-discard-edge-start
# The blocks that could not be read are believed.
mutate unread-believed $B 's/(\t\t\tleft->ended = BUF_LEFT_TIME;)/\t\t\tbuffer->b_skipped &= ~buf_unjournaled_bits(first, run);\n$1/' \
    line-discard-edge-bad-read
# A read that fails does not end the reading.
mutate read-goes-on $B 's/\Qleft->ended = BUF_LEFT_TIME;\E\n\t\t\tbreak;/first += run;\n\t\t\tcontinue;/' \
    line-discard-edge-bad-read
# A pinned line is left.
mutate pinned-not-discarded $B 's/(for \(waiting = 0; waiting < 2; waiting\+\+\) \{.*?dirty_next\(leaf, after, end, )1\)/${1}0)/s' \
    line-discard-pinned
# The pin always goes.
mutate pin-always-goes $B 's/\Qif ((buffer->b_metadata & ~buffer->b_unjournaled) == 0)\E/if (1)/' \
    line-discard-edge-pinned
# The pin never goes.
mutate pin-stays $B 's/\Qif ((buffer->b_metadata & ~buffer->b_unjournaled) == 0)\E/if (0)/' \
    line-discard-edge-stale-pin
# A held line is not waited for.
mutate no-second-round $B 's/\Qwaiting < 2\E/waiting < 1/' \
    line-discard-busy
# A held line is waited for before the others are given up.
mutate wait-first $B 's/\Qif (!taken && !waiting) {\E/if (!taken && !waiting && 0) {/' \
    line-discard-busy
# The walk does not begin at the head of the first line.
mutate no-head $B 's/(buf_discard_dirty\(\n\tstruct disk.*?)head -= head % \(KERN_PAGE_SIZE \/ leaf->d_block_size\);/${1};/s' \
    line-discard-edge-start
# The line's counted failures stay.
mutate failures-stay $B 's/(if \(lost != 0\) \{\n)\t\tbuffer->b_failures\[0\] = 0;\n\t\tbuffer->b_failures\[1\] = 0;\n/$1/' \
    line-discard-edge-start
# The disk's sync positions stay.
mutate sync-position-stays $B 's/\tdisk->d_sync_suspect = 0;\n\tdisk->d_sync_resume = 0;\n//' \
    line-discard-counts
# The disk's failed flushes stay counted.
mutate flush-count-stays $B 's/\Qdisk_failures_forget(disk);\E/;/' \
    line-discard-counts
# The bytes are counted a line at a time.
mutate bytes-by-line $B 's/blocks_in\((content|metadata|journal)\) \* buffer->b_disk->d_block_size/($1 != 0) * buffer->b_size/g' \
    line-discard
# The first block of a failed run goes whatever the time.
mutate first-block-anyway $B 's/\Qif (last->ended != 0)\E(\n\t{5}break;)/if (last->ended != 0 && block != first)$1/' \
    left-one-command
# The cache is flushed after the writes ended for time.
mutate flush-after-limit $B 's/\Qif (last.written && last.ended == 0)\E/if (last.ended != BUF_LEFT_GONE)/' \
    left-limit left-one-command
# The limit is looked at between lines alone.
mutate limit-between-lines $B 's/\Qif (last->ended != 0)\E(\n\t+break;)/if (0)$1/g' \
    left-one-command
# A disk that refuses writes, or is gone, is taken for a bad line.
mutate refused-goes-on $B 's/error == ENXIO \|\|\n\t    error == EROFS \|\|\n\t    //' \
    left-refused left-gone-during
# The first EIO gives the disk up.
mutate eio-is-gone $B 's/\Qif (error == ENXIO ||\E/if (error == EIO || error == ENXIO ||/' \
    left-fast-bad
# The disk is never asked whether it reads.
mutate no-probe $B 's/\Qlast_probe(last);\E/if (0) last_probe(last);/' \
    left-dead-eio
# Eight failures give the disk up without asking.
mutate probe-without-read $B 's/\Qerror = disk_read_direct(last->disk, 0, 1, data);\E/error = EIO;/' \
    left-fast-bad-run
# The lines are read again though the writes ended.
mutate read-after-ended $B 's/\Qleft->ended == 0 &&\E/1 &&/' \
    line-discard-edge-gone
# The lines are read again though writes failed.
mutate read-after-failed $B 's/\Qleft->failed == 0 &&\E/1 &&/' \
    line-discard-edge-gone
# The lines are read again though the flush failed.
mutate read-after-flush $B 's/\Qleft->flush_error == 0)\E/1)/' \
    line-discard-edge-gone
# The time waited for another writer counts for nothing.
mutate wait-free $B 's/\Qlast_failed(last, began, EIO);\E/last_failed(last, clock_ticks() + (began - began), EIO);/' \
    left-busy-failing
# Only a line that had not failed before counts its wait.
mutate wait-only-new $B 's/\Qif (record != 0 && (flags & BUF_ERROR) != 0) {\E/if (record != 0 && (flags & BUF_ERROR) != 0 && !failed) {/' \
    left-busy-failing
# A journal that goes without a commit lets its pinned lines go.
mutate close-unpins $U 's/\Qif (!commit && j3->active && j3->ranges != NULL) {\E/if (0 && !commit && j3->active && j3->ranges != NULL) {/' \
    close-discards-ranges

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
