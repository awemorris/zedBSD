#!/bin/sh
# Mutation suite for tests/syscall-inner-host-test.c and tests/exec-inner-host-test.c.
#
#   sh tests/syscall-inner-host-test-mutations.sh
#
# Applies each targeted defect to a copy of src/kern/syscall.c or
# src/kern/exec/exec.c, builds the matching host test with ASan/UBSan, and
# verifies that the test fails.  Any mutation whose target pattern does not
# match, fails to build, or survives fails the script.
#
# Second-to-last line: "checks: <N>"
# Last line: "syscall-inner-host-test-mutations.sh: PASS" or ": FAIL"
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/syscall-inner-mut.XXXXXX") || exit 1
echo "work directory: $WORK"

total=0
killed=0
failed=0

finish()
{
	echo "checks: $total"
	if [ "$failed" -ne 0 ] || [ "$total" -eq 0 ] || [ "$killed" -ne "$total" ]; then
		echo "syscall-inner-host-test-mutations.sh: FAIL"
		exit 1
	fi
	echo "syscall-inner-host-test-mutations.sh: PASS"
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

for f in src/kern/syscall.c src/kern/exec/exec.c \
    tests/syscall-inner-host-test.c tests/exec-inner-host-test.c; do
	if [ ! -f "$f" ]; then
		echo "missing source: $f"
		failed=1
		finish
	fi
done

SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"

# run_mut ID KIND TARGET_FILE OLD_TEXT NEW_TEXT
# KIND is "syscall" or "exec".
run_mut()
{
	id=$1
	kind=$2
	target=$3
	old_text=$4
	new_text=$5

	total=$((total + 1))
	mdir="$WORK/$id"
	mkdir -p "$mdir" || { failed=1; return; }
	base=$(basename "$target")
	mut_src="$mdir/$base"

	if ! MUT_SRC="$ROOT/$target" MUT_DST="$mut_src" MUT_OLD="$old_text" MUT_NEW="$new_text" \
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

	if [ "$kind" = "syscall" ]; then
		test_src="$ROOT/tests/syscall-inner-host-test.c"
		def="-DSYSCALL_INNER_TEST_SOURCE=\"$mut_src\""
	else
		test_src="$ROOT/tests/exec-inner-host-test.c"
		def="-DEXEC_INNER_TEST_EXEC_SOURCE=\"$mut_src\""
	fi

	if ! timeout 180 "$CC" -std=gnu11 -O1 -g -fPIE -Wall -Wextra \
	    -ffreestanding -nostdinc -isystem "$INC" \
	    -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
	    "$def" -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
	    -ffunction-sections -fdata-sections \
	    $SAN -c "$test_src" -o "$mdir/test.o" >"$mdir/build.log" 2>&1; then
		echo "$id: FAIL (compile error, see $mdir/build.log)"
		failed=1
		return
	fi

	if ! timeout 180 "$CC" $SAN -Wl,--gc-sections \
	    "$mdir/test.o" -o "$mdir/test" >>"$mdir/build.log" 2>&1; then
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

# M1: pins caller pages before calling file_content_enter in syscall_read_prepared.
run_mut M1 syscall src/kern/syscall.c '			content = outer;
			file_ref(content);
			error = file_content_enter(&content, FILE_PREPARE_READ,
						   (off_t)-1, piece);' '			{
				struct uaccess_pin bad_pin;
				content = outer;
				file_ref(content);
				(void)uaccess_pin(address + done, piece, HAL_SPACE_WRITE, &bad_pin);
				error = file_content_enter(&content, FILE_PREPARE_READ,
							   (off_t)-1, piece);
				uaccess_unpin(&bad_pin);
			}'

# M2: pins buffer before file_prepare in sys_getdents_call.
run_mut M2 syscall src/kern/syscall.c '			error = file_prepare(file, FILE_PREPARE_READDIR, 0, 0);
			if (error != 0)
				break;
			error = uaccess_pin(args[1],
					    limit * sizeof(struct dirent_record),
					    HAL_SPACE_WRITE,
					    &output.pin);
			if (error != 0)
				break;' '			error = uaccess_pin(args[1],
					    limit * sizeof(struct dirent_record),
					    HAL_SPACE_WRITE,
					    &output.pin);
			if (error != 0)
				break;
			error = file_prepare(file, FILE_PREPARE_READDIR, 0, 0);
			if (error != 0) {
				uaccess_unpin(&output.pin);
				break;
			}'

# M3: checks f_ops->pwrite == NULL before file_content_enter in sys_mmap_call.
run_mut M3 syscall src/kern/syscall.c '		if (shared && (args[2] & PROT_WRITE) != 0 &&
		    !file_access_writable(outer_flags)) {
			(void)file_close(file);
			return -EACCES;
		}' '		if (shared && (args[2] & PROT_WRITE) != 0 &&
		    (!file_access_writable(outer_flags) ||
		     file->f_ops == NULL || file->f_ops->pwrite == NULL)) {
			(void)file_close(file);
			return -EACCES;
		}'

# M4: retries -EAGAIN even when f_keeper is NULL in syscall_read_prepared.
run_mut M4 syscall src/kern/syscall.c '			piece_result = syscall_read_once(content,
							 address + done,
							 piece,
							 &stop);
			(void)file_close(content);
			if (piece_result != -EAGAIN || !has_keeper)
				break;' '			piece_result = syscall_read_once(content,
							 address + done,
							 piece,
							 &stop);
			(void)file_close(content);
			(void)has_keeper;
			if (piece_result != -EAGAIN)
				break;'

