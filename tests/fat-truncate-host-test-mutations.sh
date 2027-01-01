#!/bin/sh
# Mutation check of tests/fat-truncate-host-test.c (src/kern/fs/fat.c).
#
#   sh tests/fat-truncate-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of fat.c; the test, built against
# the copy, must FAIL.  Prints `Mn: KILLED` or `Mn: SURVIVED` and a last line
# with the count; exits 1 if any mutation survived, did not apply or did not
# build.  The unmutated source must pass first.  The tree's sources are not
# changed and nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/fat-truncate-mut}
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
	if sh "$ROOT/tests/fat-truncate-host-test.sh" "$WORK/$1" "$WORK/$1/fat.c" >"$WORK/$1/run.log" 2>&1; then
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
if ! sh "$ROOT/tests/fat-truncate-host-test.sh" "$WORK/base" >"$WORK/base/run.log" 2>&1; then
	echo "unmutated test fails"
	cat "$WORK/base/run.log"
	exit 1
fi

CHECK='	if (!last && !valid)
		return EIO;

	file->size = size;'

# M1: a chain that goes on past the last kept cluster is refused.
mutate M1 "$CHECK" '	if (!(last && !valid))
		return EIO;

	file->size = size;'
# M2: the last kept cluster does not become the end of its chain.
mutate M2 'result = fat_raw_set_cluster(file->mount, keep,
					     fat_raw_end_of_chain(fat));' 'result = 0;'
# M3: the tail is not given back.
mutate M3 'result = fat_raw_free_chain(file->mount, tail);' 'result = 0;'
# M4: a length that ends on a cluster boundary keeps one cluster more.
mutate M4 'keep_index = ((uint32_t)size - 1U) / cluster_bytes;' 'keep_index = (uint32_t)size / cluster_bytes;'
# M5: a tail that could not be joined back on does not keep the shorter record.
mutate M5 '		if (rollback == 0) {
			rollback = fat_raw_restore_directory(file, old_first,' '		if (rollback != EROFS) {
			rollback = fat_raw_restore_directory(file, old_first,'
# M6: the tail that could not be freed is not joined back on.
mutate M6 'rollback = fat_raw_set_cluster(file->mount, keep, tail);' 'rollback = 0;'
# M7: the record of a truncate that failed is not put back.
mutate M7 '		/*
		 * Puts the record back over the whole chain.  When the table
		 * could not be put back either, the volume takes no more
		 * writes and the shorter record stays.
		 */
		rollback = fat_raw_restore_directory(file, old_first, old_size,
			old_directory_dirty);' '		rollback = 0;'
# M8: the chain is cut before the shorter record is on the volume.
mutate M8 '	result = fat_raw_flush_file(file);

	/* The kept part of the chain' '	result = last ? 0 : fat_raw_set_cluster(file->mount, keep, fat_raw_end_of_chain(fat));
	if (result == 0)
		result = fat_raw_flush_file(file);

	/* The kept part of the chain'
# M9: a rename whose destination could not be taken back leaves the volume on.
mutate M9 '	 * removing either would free the clusters the other still points at.
	 */
	fat_stop_locked(filesystem, "the new name of a rename could not be taken back", error);' '	 * removing either would free the clusters the other still points at.
	 */'
# M10: so does one whose dot-dot record could not be put back.
mutate M10 '		if (rollback != 0)
			fat_stop_locked(filesystem, "the parent of a directory could not be put back after a rename", rollback);
	} else if (renamed != NULL) {' '		(void)rollback;
	} else if (renamed != NULL) {'
# M11: a target that was put back in memory stops the volume.
mutate M11 'if (error == 0 ||
	    (replacing &&
	     filesystem->sector_cache_dirty &&
	     filesystem->sector_cache_lba == lba))' 'if (error == 0)'
# M12: the clusters an earlier batch freed are not linked again.
mutate M12 'for (restore = 0; restore < index; restore++) {' 'for (restore = 0; restore < 0U; restore++) {'
# M13: a failed change of the tables leaves the first sector it wrote.
mutate M13 '		/* Walks the sectors this batch had captured. */
		for (n = 0; n < used; n++) {' '		for (n = 1; n < used; n++) {'
# M14: a create that could not undo its write stops the volume, and drops the
# record another operation left in the cached sector.
mutate M14 'if (rollback != 0 &&
		    filesystem->sector_cache_dirty &&
		    filesystem->sector_cache_lba == free_lba)' 'if (0)'
# M15: a dot-dot record that was put back only in memory stops the volume.
mutate M15 'if (rollback != 0 &&
	    filesystem->sector_cache_dirty &&
	    filesystem->sector_cache_lba == lba)' 'if (0)'
# M16: a replaced name that could not be put back is taken for one waiting in
# whatever sector is cached.
mutate M16 '	     filesystem->sector_cache_dirty &&
	     filesystem->sector_cache_lba == lba))' '	     filesystem->sector_cache_dirty))'
