#!/bin/sh
# Mutation suite for tests/userfs-mount-host-test.c against
# src/kern/fs/userfs-mount.c and src/kern/vfs/mount.c.
#
#   sh tests/userfs-mount-host-test-mutations.sh
#
# Applies each targeted defect, builds with ASan+UBSan, and verifies that
# the test fails.  Any mutation whose pattern does not match, fails to build,
# or survives fails the script.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/userfs-mount-mut.XXXXXX") || exit 1
echo "work directory: $WORK"

total=0
killed=0
failed=0

finish()
{
	echo "checks: $total"
	if [ "$failed" -ne 0 ] || [ "$total" -eq 0 ] || [ "$killed" -ne "$total" ]; then
		echo "userfs-mount-host-test-mutations.sh: FAIL"
		exit 1
	fi
	echo "userfs-mount-host-test-mutations.sh: PASS"
	exit 0
}

CC=
for cand in clang gcc; do
	if command -v "$cand" >/dev/null 2>&1; then
		CC=$cand
		break
	fi
done
if [ -z "$CC" ]; then
	echo "no host compiler found"
	failed=1
	finish
fi

if [ "$CC" = "clang" ]; then
	INC=$("$CC" -print-resource-dir 2>/dev/null)/include
else
	INC=$("$CC" -print-file-name=include 2>/dev/null)
fi

SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"

# Compile shared objects once for fast mutation iterations.
SHARED_OBJS=
for src in \
    tests/userfs-mount-host-test.c \
    src/kern/fs/userfs-channel.c \
    src/kern/fs/userfs-check.c \
    src/kern/fs/userfs-queue.c \
    src/kern/vfs/inode.c \
    src/kern/vfs/namei.c \
    src/kern/vfs/file.c \
    src/kern/proc/cred.c \
    src/kern/vfs/namecache.c \
    src/kern/vfs/path-buffer.c \
    src/kern/vfs/cwdinfo.c; do
	base=$(basename "$src" .c)
	obj="$WORK/$base.o"
	if ! "$CC" -std=gnu11 -O1 -g -fPIE -Wall -Wextra -Werror \
	    -ffreestanding -nostdinc -isystem "$INC" \
	    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
	    -DUSERFS_HOST_TEST -DUSERFS_MOUNT_HOST_TEST \
	    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    -ffunction-sections -fdata-sections $SAN \
	    -c "$ROOT/$src" -o "$obj" >"$WORK/build-$base.log" 2>&1; then
		echo "shared compile failed: $src"
		failed=1
		finish
	fi
	SHARED_OBJS="$SHARED_OBJS $obj"
done

for src in src/kern/fs/userfs-mount.c src/kern/vfs/mount.c; do
	base=$(basename "$src" .c)
	if ! "$CC" -std=gnu11 -O1 -g -fPIE -Wall -Wextra -Werror \
	    -ffreestanding -nostdinc -isystem "$INC" \
	    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
	    -DUSERFS_HOST_TEST -DUSERFS_MOUNT_HOST_TEST \
	    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    -ffunction-sections -fdata-sections $SAN \
	    -c "$ROOT/$src" -o "$WORK/orig-$base.o" >"$WORK/build-orig-$base.log" 2>&1; then
		echo "shared compile failed: $src"
		failed=1
		finish
	fi
done

if ! "$CC" -std=c11 -O1 -g -fPIE -Wall -Wextra -Werror \
    -DUSERFS_HOST_TEST -DUSERFS_MOUNT_HOST_TEST -DO_EXEC=0x0003 \
    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/src" \
    $SAN -pthread -c "$ROOT/tests/userfs-host-stubs.c" -o "$WORK/stubs.o" >"$WORK/build-stubs.log" 2>&1; then
	echo "shared stubs compile failed"
	failed=1
	finish
fi

run_mut()
{
	id=$1
	target=$2
	old_text=$3
	new_text=$4

	total=$((total + 1))
	mdir="$WORK/$id"
	mkdir -p "$mdir" || { failed=1; return; }
	base=$(basename "$target" .c)
	mut_src="$mdir/$base.c"

	if ! MUT_SRC="$ROOT/$target" MUT_DST="$mut_src" \
	    MUT_OLD="$old_text" MUT_NEW="$new_text" /usr/bin/python3 -I - <<'PY'
import os, sys

src = open(os.environ["MUT_SRC"], "r").read()
old = os.environ["MUT_OLD"]
new = os.environ["MUT_NEW"]
if old not in src:
    sys.stderr.write("pattern not found\n")
    sys.exit(2)
out = src.replace(old, new, 1)
if out == src:
    sys.stderr.write("replacement made no change\n")
    sys.exit(3)
open(os.environ["MUT_DST"], "w").write(out)
PY
	then
		echo "$id: FAIL (pattern not found)"
		failed=1
		return
	fi

	if ! timeout 120 "$CC" -std=gnu11 -O1 -g -fPIE -Wall -Wextra -Werror \
	    -ffreestanding -nostdinc -isystem "$INC" \
	    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
	    -DUSERFS_HOST_TEST -DUSERFS_MOUNT_HOST_TEST \
	    -I"$ROOT" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    -ffunction-sections -fdata-sections $SAN \
	    -c "$mut_src" -o "$mdir/$base.o" >"$mdir/build.log" 2>&1; then
		echo "$id: FAIL (compile error, see $mdir/build.log)"
		failed=1
		return
	fi

	if [ "$target" = "src/kern/fs/userfs-mount.c" ]; then
		pair_obj="$mdir/$base.o $WORK/orig-mount.o"
	else
		pair_obj="$WORK/orig-userfs-mount.o $mdir/$base.o"
	fi

	if ! timeout 120 "$CC" $SAN -pthread -Wl,--gc-sections \
	    $SHARED_OBJS $pair_obj "$WORK/stubs.o" -o "$mdir/test" >>"$mdir/build.log" 2>&1; then
		echo "$id: FAIL (link error, see $mdir/build.log)"
		failed=1
		return
	fi

	if timeout 60 "$mdir/test" >"$mdir/run.log" 2>&1 </dev/null; then
		echo "$id: SURVIVED (see $mdir/run.log)"
		failed=1
	else
		killed=$((killed + 1))
		reason=$(grep -m1 -E '^FAIL|^LEAK|ERROR|runtime error' "$mdir/run.log")
		echo "$id: KILLED (${reason:-exit nonzero})"
	fi
}

