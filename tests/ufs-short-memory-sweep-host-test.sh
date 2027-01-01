#!/bin/sh
# Builds ufs-short-memory-sweep-host-test.c (from the top of a zedBSD tree) and runs it: every
# operation, on a volume with the batched journal and on one with the tail
# journal.  fsck reads the volume after each place of an operation and what
# the whole run leaves.  VOLUMES (default: "plain tail") names the volumes:
# plain (8 KiB blocks, the batched journal), tail (the tail journal), 4kn
# (4 KiB sectors, 32 KiB blocks), shift7 (plain, on a partition that begins
# 7 sectors into its disk), big (32 KiB blocks), big7 (big, shifted by 7)
# and noj3 (plain, mounted without a journal).
#
#   sh tests/ufs-short-memory-sweep-host-test.sh [WORKDIR]
#
# SWEEP_WAY names one way of failing to run alone (all, one, read, readone,
# evict, evictone, transient, twopoint, squeeze, lock, lines-gone,
# heap-after).
# A long run may be split into processes that run at once: SWEEP_WARMTH (0 to
# 3) names one state of the cache, and SWEEP_PART "i/n" takes of each way
# every n-th place from the i-th on.  The sweep binary WORKDIR/sweep takes
# them.  The counts of the parts add up to those of the whole but for the two
# places of a way and state every part makes: the first, which fails nothing,
# and the one past the last.
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from and UFS (default: src/kern/fs/ufs.c
# of TREE) the file system to test.  mkfs and fsck are built for the host.
# OPS (default: all) names the operations to run; JOBS (default: 4) how many
# run at once.  SWEEP_FILES (default: none) is one or more numbers of files made
# first, so that the inodes the places make lie in other inode blocks and
# groups: each operation then runs once for each number.  With SWEEP_SPREAD=yes
# the runs together must also have had a name's file apart from both
# directories in at least one place, and the two directories from each other.
#
# Every operation on the default volumes takes hours, most of it the deep
# truncation, which is split into DEEP_PARTS (default: 16) runs; a short run
# of two minutes is OPS="create unlink append12k" VOLUMES=plain.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
HERE=$(cd "$(dirname -- "$0")" && pwd)
ROOT=${ROOT:-$(git rev-parse --show-toplevel)}
TREE=${TREE:-$ROOT}
UFS=${UFS:-$TREE/src/kern/fs/ufs.c}
CC=${CC:-clang}
JOBS=${JOBS:-4}
DEEP_PARTS=${DEEP_PARTS:-16}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-short-sweep.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The volumes, fsck, the check script and build_test().  The test watches
# the lines the journal pins.
TEST_FLAGS="${TEST_FLAGS:-} -I$ROOT/tests"
. "$ROOT/tests/ufs-short-memory-volume.sh"
TEST_FLAGS="${TEST_FLAGS:-} -Wl,--wrap=buf_write_pinned"
if ! build_test "$HERE/ufs-short-memory-sweep-host-test.c" "$WORK/sweep" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

# One operation on one volume: the run, then fsck on what it leaves.
cat > "$WORK/one.sh" <<'EOF'
#!/bin/sh
work=$1
volume=$2
files=$3
name=${4%%:*}
run=$name
case $4 in
*:*) export SWEEP_PART=${4#*:}; run=$name-${SWEEP_PART%/*} ;;
esac
[ "$files" -eq 0 ] || run=$files-$run
export SWEEP_FILES=$files
log=$work/$volume-$run.log
dump=$work/dump-$SLOT.img
case $volume in
shift7|noj3) image=$work/plain.img ;;
big|big7) image=$work/4kn.img ;;
*) image=$work/$volume.img ;;
esac
if ! ASAN_OPTIONS=detect_leaks=0 SWEEP_WAY=${SWEEP_WAY-} SWEEP_DUMP=$dump SWEEP_VOLUME=$volume SWEEP_CHECK=$work/check.sh \
    SWEEP_PLACE=$work/place-$SLOT.img timeout ${SWEEP_TIMEOUT:-3600} "$work/sweep" "$name" "$image" >"$log" 2>&1; then
	echo "$volume $run: FAIL ($(grep -m 1 -E '^SWEEP|FAIL|ERROR|runtime error' "$log"))"
	exit 1
