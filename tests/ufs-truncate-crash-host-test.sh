#!/bin/sh
# Builds tests/ufs-truncate-crash-host-test.c and runs its scenarios on a
# volume with the batched journal, or the ones named after the work
# directory: c1 c2 c3 c5 c7 c9 c10 c11 c13 c14 rollback
# unwritten-read map tail-find tail-many tail-unmount tail-revoked
# tail-unlinked tail-failed c4 c6 c16-memory c16-broken c16-stopped orphans
# tail-time.
#
#   sh tests/ufs-truncate-crash-host-test.sh [WORKDIR [NAME...]]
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
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-truncate-crash.XXXXXX")}
[ $# -gt 0 ] && shift
mkdir -p "$WORK"
echo "work directory: $WORK"

# The volumes, fsck, and build_test().  The test refuses a write once.
. "$ROOT/tests/ufs-short-memory-volume.sh"
TEST_FLAGS="${TEST_FLAGS:-} -Wl,--wrap=buf_direct_begin -Wl,--wrap=buf_write_pinned -Wl,--wrap=buf_prefetch"
TEST_FLAGS="$TEST_FLAGS -DUFS_SOURCE=\"$UFS_SOURCE\" -I$ROOT/tests"
if ! build_test "$ROOT/tests/ufs-truncate-crash-host-test.c" "$WORK/crash" >"$WORK/build.log" 2>&1; then
	echo "BUILD FAILED (see $WORK/build.log)"
	exit 1
fi

# A volume whose journal is so small that a large file's truncate takes more
# than one operation, for the scenarios that look between them.
"$WORK/format" small "$WORK/small.img" || exit 1

# One scenario, on a copy of its volume.
cat > "$WORK/one.sh" <<'EOF'
#!/bin/sh
work=$1
name=$2
log=$work/$name.log
image=$work/plain.img
case $name in
c1 | c2 | c5)
	image=$work/small.img
	;;
esac
if ! ASAN_OPTIONS=detect_leaks=0 CRASH_FSCK=$work/fsck CRASH_DUMP=$work/dump-$name.img \
    timeout ${CRASH_TIMEOUT:-1800} "$work/crash" "$name" "$image" >"$log" 2>&1; then
	echo "$name: FAIL ($(grep -m 1 -E '^FAIL|ERROR|runtime error' "$log"))"
	exit 1
fi
echo "$name: PASS $(grep -E 'images|operations' "$log" | tail -1)"
EOF

names=${*:-"c1 c2 c3 c5 c7 c9 c10 c11 c13 c14 rollback unwritten-read map tail-find tail-many tail-unmount tail-revoked tail-unlinked tail-failed c4 c6 c16-memory c16-broken c16-stopped orphans tail-time"}
for name in $names; do
	echo "$name"
done | xargs -n 1 -P "$JOBS" sh "$WORK/one.sh" "$WORK"
status=$?
if [ "$status" -ne 0 ]; then
	echo "ufs-truncate-crash-host-test: FAIL"
	exit 1
fi
echo "ufs-truncate-crash-host-test: PASS"
