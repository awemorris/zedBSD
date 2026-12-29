#!/bin/sh
# Mutation check of tests/ufs-sync-stop-host-test.c.
#
#   sh tests/ufs-sync-stop-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/kern/fs/ufs.c or of
# src/kern/vfs/mount.c; the scenarios named for it must FAIL.  Prints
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
survived=0
n=0

# The copies the mutations are made in.
mkdir -p "$COPY/src/kern/fs" "$COPY/src/kern/vfs"
cp "$ROOT/$U" "$COPY/$U"
cp "$ROOT/$V" "$COPY/$V"

# run_test NAME: runs the whole test against the copies; its status is the test's.
run_test() {
	UFS=$COPY/$U MOUNT=$COPY/$V sh "$ROOT/tests/ufs-sync-stop-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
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
	n=$((n + 1))
	if ! perl -0pi -e "$expr" "$COPY/$file" || cmp -s "$ROOT/$file" "$COPY/$file"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		cp "$ROOT/$file" "$COPY/$file"
		return
	fi
	run_test "$id"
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

echo "$((n - survived)) of $n mutations killed"
if [ "$survived" -ne 0 ]; then
	exit 1
fi
