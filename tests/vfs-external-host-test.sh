#!/bin/sh
# Builds and runs tests/vfs-external-host-test.c against the real VFS kernel
# sources using both gcc and clang with AddressSanitizer + UBSan, and clang
# with ThreadSanitizer.
#
#   sh tests/vfs-external-host-test.sh
#
# Override individual kernel source paths via MOUNT_C, INODE_C, NAMEI_C,
# FILE_C, CRED_C, or OVERLAYFS_C (used by the mutation script).  Nothing is
# removed: each run creates a fresh directory under build/tmp.
# Second-to-last line: "checks: <N>"
# Last line: "vfs-external-host-test.sh: PASS" or ": FAIL"
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/vfs-external.XXXXXX") || exit 1
echo "work directory: $WORK"

MOUNT_SRC=${MOUNT_C:-src/kern/vfs/mount.c}
INODE_SRC=${INODE_C:-src/kern/vfs/inode.c}
NAMEI_SRC=${NAMEI_C:-src/kern/vfs/namei.c}
FILE_SRC=${FILE_C:-src/kern/vfs/file.c}
CRED_SRC=${CRED_C:-src/kern/proc/cred.c}
OVERLAY_SRC=${OVERLAYFS_C:-src/kern/fs/overlayfs.c}
NAMECACHE_SRC=src/kern/vfs/namecache.c
PATHBUF_SRC=src/kern/vfs/path-buffer.c
CWDINFO_SRC=src/kern/vfs/cwdinfo.c
TEST_SRC=tests/vfs-external-host-test.c
STUBS_SRC=tests/vfs-external-host-stubs.c
MIN_CHECKS=500

fail()
{
	echo "checks: ${last_checks:-0}"
	echo "vfs-external-host-test.sh: FAIL"
	exit 1
}

last_checks=0

# Verifies every required source file is present.
for f in "$MOUNT_SRC" "$INODE_SRC" "$NAMEI_SRC" "$FILE_SRC" "$CRED_SRC" \
    "$OVERLAY_SRC" "$NAMECACHE_SRC" "$PATHBUF_SRC" "$CWDINFO_SRC" \
    "$TEST_SRC" "$STUBS_SRC"; do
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
	for src in "$TEST_SRC" "$MOUNT_SRC" "$INODE_SRC" "$NAMEI_SRC" \
	    "$FILE_SRC" "$CRED_SRC" "$OVERLAY_SRC" "$NAMECACHE_SRC" \
	    "$PATHBUF_SRC" "$CWDINFO_SRC"; do
		base=$(basename "$src" .c)
		obj="$dir/$base.o"
		if ! timeout 180 "$cc" -std=gnu11 -O1 -g -fPIE -Wall -Wextra \
		    -ffreestanding -nostdinc -isystem "$inc" \
		    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
		    -Iinclude -Iinclude/libc -Isrc \
		    -ffunction-sections -fdata-sections \
		    $san -c "$src" -o "$obj" >>"$dir/build.log" 2>&1; then
			echo "$tag: FAIL (compile $src, see $dir/build.log)"
			return 1
		fi
		objects="$objects $obj"
	done

	if ! timeout 180 "$cc" -std=c11 -O1 -g -fPIE -Wall -Wextra \
	    $san -pthread -c "$STUBS_SRC" -o "$dir/stubs.o" >>"$dir/build.log" 2>&1; then
		echo "$tag: FAIL (compile stubs, see $dir/build.log)"
		return 1
	fi

	if grep -q 'warning:' "$dir/build.log"; then
		echo "$tag: FAIL (warnings, see $dir/build.log)"
		return 1
	fi

	if ! timeout 180 "$cc" $san -pthread -Wl,--gc-sections \
	    $objects "$dir/stubs.o" -o "$dir/test" >>"$dir/build.log" 2>&1; then
		echo "$tag: FAIL (link, see $dir/build.log)"
		return 1
	fi

	if ! timeout 180 "$dir/test" >"$dir/run.log" 2>&1 </dev/null; then
		echo "$tag: FAIL (run, see $dir/run.log)"
		grep -E '^FAIL|ERROR|WARNING: ThreadSanitizer|runtime error' "$dir/run.log" | head -10
		return 1
	fi

	if grep -q 'WARNING: ThreadSanitizer' "$dir/run.log"; then
		echo "$tag: FAIL (TSan warning, see $dir/run.log)"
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

tsan_ran=0
for cc in clang gcc; do
	command -v "$cc" >/dev/null 2>&1 || continue
	tsan_ran=1
	if ! build_and_run "$cc" "$cc-tsan" "-fsanitize=thread"; then
		failed=1
	fi
	break
done

if [ "$ran" -eq 0 ] || [ "$tsan_ran" -eq 0 ] || [ "$failed" -ne 0 ] || [ "$last_checks" -lt "$MIN_CHECKS" ]; then
	fail
fi

echo "checks: $last_checks"
echo "vfs-external-host-test.sh: PASS"
