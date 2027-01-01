#!/bin/sh
# Builds ufs-short-memory-random-host-test.c (from the top of a zedBSD tree) and runs it: the fixed
# seeds on volumes with the batched journal, while memory runs short and
# while the medium errs.  The memory runs take four shapes of volume: plain
# (8 KiB blocks), shift7 (plain, on a partition that begins 7 sectors into
# its disk), big (32 KiB blocks) and big7 (big, shifted by 7).
#
#   sh tests/ufs-short-memory-random-host-test.sh [WORKDIR]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from and UFS (default: src/kern/fs/ufs.c
# of TREE) the file system to test.  mkfs and fsck are built for the host.
# STEPS (default: 2000) is the operations of one seed and JOBS (default: 4)
# how many seeds run at once.  SEEDS (default: all) names runs as
# "series:volume:seed" words, such as "memory:plain:7".  A volume with the
# tail journal ("memory:tail:1") runs only when it is named: a change of names
# cut short there can leave entries and link counts that disagree.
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
STEPS=${STEPS:-2000}
export STEPS
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-short-random.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"

# The volumes, fsck, the check script and build_test().
TEST_FLAGS="${TEST_FLAGS:-} -I$ROOT/tests"
. "$ROOT/tests/ufs-short-memory-volume.sh"
if ! build_test "$HERE/ufs-short-memory-random-host-test.c" "$WORK/random" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

# The fixed seeds: twenty-four of each shape while memory runs short, and four
# of media errors.
if [ -z "${SEEDS:-}" ]; then
	SEEDS=
	for volume in plain shift7 big big7; do
		for seed in $(seq 1 24); do SEEDS="$SEEDS memory:$volume:$seed"; done
	done
	for seed in $(seq 1 4); do SEEDS="$SEEDS media:plain:$seed"; done
fi

# One seed: the run, with its own directory for the copies it checks.
cat > "$WORK/one.sh" <<'EOF'
#!/bin/sh
work=$1
series=${2%%:*}
rest=${2#*:}
volume=${rest%%:*}
seed=${rest#*:}
run=$work/$series-$volume-$seed
mkdir -p "$run"
case $volume in
shift7) image=$work/plain.img ;;
big|big7) image=$work/4kn.img ;;
*) image=$work/$volume.img ;;
esac
if ! ASAN_OPTIONS=detect_leaks=0 SEED=$seed RANDOM_VOLUME=$volume RANDOM_CHECK=$work/check.sh \
    RANDOM_WORK=$run timeout 600 "$work/random" "$series" "$image" >"$run.log" 2>&1; then
	echo "$series $volume $seed: FAIL ($(grep -m 1 -E 'VIOLATION|FAIL|ERROR|runtime error' "$run.log"))"
	exit 1
fi
grep '^RANDOM' "$run.log"
EOF

printf '%s\n' $SEEDS | xargs -n 1 -P "$JOBS" sh "$WORK/one.sh" "$WORK"
status=$?
asked=$(printf '%s\n' $SEEDS | wc -l)
finished=$(cat "$WORK"/*.log 2>/dev/null | grep -c '^RANDOM')
echo "$finished of $asked seeds ran without a violation"
if [ "$status" -ne 0 ] || [ "$finished" -ne "$asked" ]; then
	echo "ufs-short-memory-random-host-test: FAIL"
	exit 1
fi
echo "ufs-short-memory-random-host-test: PASS"