# M5: retries EAGAIN on ordinary directories without prepare in sys_getdents_call.
run_mut M5 syscall src/kern/syscall.c '	if (file->f_ops != NULL && file->f_ops->prepare != NULL) {' '	if (file->f_ops != NULL) {'

# M6: drops 8 MiB prepare chunking in syscall_read_prepared.
run_mut M6 syscall src/kern/syscall.c '	/* Splits requests larger than one prepare chunk when prepare is present. */
	split = outer->f_ops != NULL && outer->f_ops->prepare != NULL;
	done = 0;
	result = 0;
	do {
		if (done > UINTPTR_MAX - address) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = -EFAULT;
			break;
		}

		piece = length - done;
		if (split && piece > SYSCALL_PREPARE_CHUNK)
			piece = SYSCALL_PREPARE_CHUNK;' '	split = 0;
	done = 0;
	result = 0;
	do {
		if (done > UINTPTR_MAX - address) {
			if (done != 0)
				result = (intptr_t)done;
			else
				result = -EFAULT;
			break;
		}

		piece = length - done;
		if (split && piece > SYSCALL_PREPARE_CHUNK)
			piece = SYSCALL_PREPARE_CHUNK;'

# M7: drops 8 MiB prepare chunking in syscall_write_prepared.
run_mut M7 syscall src/kern/syscall.c '		for (attempt = 0U; attempt < SYSCALL_PREPARE_EAGAIN_ATTEMPTS;
		     attempt++) {
			content = outer;
			file_ref(content);
			error = file_content_enter(&content, FILE_PREPARE_WRITE,
						   (off_t)-1, piece);' '		piece = length - done;
		for (attempt = 0U; attempt < SYSCALL_PREPARE_EAGAIN_ATTEMPTS;
		     attempt++) {
			content = outer;
			file_ref(content);
			error = file_content_enter(&content, FILE_PREPARE_WRITE,
						   (off_t)-1, piece);'

# M8: drops 8 MiB prepare chunking in syscall_positional_prepared.
run_mut M8 syscall src/kern/syscall.c '		piece = length - done;
		if (split && piece > SYSCALL_PREPARE_CHUNK)
			piece = SYSCALL_PREPARE_CHUNK;
		piece_offset = offset + (off_t)done;' '		(void)split;
		piece = length - done;
		piece_offset = offset + (off_t)done;'

# M9: drops 8 MiB prepare chunking in syscall_vector_prepared.
run_mut M9 syscall src/kern/syscall.c '	/* Splits requests larger than one prepare chunk when prepare is present. */
	split = outer->f_ops != NULL && outer->f_ops->prepare != NULL;
	done = 0;
	result = 0;
	vec_index = 0;' '	split = 0;
	done = 0;
	result = 0;
	vec_index = 0;'

# M10: removes ESTALE retry in sys_stat_path_call.
run_mut M10 syscall src/kern/syscall.c '				external = syscall_mount_is_external(
				    path.p_mount);
				error = inode_getattr(path.p_inode, &status);' '				external = 0;
				error = inode_getattr(path.p_inode, &status);'

# M11: removes ESTALE retry in sys_truncate_call (!by_fd).
run_mut M11 syscall src/kern/syscall.c '		external = syscall_mount_is_external(path.p_mount);
		inode = path.p_inode;

		/* Truncates a writable regular file under the size limit. */' '		external = 0;
		inode = path.p_inode;

		/* Truncates a writable regular file under the size limit. */'

# M12: removes ESTALE retry in sys_mutation_common.
run_mut M12 syscall src/kern/syscall.c '		if (error == ESTALE && external && post_lookup) {' '		if (0 && error == ESTALE && external && post_lookup) {'

# M13: removes ESTALE retry in sys_chmod_common.
run_mut M13 syscall src/kern/syscall.c '			/* A non-member owner cannot set the set-group-id bit. */
			if (!inode_chmod_allowed(inode, cred)) {' '			external = 0;
			/* A non-member owner cannot set the set-group-id bit. */
			if (!inode_chmod_allowed(inode, cred)) {'

# M14: removes ESTALE retry in sys_chown_common.
run_mut M14 syscall src/kern/syscall.c '			/* Applies the requested ids and clears set-id where required. */
			error = vfs_may_chown(inode, cred, uid, gid);' '			external = 0;
			/* Applies the requested ids and clears set-id where required. */
			error = vfs_may_chown(inode, cred, uid, gid);'

# M15: removes ESTALE retry in sys_utimens_common.
run_mut M15 syscall src/kern/syscall.c '			/* Builds the attribute mask from the two timestamps. */
			error = inode_getattr(inode, &status);' '			external = 0;
			/* Builds the attribute mask from the two timestamps. */
			error = inode_getattr(inode, &status);'

# M16: moves file_content_get before X_OK/MOUNT_NOEXEC checks in exec_target_resolve.
run_mut M16 exec src/kern/exec/exec.c '		/* Checks execute permission and mount noexec before any fetch. */
		error = vfs_access(target->file->f_inode, cred, X_OK);
		if (error == 0 &&
		    target->file->f_path.p_mount != NULL &&
		    (target->file->f_path.p_mount->m_flags & MOUNT_NOEXEC) != 0U)
			error = EACCES;
		if (error != 0)
			goto fail;

		/* Reads outer attributes, retrying ESTALE on path-opened external mounts. */
		error = inode_getattr(target->file->f_inode, &target->status);
		if (error == ESTALE &&
		    provided_file == NULL &&
		    exec_mount_is_external(target->file->f_path.p_mount)) {
			(void)file_close(target->file);
			target->file = NULL;
			if (stale_retries >= EXEC_EXTERNAL_ESTALE_RETRIES) {
				error = ENOENT;
				goto fail;
			}

			stale_retries++;
			continue;
		}

		if (error != 0)
			goto fail;

		stale_retries = 0U;
		if (target->file->f_path.p_mount != NULL)
			target->mount_flags = target->file->f_path.p_mount->m_flags;
		else
			target->mount_flags = 0;

		/* Prepares the full file range and enters the content file before leasing it. */
		error = file_content_get(target->file, FILE_PREPARE_MAP, 0,
					 SIZE_MAX, &target->content);
		if (error != 0)
			goto fail;' '		error = file_content_get(target->file, FILE_PREPARE_MAP, 0,
					 SIZE_MAX, &target->content);
		if (error != 0)
			goto fail;

		error = vfs_access(target->file->f_inode, cred, X_OK);
		if (error == 0 &&
		    target->file->f_path.p_mount != NULL &&
		    (target->file->f_path.p_mount->m_flags & MOUNT_NOEXEC) != 0U)
			error = EACCES;
		if (error != 0)
			goto fail;

		error = inode_getattr(target->file->f_inode, &target->status);
		if (error != 0)
			goto fail;
		if (target->file->f_path.p_mount != NULL)
			target->mount_flags = target->file->f_path.p_mount->m_flags;
		else
			target->mount_flags = 0;'

# M17: calls file_content_get after taking the lease in exec_target_resolve.
run_mut M17 exec src/kern/exec/exec.c '		/* Prepares the full file range and enters the content file before leasing it. */
		error = file_content_get(target->file, FILE_PREPARE_MAP, 0,
					 SIZE_MAX, &target->content);
		if (error != 0)
			goto fail;

		/* Leases the content file for stable header and ELF reads. */
		error = file_exec_snapshot_begin(target->content,
						 &target->lease);
		if (error != 0)
			goto fail;' '		error = file_exec_snapshot_begin(target->file,
						 &target->lease);
		if (error != 0)
			goto fail;
		error = file_content_get(target->file, FILE_PREPARE_MAP, 0,
					 SIZE_MAX, &target->content);
		if (error != 0)
			goto fail;'

# M18: removes interpreter_file->f_inner != NULL check in load_executable.
run_mut M18 exec src/kern/exec/exec.c '		if (interpreter_file->f_inner != NULL ||
		    exec_mount_is_external(interpreter_file->f_path.p_mount))
			error = EACCES;' '		if (exec_mount_is_external(interpreter_file->f_path.p_mount))
			error = EACCES;'

# M19: removes lease->content_inode ELOOP check in load_executable.
run_mut M19 exec src/kern/exec/exec.c '		if (interpreter_file->f_inode == file->f_inode ||
		    (lease->io_inode != NULL &&
		     interpreter_file->f_inode == lease->io_inode) ||
		    (lease->content_inode != NULL &&
		     file_vm_inode(interpreter_file) == lease->content_inode))
			error = ELOOP;' '		if (interpreter_file->f_inode == file->f_inode ||
		    (lease->io_inode != NULL &&
		     interpreter_file->f_inode == lease->io_inode))
			error = ELOOP;'

# M20: removes lease->io_inode ELOOP check in load_executable.
run_mut M20 exec src/kern/exec/exec.c '		if (interpreter_file->f_inode == file->f_inode ||
		    (lease->io_inode != NULL &&
		     interpreter_file->f_inode == lease->io_inode) ||
		    (lease->content_inode != NULL &&
		     file_vm_inode(interpreter_file) == lease->content_inode))
			error = ELOOP;' '		if (interpreter_file->f_inode == file->f_inode)
			error = ELOOP;'

