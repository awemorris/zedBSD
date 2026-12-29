#!/bin/sh
# Mutation suite for tests/file-inner-host-test.c.
#
#   sh tests/file-inner-host-test-mutations.sh
#
# Applies each targeted defect to a copy of the affected kernel source,
# recompiles only that unit against pre-built baseline objects, and verifies
# that the host test fails.  Any mutation whose target pattern does not match,
# fails to build, or survives fails the script.
#
# Second-to-last line: "checks: <N>"
# Last line: "file-inner-host-test-mutations.sh: PASS" or ": FAIL"
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/file-inner-mut.XXXXXX") || exit 1
echo "work directory: $WORK"

total=0
killed=0
failed=0

finish()
{
	echo "checks: $total"
	if [ "$failed" -ne 0 ] || [ "$total" -eq 0 ] || [ "$killed" -ne "$total" ]; then
		echo "file-inner-host-test-mutations.sh: FAIL"
		exit 1
	fi
	echo "file-inner-host-test-mutations.sh: PASS"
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
	RES=$("$CC" -print-resource-dir 2>/dev/null) || { failed=1; finish; }
	INC="$RES/include"
else
	INC=$("$CC" -print-file-name=include 2>/dev/null) || { failed=1; finish; }
fi

SOURCES="tests/file-inner-host-test.c src/kern/vfs/file.c src/kern/vfs/record-lock.c src/kern/vm/object.c src/kern/vm/object-content.c"

for f in $SOURCES; do
	if [ ! -f "$f" ]; then
		echo "missing source: $f"
		failed=1
		finish
	fi
done

SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
BASE_DIR="$WORK/base"
mkdir -p "$BASE_DIR" || { failed=1; finish; }

BASE_OBJS=
for src in $SOURCES; do
	base=$(basename "$src" .c)
	obj="$BASE_DIR/$base.o"
	if ! timeout 180 "$CC" -std=gnu11 -O1 -g -fPIE -Wall -Wextra \
	    -ffreestanding -nostdinc -isystem "$INC" \
	    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
	    -Iinclude -Iinclude/libc -Isrc -Isrc/kern/vm \
	    -ffunction-sections -fdata-sections \
	    $SAN -c "$src" -o "$obj" >>"$BASE_DIR/build.log" 2>&1; then
		echo "baseline: FAIL compile $src (see $BASE_DIR/build.log)"
		failed=1
		finish
	fi
	BASE_OBJS="$BASE_OBJS $obj"
done

if ! timeout 180 "$CC" $SAN -Wl,--gc-sections \
    $BASE_OBJS -o "$BASE_DIR/test" >>"$BASE_DIR/build.log" 2>&1; then
	echo "baseline: FAIL link (see $BASE_DIR/build.log)"
	failed=1
	finish
fi

if ! timeout 120 "$BASE_DIR/test" >"$BASE_DIR/run.log" 2>&1 </dev/null; then
	echo "baseline: FAIL run (see $BASE_DIR/run.log)"
	failed=1
	finish
fi

# run_mut ID TARGET_FILE OLD_TEXT NEW_TEXT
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

	if ! MUT_SRC="$target" MUT_DST="$mut_src" MUT_OLD="$old_text" MUT_NEW="$new_text" \
	    /usr/bin/python3 -I - <<'PY'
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
		echo "$id: FAIL (pattern not found in $target)"
		failed=1
		return
	fi

	# Copies sibling headers from the target source's directory if any are needed.
	tdir=$(dirname "$target")
	if ! timeout 180 "$CC" -std=gnu11 -O1 -g -fPIE -Wall -Wextra \
	    -ffreestanding -nostdinc -isystem "$INC" \
	    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
	    -I"$tdir" -Iinclude -Iinclude/libc -Isrc -Isrc/kern/vm \
	    -ffunction-sections -fdata-sections \
	    $SAN -c "$mut_src" -o "$mdir/$base.o" >"$mdir/build.log" 2>&1; then
		echo "$id: FAIL (compile error, see $mdir/build.log)"
		failed=1
		return
	fi

	objs=
	for src in $SOURCES; do
		sbase=$(basename "$src" .c)
		if [ "$src" = "$target" ]; then
			objs="$objs $mdir/$base.o"
		else
			objs="$objs $BASE_DIR/$sbase.o"
		fi
	done

	if ! timeout 180 "$CC" $SAN -Wl,--gc-sections \
	    $objs -o "$mdir/test" >>"$mdir/build.log" 2>&1; then
		echo "$id: FAIL (link error, see $mdir/build.log)"
		failed=1
		return
	fi

	if timeout 120 "$mdir/test" >"$mdir/run.log" 2>&1 </dev/null; then
		echo "$id: SURVIVED (see $mdir/run.log)"
		failed=1
	else
		killed=$((killed + 1))
		reason=$(grep -m1 -E '^FAIL|ERROR|runtime error' "$mdir/run.log")
		echo "$id: KILLED (${reason:-exit nonzero})"
	fi
}

