#!/bin/sh
# Builds and runs tests/userfs-node-host-test.c against the real VFS kernel
# sources and userfs sources with gcc and clang (ASan+UBSan, TSan) and, when
# the host can build 32-bit programs, once more with a 32-bit off_t.
#
#   sh tests/userfs-node-host-test.sh
#
# Override USERFS_NODE_C for mutation runs.
# Nothing is removed: each run creates a new directory under build/tmp.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-node.XXXXXX") || exit 1
echo "work directory: $WORK"

USERFS_NODE_SRC=${USERFS_NODE_C:-src/kern/fs/userfs-node.c}
MIN_CHECKS=300

fail()
{
	echo "checks: ${last_checks:-0}"
	echo "userfs-node-host-test.sh: FAIL"
	exit 1
}

last_checks=0

for f in "$USERFS_NODE_SRC" src/kern/fs/userfs-file.c src/kern/fs/userfs-mount.c src/kern/vfs/mount.c \
    src/kern/fs/userfs-channel.c src/kern/fs/userfs-check.c \
    src/kern/fs/userfs-queue.c src/kern/fs/userfs-present.c src/kern/fs/userfs-internal.h \
    src/kern/vfs/inode.c src/kern/vfs/namei.c src/kern/vfs/file.c \
    src/kern/proc/cred.c src/kern/vfs/namecache.c \
    src/kern/vfs/path-buffer.c src/kern/vfs/cwdinfo.c \
    tests/userfs-host-stubs.c tests/userfs-host-stubs.h \
    tests/userfs-node-host-test.c; do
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
	for src in \
	    tests/userfs-node-host-test.c \
	    "$USERFS_NODE_SRC" \
	    src/kern/fs/userfs-file.c \
	    src/kern/fs/userfs-mount.c \
	    src/kern/fs/userfs-channel.c \
	    src/kern/fs/userfs-check.c \
	    src/kern/fs/userfs-queue.c \
	    src/kern/fs/userfs-present.c \
	    src/kern/vfs/mount.c \
	    src/kern/vfs/inode.c \
	    src/kern/vfs/namei.c \
	    src/kern/vfs/file.c \
	    src/kern/proc/cred.c \
	    src/kern/vfs/namecache.c \
	    src/kern/vfs/path-buffer.c \
	    src/kern/vfs/cwdinfo.c; do
		base=$(basename "$src" .c)
		obj="$dir/$base.o"
		if ! timeout 180 "$cc" -std=gnu11 -O1 -g -fPIE -Wall -Wextra -Werror \
		    -ffreestanding -nostdinc -isystem "$inc" \
		    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
		    -DUSERFS_HOST_TEST -DUSERFS_MOUNT_HOST_TEST \
		    -I. -Iinclude -Iinclude/libc -Isrc \
		    -ffunction-sections -fdata-sections \
		    $san -c "$src" -o "$obj" >>"$dir/build.log" 2>&1; then
			echo "$tag: FAIL (compile $src, see $dir/build.log)"
			return 1
		fi
		objects="$objects $obj"
	done

	if ! timeout 180 "$cc" -std=c11 -O1 -g -fPIE -Wall -Wextra -Werror \
	    -DUSERFS_HOST_TEST -DUSERFS_MOUNT_HOST_TEST -DO_EXEC=0x0003 \
	    -I. -Iinclude -Isrc \
	    $san -pthread -c tests/userfs-host-stubs.c -o "$dir/stubs.o" >>"$dir/build.log" 2>&1; then
		echo "$tag: FAIL (compile stubs, see $dir/build.log)"
		return 1
	fi

	if grep -q 'warning:' "$dir/build.log"; then
		echo "$tag: FAIL (warnings, see $dir/build.log)"
		return 1
	fi

	if ! timeout 180 "$cc" $san -pthread -Wl,--gc-sections \
	    -Wl,--wrap=inode_alloc \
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

# A 32-bit build sees off_t and blkcnt_t of 32 bits.
if command -v gcc >/dev/null 2>&1 &&
    echo 'int main(void){return 0;}' | gcc -m32 -x c - -o "$WORK/probe32" 2>/dev/null; then
	if ! build_and_run gcc gcc-m32 "-m32 -fsanitize=address,undefined -fno-sanitize-recover=undefined"; then
		failed=1
	fi
else
	echo "gcc-m32: skipped (the host cannot build 32-bit programs)"
fi

if [ "$ran" -eq 0 ] || [ "$tsan_ran" -eq 0 ] || [ "$failed" -ne 0 ] || [ "$last_checks" -lt "$MIN_CHECKS" ]; then
	fail
fi

echo "checks: $last_checks"
echo "userfs-node-host-test.sh: PASS"