fi
if ! "$work/fsck" -n "$dump" >"$work/$volume-$run.fsck" 2>&1; then
	echo "$volume $run: FAIL (fsck, see $work/$volume-$run.fsck)"
	exit 1
fi
grep '^SWEEP' "$log" | sed "s/^SWEEP/$volume/"
EOF

names=${OPS:-$("$WORK/sweep")}
volumes=${VOLUMES:-"plain tail"}

# The truncate of a deep file takes hours in one process: it runs as parts, each a run of its own, unless the caller names one.
if [ -z "${SWEEP_PART:-}" ]; then
	whole=$names
	names=""
	for name in $whole; do
		if [ "$name" != truncate-deep ]; then
			names="$names $name"
			continue
		fi
		part=0
		while [ "$part" -lt "$DEEP_PARTS" ]; do
			names="$names $name:$part/$DEEP_PARTS"
			part=$((part + 1))
		done
	done
fi
vol_count=$(echo $volumes | wc -w)
counts=${SWEEP_FILES:-0}
for volume in $volumes; do
	for files in $counts; do
		for name in $names; do
			echo "$volume $files $name"
		done
	done
done | xargs -n 3 -P "$JOBS" --process-slot-var=SLOT sh "$WORK/one.sh" "$WORK"
status=$?

# A run that stopped partway prints no count, and is not one without violations.
logs=""
for volume in $volumes; do
	logs="$logs $WORK/$volume-*.log"
done
finished=$(cat $logs 2>/dev/null | grep -c '^SWEEP')
asked=$((vol_count * $(echo $counts | wc -w) * $(echo $names | wc -w)))
echo "$finished of $asked runs ran to the end"
spread=$(cat $logs 2>/dev/null | awk '
/^SPREAD/ {
	target += $2
	directories += $3
	if ($4 + 0 > highest) highest = $4 + 0
}
END { printf "%d %d %d", target, directories, highest }')
set -- $spread
echo "$1 places with the file apart from both directories, $2 with the directories apart, highest inode $3"
if [ "${SWEEP_SPREAD:-}" = "yes" ] && { [ "$1" -eq 0 ] || [ "$2" -eq 0 ]; }; then
	echo "ufs-short-memory-sweep-host-test: FAIL (the inodes never lay apart)"
	exit 1
fi
cat $logs 2>/dev/null | awk '
/^SWEEP/ {
	for (i = 2; i <= NF; i++) {
		if ($i ~ /^places/) places += $(i - 1)
		if ($i ~ /^stopped/) stopped += $(i - 1)
		if ($i == "allowed" && $(i + 1) == "past") past += $(i - 1)
		if ($i == "truncated" && $(i - 1) == "allowed") cut += $(i - 2)
		if ($i == "truncated," && $(i - 1) == "partly") partly += $(i - 2)
		if ($i == "again,") again += $(i - 2)
		if ($i == "past," && $(i - 1) == "written") written += $(i - 2)
		if ($i == "took") took += $(i - 3)
		if ($i == "filled,") filled += $(i - 1)
		if ($i == "images") checked += $(i - 1)
		if ($i == "with" && $(i + 1) == "allowed") allowed += $(i - 1)
		if ($i ~ /^fsck-repaired/) repaired += $(i - 1)
		if ($i ~ /^violations/) violations += $(i - 1)
	}
}
END {
	printf "%d places, %d stopped, %d images checked by fsck, %d with what the place may leave, %d fsck-repaired\n",
	    places, stopped, checked, allowed, repaired
	printf "allowed past end: %d (own bytes of a failed write, tail journal, eviction)\n", past
	printf "allowed truncated range %d (zero past the size asked, stopped volume)\n", cut
	printf "partly truncated %d (a shrink that answered failure), %d of them asked again\n", partly, again
	printf "written past %d of them, %d after another file took freed blocks\n", written, took
	printf "volume filled after %d of them (tail journal)\n", filled
	printf "%d violations in the runs that ran to the end\n", violations
}'
if [ "$status" -ne 0 ] || [ "$finished" -ne "$asked" ]; then
	echo "ufs-short-memory-sweep-host-test: FAIL"
	exit 1
fi
echo "ufs-short-memory-sweep-host-test: PASS"
