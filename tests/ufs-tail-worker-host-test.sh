#!/bin/sh
# Builds tests/ufs-tail-worker-host-test.c and runs its scenarios on a volume
# with the batched journal, or the ones named after the work directory: c12
# c15-unmount c15-unlink c15-truncate c15-read c15-revoke c15-commit
# c17-other c17-own c17-busy undo-failed undo-unmount.
#
#   sh tests/ufs-tail-worker-host-test.sh [WORKDIR [NAME...]]
#
# Built with the sanitizers.  TREE (default: the top of this tree) names the
# tree the kernel sources are read from and UFS (default: src/kern/fs/ufs.c
# of TREE) the file system to test, built through
# tests/ufs-truncate-crash-shim.c.  mkfs and fsck are built for the host.
# JOBS (default: 4) says how many scenarios run at once.
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
UFS_SOURCE=${UFS:-$TREE/src/kern/fs/ufs.c}
UFS=$ROOT/tests/ufs-truncate-crash-shim.c
CC=${CC:-clang}
JOBS=${JOBS:-4}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-tail-worker.XXXXXX")}
[ $# -gt 0 ] && shift
mkdir -p "$WORK"
echo "work directory: $WORK"

# The volumes, fsck, and build_test().
. "$ROOT/tests/ufs-short-memory-volume.sh"
TEST_FLAGS="${TEST_FLAGS:-} -pthread -DUFS_SOURCE=\"$UFS_SOURCE\" -I$ROOT/tests"
if ! build_test "$ROOT/tests/ufs-tail-worker-host-test.c" "$WORK/worker" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

# One scenario, on a copy of the plain volume.
cat > "$WORK/one.sh" <<'EOF2'
#!/bin/sh
work=$1
name=$2
log=$work/$name.log
if ! ASAN_OPTIONS=detect_leaks=0 CRASH_FSCK=$work/fsck CRASH_DUMP=$work/dump-$name.img \
    timeout ${CRASH_TIMEOUT:-900} "$work/worker" "$name" "$work/plain.img" >"$log" 2>&1; then
	echo "$name: FAIL ($(grep -m 1 -E '^FAIL|ERROR|runtime error' "$log"))"
	exit 1
fi
echo "$name: PASS $(grep -E '^c17' "$log" | tail -1)"
EOF2

names=${*:-"c12 c15-unmount c15-unlink c15-truncate c15-read c15-revoke c15-commit c17-other c17-own c17-busy undo-failed undo-unmount"}
for name in $names; do
	echo "$name"
done | xargs -n 1 -P "$JOBS" sh "$WORK/one.sh" "$WORK"
status=$?
if [ "$status" -ne 0 ]; then
	echo "ufs-tail-worker-host-test: FAIL"
	exit 1
fi
echo "ufs-tail-worker-host-test: PASS"