# M1: calls keeper->ops->put before path_release in file_close.
run_mut M1 src/kern/vfs/file.c '	if (file->f_path.p_inode != NULL)
		path_release(&file->f_path);
	else if (file->f_inode != NULL)
		inode_release(file->f_inode);

	/* Drops the keeper hold after the file'\''s path and inode are gone. */
	keeper = file->f_keeper;
	file->f_keeper = NULL;
	if (keeper != NULL &&
	    keeper->ops != NULL &&
	    keeper->ops->put != NULL)
		keeper->ops->put(keeper);' '	keeper = file->f_keeper;
	file->f_keeper = NULL;
	if (keeper != NULL &&
	    keeper->ops != NULL &&
	    keeper->ops->put != NULL)
		keeper->ops->put(keeper);

	if (file->f_path.p_inode != NULL)
		path_release(&file->f_path);
	else if (file->f_inode != NULL)
		inode_release(file->f_inode);'

# M2: removes the ready() guard from file_io_transfer.
run_mut M2 src/kern/vfs/file.c '	/* Keeps a guarded transfer inside the byte range already present. */
	file = io->file;
	if (file->f_keeper != NULL &&
	    io->internal_flags == 0 &&
	    length != 0 &&
	    file->f_keeper->ops != NULL &&
	    file->f_keeper->ops->ready != NULL) {
		ready = file->f_keeper->ops->ready(file->f_keeper, io->offset,
		    length);
		if (ready == 0) {
			if (io->transferred != 0)
				return 0;
			return -EAGAIN;
		}

		if (ready < length) {
			length = ready;
			requested_length = length;
		}
	}' '	file = io->file;
	(void)ready;'

# M3: omits updating requested_length when ready() shortens length in file_io_transfer.
run_mut M3 src/kern/vfs/file.c '		if (ready < length) {
			length = ready;
			requested_length = length;
		}' '		if (ready < length) {
			length = ready;
		}'

# M4: applies the ready() guard to internal VM reads in file_io_transfer.
run_mut M4 src/kern/vfs/file.c '	if (file->f_keeper != NULL &&
	    io->internal_flags == 0 &&
	    length != 0 &&
	    file->f_keeper->ops != NULL &&
	    file->f_keeper->ops->ready != NULL) {' '	if (file->f_keeper != NULL &&
	    length != 0 &&
	    file->f_keeper->ops != NULL &&
	    file->f_keeper->ops->ready != NULL) {'

# M5: passes the inner file instead of obj_file to vm_object->file on create.
run_mut M5 src/kern/vm/object.c '	} else {
		object->file = obj_file;
		file_ref(obj_file);
	}' '	} else {
		object->file = file;
		file_ref(file);
	}'

