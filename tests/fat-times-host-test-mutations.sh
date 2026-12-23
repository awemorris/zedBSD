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

echo "fat-times-host-test-mutations: $((n - survived)) of $n killed"
[ "$survived" -eq 0 ]
