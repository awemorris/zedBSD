#!/bin/sh
# Mutation check of tests/shutdown-lost-media-host-test.c.
#
#   sh tests/shutdown-lost-media-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of the kernel sources; the
# scenarios named for it must FAIL.  Prints `NAME: KILLED` or
# `NAME: SURVIVED` and a last line with the count; exits 1 if any mutation
# survived or did not apply.  The unmutated copy must PASS first.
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
	WORK=$(mktemp -d "$ROOT/build/tmp/shutdown-lost-media-mut.XXXXXX") || exit 1
fi
TREE=$WORK/tree
MOUNT=src/kern/vfs/mount.c
WRITEBACK=src/kern/block/writeback.c
survived=0
n=0

# The copy the mutations are made in.
mkdir -p "$TREE/src/kern/vfs" "$TREE/src/kern/block"
cp -R "$ROOT/include" "$TREE/include"
cp "$ROOT/src/kern/shutdown.c" "$TREE/src/kern/shutdown.c"
cp "$ROOT/src/kern/vfs/shutdown-limit.c" "$TREE/src/kern/vfs/shutdown-limit.c"
cp "$ROOT/$MOUNT" "$TREE/$MOUNT"
cp "$ROOT/$WRITEBACK" "$TREE/$WRITEBACK"
cp "$ROOT/src/kern/block/io.c" "$TREE/src/kern/block/io.c"
cp "$ROOT/src/kern/block/disk.c" "$TREE/src/kern/block/disk.c"

# run_test NAME: runs the whole test against the copy; its status is the test's.
run_test() {
	TREE=$TREE sh "$ROOT/tests/shutdown-lost-media-host-test.sh" "$WORK/$1" >"$WORK/$1.log" 2>&1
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
	cp "$ROOT/$file" "$TREE/$file"
}

run_test base || {
	echo "unmutated sources fail"
	cat "$WORK/base.log"
	exit 1
}

# The last sync forgives every failure, not only that of a lost medium.
mutate any-medium "$MOUNT" 's/if \(media_error != 0\) \{\n\t\t\t\tkern_logf/if (media_error != -1) {\n\t\t\t\tkern_logf/' failing lost-and-failing
# sync(2) forgives a lost medium too.
mutate sync-forgives "$MOUNT" 's/error = mount_sync_every\(0\);/error = mount_sync_every(1);/' lost
# The medium is looked at before the sync, not after it.
mutate status-before-sync "$MOUNT" 's/\t\t\tmedia_error = disk_media_status\(snapshot\[index\]->m_disk\);\n//; s/\t\terror = mount_sync\(snapshot\[index\]\);\n/\t\tmedia_error = 0;\n\t\tif (snapshot[index]->m_disk != NULL)\n\t\t\tmedia_error = disk_media_status(snapshot[index]->m_disk);\n\t\terror = mount_sync(snapshot[index]);\n/' lost-in-sync
# A volume that answers success for a lost medium is not named.
mutate silent-loss "$MOUNT" 's/if \(final && snapshot\[index\]->m_disk != NULL\)/if (final \&\& error != 0 \&\& snapshot[index]->m_disk != NULL)/' lost-silent
# The writer's drain forgives nothing.
mutate drain-strict "$WRITEBACK" 's/(media_error = disk_media_status\(policies\[index\]\.mount->m_disk\);\n\t\t\tif \(media_error )!= 0\)/${1}== -1)/' lost-writeback
# The writer's drain forgives a volume that is there.
mutate drain-forgives "$WRITEBACK" 's/(media_error = disk_media_status\(policies\[index\]\.mount->m_disk\);\n\t\t\tif \(media_error )!= 0\)/${1}!= -1)/' failing-drain
# No worker is kept for the pages of a lost medium.
mutate never-stranded "$WRITEBACK" 's/stranded = worker_stranded\(&workers\[index\]\);/stranded = worker_stranded(\&workers[index]) * 0;/' lost-writeback
# A worker is kept for dirty pages whether its medium is there or not.
mutate stranded-any-medium "$WRITEBACK" 's/if \(media_error == 0 && !worker->gave_up\)\n\t\treturn 0;/if (media_error == -1 && !worker->gave_up)\n\t\treturn 0;/' kept-dirty
# Every worker is kept.
mutate always-stranded "$WRITEBACK" 's/stranded = worker_stranded\(&workers\[index\]\);/stranded = worker_stranded(\&workers[index]) * 0 + 1;/' disposed disposed-lost

echo "$n mutations, $survived survived"
[ "$survived" -eq 0 ]
