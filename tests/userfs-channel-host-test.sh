#!/bin/sh
# Builds and runs tests/userfs-channel-host-test.c against src/kern/fs/userfs-channel.c
# (and userfs-check.c, userfs-queue.c) with gcc and clang under ASan+UBSan and TSan.
#
#   sh tests/userfs-channel-host-test.sh
#
# USERFS_CHANNEL_SOURCE overrides src/kern/fs/userfs-channel.c (used by mutations).
# Nothing is removed: each run creates a new directory under build/tmp.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1

SOURCE=${USERFS_CHANNEL_SOURCE:-src/kern/fs/userfs-channel.c}
MIN_CHECKS=400

mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-channel.XXXXXX")
echo "work directory: $WORK"

for f in "$SOURCE" src/kern/fs/userfs-internal.h src/kern/fs/userfs-check.c \
    src/kern/fs/userfs-queue.c tests/userfs-host-stubs.c \
    tests/userfs-host-stubs.h tests/userfs-channel-host-test.c; do
	if [ ! -f "$f" ]; then
		echo "FAIL: missing file $f"
		echo "checks: 0"
		echo "userfs-channel-host-test.sh: FAIL"
		exit 1
	fi
done

ran=0
failed=0
min_seen=0

run_one()
{
	cc=$1
	tag=$2
	san=$3
	ran=$((ran + 1))

	for pair in \
	    "check:src/kern/fs/userfs-check.c" \
	    "queue:src/kern/fs/userfs-queue.c" \
	    "stubs:tests/userfs-host-stubs.c" \
	    "test:tests/userfs-channel-host-test.c"; do
		name=${pair%%:*}
		src=${pair#*:}
		extra=
		if [ "$name" = "test" ]; then
			extra="-DUSERFS_CHANNEL_SOURCE=\"$SOURCE\""
		fi
		if ! "$cc" -std=c11 -pedantic -O1 -g -pthread -Wall -Wextra -Werror \
		    -DUSERFS_HOST_TEST -DO_EXEC=0x0003 $extra $san \
		    -I. -Iinclude -Isrc -c "$src" -o "$WORK/$name-$tag.o" \
		    >"$WORK/build-$name-$tag.log" 2>&1; then
			echo "$tag: FAIL (compile $src, see $WORK/build-$name-$tag.log)"
			failed=1
			return
		fi
		if grep -q 'warning:' "$WORK/build-$name-$tag.log"; then
			echo "$tag: FAIL (warning in $src, see $WORK/build-$name-$tag.log)"
			failed=1
			return
		fi
	done

	if ! "$cc" -pthread $san \
	    "$WORK/check-$tag.o" "$WORK/queue-$tag.o" \
	    "$WORK/stubs-$tag.o" "$WORK/test-$tag.o" \
	    -o "$WORK/test-$tag" >"$WORK/link-$tag.log" 2>&1; then
		echo "$tag: FAIL (link, see $WORK/link-$tag.log)"
		failed=1
		return
	fi

	if ! timeout 120 "$WORK/test-$tag" >"$WORK/run-$tag.log" 2>&1 </dev/null; then
		echo "$tag: FAIL (run, see $WORK/run-$tag.log)"
		grep -E '^FAIL|ERROR|WARNING|runtime error' "$WORK/run-$tag.log" | head -10
		failed=1
		return
	fi

	checks=$(sed -n 's/^checks: //p' "$WORK/run-$tag.log" | tail -1)
	if [ -z "$checks" ] || [ "$checks" -lt "$MIN_CHECKS" ]; then
		echo "$tag: FAIL (checks=${checks:-0} < $MIN_CHECKS)"
		failed=1
		return
	fi

	if ! tail -1 "$WORK/run-$tag.log" | grep -q ': PASS$'; then
		echo "$tag: FAIL (missing PASS marker)"
		failed=1
		return
	fi

	if [ "$min_seen" -eq 0 ] || [ "$checks" -lt "$min_seen" ]; then
		min_seen=$checks
	fi

	echo "$tag: ok (checks: $checks)"
}

for cc in gcc clang; do
	command -v "$cc" >/dev/null 2>&1 || continue
	run_one "$cc" "$cc-asan" "-fsanitize=address,undefined -fno-sanitize-recover=all"
done

if [ -z "${USERFS_CHANNEL_SKIP_TSAN:-}" ]; then
	for cc in clang gcc; do
		command -v "$cc" >/dev/null 2>&1 || continue
		extra_tsan=""
		if [ "$cc" = "gcc" ]; then
			extra_tsan="-Wno-tsan"
		fi
		run_one "$cc" "$cc-tsan" "-fsanitize=thread $extra_tsan"
		break
	done
fi

echo "checks: $min_seen"
if [ "$ran" -eq 0 ] || [ "$failed" -ne 0 ] || [ "$min_seen" -lt "$MIN_CHECKS" ]; then
	echo "userfs-channel-host-test.sh: FAIL"
	exit 1
fi
echo "userfs-channel-host-test.sh: PASS"
