#!/bin/sh
# Mutation check of tests/fat-times-host-test.c (src/kern/fs/fat.c).
#
#   sh tests/fat-times-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of fat.c; the test, built against
# the copy, must FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did not
# build.  The unmutated source must pass first.  The tree's sources are not
# changed and nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/fat-times-mut}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

FAT=$ROOT/src/kern/fs/fat.c

# apply OUT OLD NEW: writes a copy of fat.c with the only OLD replaced by NEW.
apply() {
	SRC=$FAT OUT=$1 OLD=$2 NEW=$3 /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if s.count(os.environ["OLD"]) != 1:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"]))
'
}

# mutate ID OLD NEW: mutates fat.c and runs the test.
mutate() {
	n=$((n + 1))
	mkdir -p "$WORK/$1"
	if ! apply "$WORK/$1/fat.c" "$2" "$3"; then
		echo "$1: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if sh "$ROOT/tests/fat-times-host-test.sh" "$WORK/$1" "$WORK/$1/fat.c" >"$WORK/$1/run.log" 2>&1; then
		echo "$1: SURVIVED"
		survived=$((survived + 1))
	elif grep -q '^FAIL ' "$WORK/$1/run.log"; then
		echo "$1: KILLED"
	else
		echo "$1: DID NOT BUILD OR RUN"
		survived=$((survived + 1))
	fi
}

# The unmutated source passes.
mkdir -p "$WORK/base"
if ! sh "$ROOT/tests/fat-times-host-test.sh" "$WORK/base" >"$WORK/base/run.log" 2>&1; then
	echo "unmutated test fails"
	cat "$WORK/base/run.log"
	exit 1
fi

DUE='	/* A volume that no longer takes writes owes nothing to them. */'

# M1: no record ever owes a time.
mutate M1 "$DUE" '	return 0;'
# M2: every record always owes one.
mutate M2 "$DUE" '	return 1;'
# M3: an open file's record is stamped with the present.
mutate M3 'fat_raw_store_times(record, state->owner->i_atime.tv_sec, state->owner->i_mtime.tv_sec);' 'fat_raw_stamp_record(record, 0);'
# M4: a retried close stamps the present.
mutate M4 'fat_raw_store_times(record, state->pending_atime, state->pending_mtime);' 'fat_raw_stamp_record(record, 0);'
# M5: a sync does not look at what the record owes.
mutate M5 'if (!file->directory_dirty && !due)' 'if (!file->directory_dirty && due >= 0)'
# M6: a truncate to the same length marks nothing.
mutate M6 '		/* The length stays, but the truncate still marks the time. */
		state->directory_dirty = 1;
' ''
# M7: a moved name is stamped as a new one.
mutate M7 'fat_engine_get32(source + 28),
					      source,' 'fat_engine_get32(source + 28),
					      NULL,'
# M8: a replaced name keeps the old target times.
mutate M8 'fat_raw_copy_times(write_sector + new_offset, source);' ';'
# M9: a failed replacement does not put the target times back.
mutate M9 'fat_raw_copy_times(restored, raw);' ';'
# M10: the change time is the creation time.
mutate M10 '	if (modified > created)
		inode->i_ctime.tv_sec = modified;
