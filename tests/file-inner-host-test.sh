#!/bin/sh
# Builds and runs tests/file-inner-host-test.c against the real kernel
# sources (file.c, record-lock.c, object.c, object-content.c) using both
# gcc and clang with AddressSanitizer and UndefinedBehaviorSanitizer.
#
#   sh tests/file-inner-host-test.sh
#
# Override individual kernel source paths via FILE_C, RECORD_LOCK_C, OBJECT_C,
# or OBJECT_CONTENT_C (used by the mutation script).  Nothing is removed:
# each run creates a fresh directory under build/tmp.
# Second-to-last line: "checks: <N>"
# Last line: "file-inner-host-test.sh: PASS" or ": FAIL"
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/file-inner.XXXXXX") || exit 1
echo "work directory: $WORK"

FILE_SRC=${FILE_C:-src/kern/vfs/file.c}
RECORD_LOCK_SRC=${RECORD_LOCK_C:-src/kern/vfs/record-lock.c}
OBJECT_SRC=${OBJECT_C:-src/kern/vm/object.c}
OBJECT_CONTENT_SRC=${OBJECT_CONTENT_C:-src/kern/vm/object-content.c}
TEST_SRC=tests/file-inner-host-test.c
MIN_CHECKS=300

fail()
{
	echo "checks: ${last_checks:-0}"
	echo "file-inner-host-test.sh: FAIL"
	exit 1
}

last_checks=0

# Verifies every required source file is present.
for f in "$FILE_SRC" "$RECORD_LOCK_SRC" "$OBJECT_SRC" "$OBJECT_CONTENT_SRC" "$TEST_SRC"; do
	if [ ! -f "$f" ]; then
		echo "missing source: $f"
		fail
	fi
done

build_and_run()
{
	cc=$1
	tag=$2
	san=$3
	dir="$WORK/$tag"
	mkdir -p "$dir" || return 1

	if [ "$cc" = "clang" ]; then
		res=$("$cc" -print-resource-dir 2>/dev/null) || return 1
		inc="$res/include"
	else
		inc=$("$cc" -print-file-name=include 2>/dev/null) || return 1
	fi

	objects=
	for src in "$TEST_SRC" "$FILE_SRC" "$RECORD_LOCK_SRC" "$OBJECT_SRC" "$OBJECT_CONTENT_SRC"; do
		base=$(basename "$src" .c)
		obj="$dir/$base.o"
		if ! timeout 180 "$cc" -std=gnu11 -O1 -g -fPIE -Wall -Wextra \
		    -ffreestanding -nostdinc -isystem "$inc" \
		    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
		    -Iinclude -Iinclude/libc -Isrc -Isrc/kern/vm \
		    -ffunction-sections -fdata-sections \
		    $san -c "$src" -o "$obj" >>"$dir/build.log" 2>&1; then
			echo "$tag: FAIL (compile $src, see $dir/build.log)"
			return 1
		fi
		objects="$objects $obj"
	done

	if grep -q 'warning:' "$dir/build.log"; then
		echo "$tag: FAIL (warnings, see $dir/build.log)"
		return 1
	fi

	if ! timeout 180 "$cc" $san -Wl,--gc-sections \
	    $objects -o "$dir/test" >>"$dir/build.log" 2>&1; then
		echo "$tag: FAIL (link, see $dir/build.log)"
		return 1
	fi

	if ! timeout 120 "$dir/test" >"$dir/run.log" 2>&1 </dev/null; then
		echo "$tag: FAIL (run, see $dir/run.log)"
		grep -E '^FAIL|ERROR|runtime error' "$dir/run.log" | head -10
		return 1
	fi

	c=$(sed -n 's/^checks: //p' "$dir/run.log" | tail -1)
	if [ -z "$c" ] || [ "$c" -lt "$MIN_CHECKS" ]; then
		echo "$tag: FAIL (checks=${c:-0} < $MIN_CHECKS)"
		return 1
	fi
	if ! tail -1 "$dir/run.log" | grep -q ': PASS$'; then
		echo "$tag: FAIL (missing PASS line, see $dir/run.log)"
		return 1
	fi

	last_checks=$c
	echo "$tag: ok (checks=$c)"
	return 0
}

ran=0
failed=0

for cc in gcc clang; do
	command -v "$cc" >/dev/null 2>&1 || continue
	ran=$((ran + 1))
	if ! build_and_run "$cc" "$cc-asan" "-fsanitize=address,undefined -fno-sanitize-recover=undefined"; then
		failed=1
	fi
done

if [ "$ran" -eq 0 ] || [ "$failed" -ne 0 ] || [ "$last_checks" -lt "$MIN_CHECKS" ]; then
	fail
fi

echo "checks: $last_checks"
echo "file-inner-host-test.sh: PASS"