# M1: omit access check in userfs_access.
run_mut M1 src/kern/fs/userfs-mount.c \
'	/* Refuses every effective user other than the owner, including root. */
	if (cred->euid != conn->owner_uid)
		return EACCES;' \
'	(void)conn;'

# M2: omit per-user and global limit checks in userfs_check_limits.
run_mut M2 src/kern/fs/userfs-mount.c \
'	/* Non-root callers are capped at 12 userfs mounts. */
	if (is_root == 0 && user_count >= USERFS_USER_MOUNT_MAX)
		return EDQUOT;

	/* All callers share the global cap of MOUNT_MAX / 4 userfs mounts. */
	if (total_count >= USERFS_MOUNT_MAX)
		return ENOSPC;' \
'	(void)is_root;
	(void)user_count;
	(void)total_count;'

# M3: omit conn->contents check in userfs_mount_takeover.
run_mut M3 src/kern/fs/userfs-mount.c \
'	if (conn->state != USERFS_CONNECTION_GONE || conn->contents != 0U) {' \
'	if (conn->state != USERFS_CONNECTION_GONE) {'

# M4: omit owner_uid check in userfs_mount_takeover.
run_mut M4 src/kern/fs/userfs-mount.c \
'	/* Only the exact mounting euid may take over, never another user or root. */
	if (cred->euid != conn->owner_uid)
		return EPERM;' \
'	(void)cred;'

# M5: omit channel_generation++ and daemon update in userfs_mount_takeover.
run_mut M5 src/kern/fs/userfs-mount.c \
'		conn->channel_generation++;
		new_gen = conn->channel_generation;
		conn->state = USERFS_CONNECTION_LIVE;
		conn->daemon = proc;
		if (proc != NULL)
			conn->daemon_generation = proc->generation;
		else
			conn->daemon_generation = 0ULL;' \
'		new_gen = conn->channel_generation;
		conn->state = USERFS_CONNECTION_LIVE;
		(void)proc;'

# M6: call userfs_connection_gone_generation before acquiring userfs_mounts_lock in channel close.
run_mut M6 src/kern/fs/userfs-mount.c \
'	/* Serializes against takeover so only the active channel transitions GONE and unmounts. */
	mutex_lock(&userfs_mounts_lock);

	owner = userfs_connection_gone_generation(connection, generation);
	if (owner != 0)
		(void)mount_unmount_external(&userfs_fs_type, connection);

	mutex_unlock(&userfs_mounts_lock);' \
'	owner = userfs_connection_gone_generation(connection, generation);
	mutex_lock(&userfs_mounts_lock);
	if (owner != 0)
		(void)mount_unmount_external(&userfs_fs_type, connection);
	mutex_unlock(&userfs_mounts_lock);'

# M7: call userfs_connection_gone instead of userfs_connection_unmount in normal userfs_unmount.
run_mut M7 src/kern/fs/userfs-mount.c \
'	/* Transitions LIVE to UNMOUNTED so pending RELEASE notices remain readable via RECEIVE. */
	userfs_connection_unmount(conn);' \
'	userfs_connection_gone(conn);'

# M8: return f_frsize = 0 in userfs_statvfs when space.block_size == 0.
run_mut M8 src/kern/fs/userfs-mount.c \
'	if (space.block_size == 0ULL) {
		result->f_bsize = USERFS_UNIT;
		result->f_frsize = USERFS_UNIT;' \
'	if (space.block_size == 0ULL) {
		result->f_bsize = USERFS_UNIT;
		result->f_frsize = 0;'

# M9: do not strip trailing slashes in unmount_context_flags.
run_mut M9 src/kern/vfs/mount.c \
'	if (length >= 2U &&
	    directory[length - 1U] == '\''/'\'' &&
	    length < KERN_PATH_BUFFER_BYTES) {' \
'	if (0 && length >= 2U &&
	    directory[length - 1U] == '\''/'\'' &&
	    length < KERN_PATH_BUFFER_BYTES) {'

# M10: omit mount_unmount_external on channel close.
run_mut M10 src/kern/fs/userfs-mount.c \
'	owner = userfs_connection_gone_generation(connection, generation);
	if (owner != 0)
		(void)mount_unmount_external(&userfs_fs_type, connection);' \
'	owner = userfs_connection_gone_generation(connection, generation);
	(void)owner;'

# M11: allow owner unmount on non-external mounts in unmount_context_flags.
run_mut M11 src/kern/vfs/mount.c \
'		} else if (external != 0 &&
			   mountp->m_owner_set != 0U &&
			   cred->euid == mountp->m_owner_uid) {' \
'		} else if (mountp->m_owner_set != 0U &&
			   cred->euid == mountp->m_owner_uid) {'

finish