# M21: opens #! interpreter before ending script lease in exec_target_resolve.
run_mut M21 exec src/kern/exec/exec.c '		/* Releases the script'\''s lease, content, and file before opening its interpreter. */
		file_content_lease_end(&target->lease);
		if (target->content != NULL) {
			(void)file_close(target->content);
			target->content = NULL;
		}

		if (target->file != NULL) {
			(void)file_close(target->file);
			target->file = NULL;
		}

		kern_strcpy(paths[path_count++], shebang.interpreter);
		target->script_depth++;
		stale_retries = 0U;' '		{
			struct file *early_interp = NULL;
			error = file_open_exec_image(cwdi, shebang.interpreter, &early_interp);
			if (error != 0)
				goto fail;
			file_content_lease_end(&target->lease);
			if (target->content != NULL) {
				(void)file_close(target->content);
				target->content = NULL;
			}
			if (target->file != NULL)
				(void)file_close(target->file);
			target->file = early_interp;
			kern_strcpy(paths[path_count++], shebang.interpreter);
			target->script_depth++;
			stale_retries = 0U;
		}'

# M22: forgets to restore external_wait_refused after PT_INTERP open.
run_mut M22 exec src/kern/exec/exec.c '	/* Restores the caller'\''s external-wait policy right after the open. */
	if (thread != NULL)
		thread->external_wait_refused = saved_wait_refused;' '	(void)saved_wait_refused;'

# M23: removes ESTALE retry in exec_target_resolve.
run_mut M23 exec src/kern/exec/exec.c '		if (error == ESTALE &&
		    provided_file == NULL &&
		    exec_mount_is_external(target->file->f_path.p_mount)) {' '		if (0 && error == ESTALE &&
		    provided_file == NULL &&
		    exec_mount_is_external(target->file->f_path.p_mount)) {'

finish