# M6: judges writability using obj_file (plain) instead of caller'\''s file on create.
run_mut M6 src/kern/vm/object.c '	/* Notes whether this handle could serve as the object'\''s writer. */
	file_flags = file_status_flags_get(file);' '	/* Notes whether this handle could serve as the object'\''s writer. */
	file_flags = file_status_flags_get(obj_file);'

# M7: calls outer f_ops->fsync while holding outer f_lock.
run_mut M7 src/kern/vfs/file.c '		if (file->f_ops != NULL && file->f_ops->fsync != NULL) {
			error = file->f_ops->fsync(file);
			if (error != 0)
				return error;
		}' '		if (file->f_ops != NULL && file->f_ops->fsync != NULL) {
			mutex_lock(&file->f_lock);
			error = file->f_ops->fsync(file);
			mutex_unlock(&file->f_lock);
			if (error != 0)
				return error;
		}'

# M8: still calls outer f_ops->fsync even after inner file_fsync failed.
run_mut M8 src/kern/vfs/file.c '	if (file->f_inner != NULL) {
		error = file_fsync(file->f_inner);
		if (error != 0)
			return error;

		if (file->f_ops != NULL && file->f_ops->fsync != NULL) {' '	if (file->f_inner != NULL) {
		error = file_fsync(file->f_inner);

		if (file->f_ops != NULL && file->f_ops->fsync != NULL) {'

# M9: removes the ready() guard from file_io_transfer_pinned.
run_mut M9 src/kern/vfs/file.c '	if (file->f_ops == NULL || file->f_ops->pdirect == NULL)
		return -EINVAL;

	/* Keeps a guarded transfer inside the byte range already present. */
	if (file->f_keeper != NULL &&
	    io->internal_flags == 0 &&
	    length != 0 &&
	    file->f_keeper->ops != NULL &&
	    file->f_keeper->ops->ready != NULL) {
		ready = file->f_keeper->ops->ready(file->f_keeper, io->offset,
		    length);
		if (ready == 0) {
			if (io->transferred != 0)
				return 0;
			return -EAGAIN;
		}

		if (ready < length)
			length = ready;
	}' '	if (file->f_ops == NULL || file->f_ops->pdirect == NULL)
		return -EINVAL;
	(void)ready;'

# M10: attaches inner file instead of obj_file in vm_object_content_begin.
run_mut M10 src/kern/vm/object-content.c '		if (object->mapping_count != 0 && object->write_file == NULL) {
			obj_file = file;
			if (file_object_file != NULL)
				obj_file = file_object_file(file);
			if (obj_file != NULL) {
				file_ref(obj_file);
				object->write_file = obj_file;
			}
		}' '		if (object->mapping_count != 0 && object->write_file == NULL) {
			obj_file = file;
			file_ref(obj_file);
			object->write_file = obj_file;
		}'

# M11: judges writability using obj_file in object_reference_locked.
run_mut M11 src/kern/vm/object.c '	obj_file = file;
	if (file_object_file != NULL)
		obj_file = file_object_file(file);
	file_flags = file_status_flags_get(file);
	file_writable = file_access_writable(file_flags);
	if (!cache_only &&
	    file_writable &&
	    obj_file != NULL &&
	    obj_file->f_ops != NULL &&
	    obj_file->f_ops->pwrite != NULL &&
	    object->write_file == NULL) {' '	obj_file = file;
	if (file_object_file != NULL)
		obj_file = file_object_file(file);
	file_flags = file_status_flags_get(obj_file);
	file_writable = file_access_writable(file_flags);
	if (!cache_only &&
	    file_writable &&
	    obj_file != NULL &&
	    obj_file->f_ops != NULL &&
	    obj_file->f_ops->pwrite != NULL &&
	    object->write_file == NULL) {'

# M12: disables EAGAIN retry loop in file_readdir for prepared directories.
run_mut M12 src/kern/vfs/file.c '		for (attempt = 0; attempt < FILE_READDIR_PREPARE_ATTEMPTS;
		     attempt++) {' '		for (attempt = 0; attempt < 1U;
		     attempt++) {'

finish