' ''
# M11: the modification time is not rounded.
mutate M11 'status->st_mtime -= status->st_mtime % 2;' ';'
# M12: the access time is not rounded.
mutate M12 'status->st_atime -= status->st_atime % 86400;' ';'
# M13: the change time is not rounded.
mutate M13 'status->st_ctime -= status->st_ctime % 2;' ';'
# M14: a directory's times are rounded too.
mutate M14 'if (inode->i_type == INODE_REG) {
		status->st_atime' 'if (1) {
		status->st_atime'
# M15: a volume that takes no writes owes them anyway.
mutate M15 "$DUE"'
	if (file->mount->read_only)' "$DUE"'
	if (0)'
# M16: setting the times leaves the inode's modification time behind.
mutate M16 'inode->i_mtime.tv_sec = status->st_mtim.tv_sec;
		inode->i_mtime.tv_nsec = status->st_mtim.tv_nsec;' ';'
# M17: a write-out does not remember the time it stored.
mutate M17 'fat_inode(state->owner)->fi_stored_mtime = stored_mtime;' '(void)stored_mtime;'

# A volume that stopped taking writes, and records a failed close left.

# M18: the cached sector of a stopped volume is not dropped.
mutate M18 'if (filesystem->read_only) {
		fat_engine_invalidate(filesystem);' 'if (0) {
		fat_engine_invalidate(filesystem);'
# M19: a pending record that is dropped is not counted as lost.
mutate M19 '			fat_file_slot_release(slot);
			lost = 1;' '			fat_file_slot_release(slot);'
# M20: nor is the record of an open file.
mutate M20 '			if (slot->owner != NULL && (slot->owner->i_flags & INODE_DEAD) == 0)
				lost = 1;' '			;'
# M21: nor is the cached sector.
mutate M21 'filesystem->lost_count++;' ';'
# M22: nor is a chain that waited to be freed.
mutate M22 'sizeof(mount_state->pending_orphans));
		lost = 1;' 'sizeof(mount_state->pending_orphans));'
# M23: a loss is reported again and again.
mutate M23 '	*seen = mount_state->lost_count;' '	;'
# M24: a record that owes nothing of its own leaves the pending one.
mutate M24 'if (!state->directory_dirty && !due && older == NULL)' 'if (!state->directory_dirty && !due)'
# M25: a newer record that was written leaves the pending one.
mutate M25 '		fat_file_slot_release(older);

		spin_unlock_irqrestore(&fat_pool_lock, irq);' '		spin_unlock_irqrestore(&fat_pool_lock, irq);'
# M26: an open file does not start from the losses before it.
mutate M26 '	slot->lost_seen = mount_state->lost_count;
' ''
# M27: a new open does not let the volume give up first.
mutate M27 'mount_state = fat_mount_state(file->f_inode->i_mount);
	fat_give_up(mount_state);' 'mount_state = fat_mount_state(file->f_inode->i_mount);'
# M28: an fsync does not report the loss.
mutate M28 'error = fat_report_loss(mount_state, &state->lost_seen);
	} else if (file->f_inode != NULL &&' 'error = 0;
	} else if (file->f_inode != NULL &&'
# M29: a close does not report the loss.
mutate M29 'error = fat_report_loss(mount_state, &state->lost_seen);
		} else if (writable &&' 'error = 0;
		} else if (writable &&'
# M30: a second pending record leaves the first.
mutate M30 '			if (older != NULL)
				fat_file_slot_release(older);

			state->pending_close = 1;' '			(void)older;
			state->pending_close = 1;'
# M31: an inode read again does not show what a failed close owes.
mutate M31 'pending = fat_pending_close(state, lba, offset, NULL);' ';'
# M32: a sync does not report the loss.
mutate M32 'error = fat_report_loss(state, &state->lost_synced);' 'error = 0;'
# M33: a sync does not let the volume give up first.
mutate M33 '	/* A stopped volume has nothing left to write. */
	fat_give_up(state);
' ''
# M34: a volume that stopped gives up what every mount owes.
mutate M34 'if (!slot->used || slot->mount != mount_state)
			continue;' 'if (!slot->used)
			continue;'
# M35: a record owed by a failed close is taken for any record of its sector.
mutate M35 '		    slot->directory_lba != lba ||
		    slot->directory_offset != offset)' '		    slot->directory_lba != lba ||
		    (0 && slot->directory_offset != offset))'
# M36: an inode read again does not take the chain a failed close owes.
mutate M36 '		info->fi_first_cluster = pending->first_cluster;
' ''
# M37: an fsync of a stopped volume does not let it give up first.
mutate M37 '	} else if (mount_state->read_only) {
		/* Nothing is written; what was lost is told once. */
		fat_give_up(mount_state);' '	} else if (mount_state->read_only) {'
# M38: a close on a stopped volume does not let it give up first.
mutate M38 '			/* Nothing is written; what was lost is told once. */
			fat_give_up(mount_state);' '			'

# A sync that the disk fails.

COUNTED='		if (!state->sync_lost) {
			state->sync_lost = 1;'

# M39: a stopped volume reports every sync that fails.
mutate M39 '	if (error != 0 && state->read_only) {
		fat_give_up(state);' '	if (0) {
		fat_give_up(state);'
# M40: a volume that still takes writes reports none.
mutate M40 '	if (error != 0 && state->read_only) {
		fat_give_up(state);' '	if (error != 0) {
		fat_give_up(state);'
# M41: a disk that refuses writes does not stop the volume.
mutate M41 'if (error == EROFS && !state->read_only) {' 'if (0) {'
# M42: any error stops it.
mutate M42 'if (error == EROFS && !state->read_only) {' 'if (error != 0 && !state->read_only) {'
# M43: each failure is a new loss.
mutate M43 "$COUNTED" '		if (1) {'
# M44: the failure is no loss.
mutate M44 "$COUNTED" '		if (0) {'
# M45: a volume that stops within a sync goes on owing.
mutate M45 '	if (error != 0 && state->read_only) {
		fat_give_up(state);' '	if (error != 0 && state->read_only) {'
# M46: a volume that is stopped already is said to stop again.
mutate M46 'if (error == EROFS && !state->read_only) {' 'if (error == EROFS) {'
# M47: a volume mounted read-only counts a failed sync as a loss.
mutate M47 'state->sync_lost = state->read_only;' ';'
# M48: the fsync of a directory does not report an earlier loss.
mutate M48 'if (state->lost_count != 0)
		error = EIO;' ';'
# M49: it fails on every stopped volume.
mutate M49 'if (state->lost_count != 0)
		error = EIO;' 'if (state->read_only)
		error = EIO;'

echo "fat-times-host-test-mutations: $((n - survived)) of $n killed"
[ "$survived" -eq 0 ]