# M17: a rename over a file leaves the old name on the chain it moves.
mutate M17 'emptying = old_lba == new_lba || (source[11] & 0x10U) == 0;' 'emptying = 0; if (old_lba == new_lba) copy_bytes(emptied, source, 32U);'
# M18: the emptied old name may reach the disk after the replaced record.
mutate M18 'old_offset, emptied);
			if (result == 0)
				result = fat_disk_sync(filesystem);' 'old_offset, emptied);'
# M19: an old name whose file could not be given back is not tried again.
mutate M19 '	if (error != 0)
		error = fat_raw_restore_entry_payload(filesystem, lba, offset, source);' ''
# M20: a replaced record may reach the disk before the bytes of the new file.
mutate M20 '		} else {
			/*
			 * A program that does not sync before it renames still' '		} else if (0) {
			/*
			 * A program that does not sync before it renames still'
# M21: a growth whose record could not be written is not taken back.
mutate M21 '		/* Publishes the longer record while the growth can be taken back. */
		result = fat_raw_flush_file(file);' '		result = 0;'
# M22: the clusters of such a growth stay taken.
mutate M22 '			state->first_cluster = new_first;
			rollback = fat_raw_rollback_growth(
				file, old_first, old_last, old_size,
				old_directory_dirty);' '			(void)new_first;
			rollback = 0;'
# M23: the longer record of such a growth is not put back.
mutate M23 '			new_first = state->first_cluster;
			rollback = fat_raw_restore_directory(
				file, old_first, old_size,
				old_directory_dirty);' '			new_first = state->first_cluster;
			rollback = 0;'
# M24: the clusters are given back before the longer record is taken back.
mutate M24 '			 * freed, so that no record names a free cluster.
			 */' '			 * freed, so that no record names a free cluster.
			 */
			(void)fat_raw_free_chain(fat, old_first == 0 ? state->first_cluster : 0);'
# M25: a volume that stops because a change could not be taken back is not logged.
mutate M25 'fat_stop_locked(filesystem, "a change of the volume'"'"'s own sectors could not be taken back", rollback);' 'filesystem->read_only = 1;'
# M26: new clusters are linked before the bytes of the write are on the disk.
mutate M26 '	error = fat_disk_sync(filesystem);
	if (error != 0) {
		return error;
	}

	fat_engine_invalidate(filesystem);' '	error = 0;
	fat_engine_invalidate(filesystem);'
# M27: what a write leaves of its new clusters keeps the bytes of a former owner.
mutate M27 '	if (input_sectors != sectors) {' '	if (input_sectors == 0U) {'
# M28: the bytes that new clusters took are written again.
mutate M28 '	*filled = fat_raw_run_filled(input, length, count * cluster_bytes);' '	*filled = 0;'
# M29: each run of new clusters that do not follow each other takes the first bytes.
mutate M29 '		skipped = n * cluster_bytes;' '		skipped = 0;'
# M30: a write at the end of a full chain takes one cluster first.
mutate M30 '		   position / cluster_bytes == cursor->index + 1U) {' '		   position / cluster_bytes == UINT32_MAX) {'
# M31: the proof of a chain does not outlive the growth of its file.
mutate M31 '		if (result == 0 && ended) {' '		if (0) {'
# M32: the proof keeps the last cluster the chain had before it grew.
mutate M32 '			last = cursor.cluster;
		}' '		}'
# M33: a growth that ends with a cluster leaves the write in the one before it.
mutate M33 '		if (run_filled < cluster_bytes)
			break;' '		if (run_filled <= cluster_bytes)
			break;'

echo "fat-truncate-host-test-mutations: $((n - survived)) of $n killed"
[ "$survived" -eq 0 ]
