#!/bin/sh
# Mutation suite for tests/vfs-external-host-test.c.
#
#   sh tests/vfs-external-host-test-mutations.sh
#
# Applies each targeted defect to a copy of the affected kernel source,
# recompiles only that unit against pre-built baseline objects, and verifies
# that the host test fails (including crash or ThreadSanitizer race detection).
# Any mutation whose target pattern does not match, fails to build, or
# survives fails the script.
#
# Second-to-last line: "checks: <N>"
# Last line: "vfs-external-host-test-mutations.sh: PASS" or ": FAIL"
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/vfs-external-mut.XXXXXX") || exit 1
echo "work directory: $WORK"

total=0
killed=0
failed=0

finish()
{
	echo "checks: $total"
	if [ "$failed" -ne 0 ] || [ "$total" -eq 0 ] || [ "$killed" -ne "$total" ]; then
		echo "vfs-external-host-test-mutations.sh: FAIL"
		exit 1
	fi
	echo "vfs-external-host-test-mutations.sh: PASS"
	exit 0
}

# Chooses clang when available so both ASan+UBSan and TSan are supported.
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

SOURCES="tests/vfs-external-host-test.c src/kern/vfs/mount.c src/kern/vfs/inode.c src/kern/vfs/namei.c src/kern/vfs/file.c src/kern/proc/cred.c src/kern/fs/overlayfs.c src/kern/vfs/namecache.c src/kern/vfs/path-buffer.c src/kern/vfs/cwdinfo.c"

for f in $SOURCES tests/vfs-external-host-stubs.c; do
	if [ ! -f "$f" ]; then
		echo "missing source: $f"
		failed=1
		finish
	fi
done

# Pre-builds unmutated baseline objects for both ASan+UBSan and TSan.
build_base()
{
	mode=$1
	san=$2
	dir="$WORK/base-$mode"
	mkdir -p "$dir" || return 1

	objs=
	for src in $SOURCES; do
		base=$(basename "$src" .c)
		obj="$dir/$base.o"
		if ! timeout 180 "$CC" -std=gnu11 -O1 -g -fPIE -Wall -Wextra \
		    -ffreestanding -nostdinc -isystem "$INC" \
		    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
		    -Iinclude -Iinclude/libc -Isrc \
		    -ffunction-sections -fdata-sections \
		    $san -c "$src" -o "$obj" >>"$dir/build.log" 2>&1; then
			echo "base-$mode: FAIL compile $src (see $dir/build.log)"
			return 1
		fi
		objs="$objs $obj"
	done

	if ! timeout 180 "$CC" -std=c11 -O1 -g -fPIE -Wall -Wextra \
	    $san -pthread -c tests/vfs-external-host-stubs.c \
	    -o "$dir/stubs.o" >>"$dir/build.log" 2>&1; then
		echo "base-$mode: FAIL compile stubs (see $dir/build.log)"
		return 1
	fi

	if ! timeout 180 "$CC" $san -pthread -Wl,--gc-sections \
	    $objs "$dir/stubs.o" -o "$dir/test" >>"$dir/build.log" 2>&1; then
		echo "base-$mode: FAIL link (see $dir/build.log)"
		return 1
	fi

	if ! timeout 120 "$dir/test" >"$dir/run.log" 2>&1 </dev/null; then
		echo "base-$mode: FAIL baseline run (see $dir/run.log)"
		return 1
	fi
	if grep -q 'WARNING: ThreadSanitizer' "$dir/run.log"; then
		echo "base-$mode: FAIL baseline TSan warning (see $dir/run.log)"
		return 1
	fi
	return 0
}

if ! build_base asan "-fsanitize=address,undefined -fno-sanitize-recover=undefined"; then
	failed=1
	finish
fi
if ! build_base tsan "-fsanitize=thread"; then
	failed=1
	finish
fi

# mutate ID MODE SRC_REL PERL_EXPR
mutate()
{
	id=$1
	mode=$2
	src_rel=$3
	expr=$4
	total=$((total + 1))

	if [ "$mode" = "tsan" ]; then
		san="-fsanitize=thread"
		base_dir="$WORK/base-tsan"
	else
		san="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
		base_dir="$WORK/base-asan"
	fi

	mdir="$WORK/$id"
	mkdir -p "$mdir" || { failed=1; return; }
	base=$(basename "$src_rel" .c)
	copy="$mdir/$base.c"
	cp "$ROOT/$src_rel" "$copy" || { failed=1; return; }

	perl -0pi -e "$expr" "$copy"
	if cmp -s "$ROOT/$src_rel" "$copy"; then
		echo "$id: NOT APPLIED ($src_rel)"
		failed=1
		return
	fi

	src_dir=$(dirname "$ROOT/$src_rel")
	if ! timeout 180 "$CC" -std=gnu11 -O1 -g -fPIE -Wall -Wextra \
	    -ffreestanding -nostdinc -isystem "$INC" \
	    -DKERN_UAPI_NATIVE -DKERN_STORAGE_HOST_TEST \
	    -I"$src_dir" -Iinclude -Iinclude/libc -Isrc \
	    -ffunction-sections -fdata-sections \
	    $san -c "$copy" -o "$mdir/$base.o" >"$mdir/build.log" 2>&1; then
		echo "$id: DID NOT BUILD (see $mdir/build.log)"
		failed=1
		return
	fi

	link_objs="$mdir/$base.o $base_dir/stubs.o"
	for s in $SOURCES; do
		sb=$(basename "$s" .c)
		if [ "$sb" != "$base" ]; then
			link_objs="$link_objs $base_dir/$sb.o"
		fi
	done

	if ! timeout 180 "$CC" $san -pthread -Wl,--gc-sections \
	    $link_objs -o "$mdir/test" >>"$mdir/build.log" 2>&1; then
		echo "$id: DID NOT LINK (see $mdir/build.log)"
		failed=1
		return
	fi

	if timeout 60 "$mdir/test" >"$mdir/run.log" 2>&1 </dev/null; then
		if grep -q 'WARNING: ThreadSanitizer' "$mdir/run.log"; then
			echo "$id: KILLED (TSan warning)"
			killed=$((killed + 1))
		else
			echo "$id: SURVIVED (see $mdir/run.log)"
			failed=1
		fi
	else
		reason=$(grep -m1 -E '^FAIL|ERROR|WARNING: ThreadSanitizer|runtime error' "$mdir/run.log" || echo "crashed/exited nonzero")
		echo "$id: KILLED ($reason)"
		killed=$((killed + 1))
	fi
}

# Revert inode_dir_changed CAS loop to load + store.
mutate dirseq_cas asan src/kern/vfs/inode.c \
	's/sequence = atomic_u64_load_acquire\(&inode->i_dirseq\);\n\tfor \(;;\) \{\n\t\tif \(sequence == UINT64_MAX\) \{\n\t\t\tnamecache_purge_inode\(inode\);\n\t\t\tnext = 1U;\n\t\t\} else \{\n\t\t\tnext = sequence \+ 1U;\n\t\t\}\n\n\t\texchanged = atomic_u64_compare_exchange\(&inode->i_dirseq,\n\t\t\t\t\t\t\t&sequence,\n\t\t\t\t\t\t\tnext\);\n\t\tif \(exchanged\)\n\t\t\tbreak;\n\t\}/sequence = atomic_u64_load_acquire(\&inode->i_dirseq);\n\tif (sequence == UINT64_MAX) {\n\t\tnamecache_purge_inode(inode);\n\t\tnext = 1U;\n\t} else {\n\t\tnext = sequence + 1U;\n\t}\n\tatomic_u64_store_release(\&inode->i_dirseq, next);\n\t(void)exchanged;/s'

# Revert find_child_name i_dirseq loads to plain loads (caught by TSan).
mutate dirseq_load tsan src/kern/vfs/namei.c \
	's/atomic_u64_load_acquire\(&parent->p_inode->i_dirseq\)/parent->p_inode->i_dirseq/g'

# Drop NULL check in mount_vfs_transaction_enter (crashes on external mount).
mutate gate_null asan src/kern/vfs/mount.c \
	's/if \(mountp != NULL && mountp->m_vfs_transaction_lock != NULL\)\n\t\tmutex_lock\(mountp->m_vfs_transaction_lock\);/if (mountp != NULL)\n\t\tmutex_lock(mountp->m_vfs_transaction_lock);/s'

# Move EXTERNAL check in mount_at_target after namespace_gate_join.
mutate mount_target_gate asan src/kern/vfs/mount.c \
	's/\/\* Refuses mounting under an external filesystem before taking the gate\. \*\/\n\texternal = mount_is_external\(directory->p_mount\);\n\tif \(external\)\n\t\treturn EOPNOTSUPP;\n\texternal = mount_is_external\(directory->p_inode->i_mount\);\n\tif \(external\)\n\t\treturn EOPNOTSUPP;\n\n\t\/\* Allocates a slot before reserving its name under the transaction\. \*\/\n\tmountp = mount_alloc\(\);\n\tif \(mountp == NULL\)\n\t\treturn ENOSPC;\n\tentered = namespace_gate_join\(\);/mountp = mount_alloc();\n\tif (mountp == NULL)\n\t\treturn ENOSPC;\n\tentered = namespace_gate_join();\n\texternal = mount_is_external(directory->p_mount);\n\tif (!external)\n\t\texternal = mount_is_external(directory->p_inode->i_mount);\n\tif (external) {\n\t\tif (entered)\n\t\t\tnamespace_gate_leave();\n\t\tmount_free(mountp);\n\t\treturn EOPNOTSUPP;\n\t}/s'

# Move EXTERNAL check in mount_bind_at after namespace_gate_join.
mutate mount_bind_gate asan src/kern/vfs/mount.c \
	's/\/\* Refuses binding from or onto an external filesystem before taking the gate\. \*\/\n\texternal = mount_is_external\(source->p_mount\);\n\tif \(external\)\n\t\treturn EOPNOTSUPP;\n\texternal = mount_is_external\(source->p_inode->i_mount\);\n\tif \(external\)\n\t\treturn EOPNOTSUPP;\n\texternal = mount_is_external\(directory->p_mount\);\n\tif \(external\)\n\t\treturn EOPNOTSUPP;\n\texternal = mount_is_external\(directory->p_inode->i_mount\);\n\tif \(external\)\n\t\treturn EOPNOTSUPP;\n\n\t\/\* Fills a slot that shares the source mount'\''s type, flags, and transaction lock\. \*\/\n\tmountp = mount_alloc\(\);\n\tif \(mountp == NULL\)\n\t\treturn ENOSPC;\n\tentered = namespace_gate_join\(\);/mountp = mount_alloc();\n\tif (mountp == NULL)\n\t\treturn ENOSPC;\n\tentered = namespace_gate_join();\n\texternal = mount_is_external(source->p_mount);\n\tif (!external)\n\t\texternal = mount_is_external(source->p_inode->i_mount);\n\tif (!external)\n\t\texternal = mount_is_external(directory->p_mount);\n\tif (!external)\n\t\texternal = mount_is_external(directory->p_inode->i_mount);\n\tif (external) {\n\t\tif (entered)\n\t\t\tnamespace_gate_leave();\n\t\tmount_free(mountp);\n\t\treturn EOPNOTSUPP;\n\t}/s'

# Remove pre-gate overlay_layers_supported check in overlay_mount_at.
mutate overlay_mount_gate asan src/kern/fs/overlayfs.c \
	's/supported = overlay_layers_supported\(args\);\n\tif \(!supported\)\n\t\treturn EOPNOTSUPP;/supported = 1;\n\t(void)supported;/s'

# Call fs_chdir_path in mount_external (breaks mode 0400/0000).
mutate mount_external_chdir asan src/kern/vfs/mount.c \
	's/path_set\(&context\.cwd, directory->p_mount, directory->p_inode\);\n\tmount_release\(root\);/path_set(\&context.cwd, directory->p_mount, directory->p_inode);\n\tmount_release(root);\n\terror = fs_chdir_path(\&context, directory);\n\tif (error != 0) {\n\t\tpath_release(\&context.cwd);\n\t\tpath_release(\&context.root);\n\t\tkern_path_buffer_put(canonical);\n\t\treturn error;\n\t}/s'

# Remove EXTERNAL skip in inode_touch (caught by sentinel check and TSan).
mutate inode_touch_skip tsan src/kern/vfs/inode.c \
	's/external = inode_is_external\(inode\);\n\tif \(external\)\n\t\treturn;/external = 0;\n\t(void)external;/s'

# Disable ESTALE retry in namei_path_create_at.
mutate namei_estale asan src/kern/vfs/namei.c \
	's/if \(error == ESTALE && external_stale != 0\)/if (0 \&\& error == ESTALE \&\& external_stale != 0)/'

# Disable ESTALE retry in file_openat_common (O_TRUNC and f_ops->open).
mutate open_estale asan src/kern/vfs/file.c \
	's/if \(error == ESTALE && external_mount != 0\)/if (0 \&\& error == ESTALE \&\& external_mount != 0)/g'

# Disable ESTALE retry in file_openat_once (file_open_lookup_or_create).
mutate create_estale asan src/kern/vfs/file.c \
	's/if \(error == ESTALE && external_stale != 0\)\n\t\t\t\*external_stale_out = 1;/if (0 \&\& error == ESTALE \&\& external_stale != 0)\n\t\t\t*external_stale_out = 1;/s'

# Move filesystem_type->access after cred_is_superuser check.
mutate access_after_root asan src/kern/proc/cred.c \
	's/\/\* Lets a filesystem enforce mount-wide access policy before all other rules\. \*\/\n\tif \(inode->i_mount != NULL &&\n\t    inode->i_mount->m_type != NULL &&\n\t    inode->i_mount->m_type->access != NULL\) \{\n\t\terror = inode->i_mount->m_type->access\(inode, cred, requested\);\n\t\tif \(error != 0\)\n\t\t\treturn error;\n\t\}\n\n\t\/\* Existence needs no permission\. \*\/\n\tif \(requested == F_OK\)\n\t\treturn 0;\n\n\t\/\* The superuser is refused only execution of a non-executable file\. \*\/\n\tif \(cred_is_superuser\(cred\)\) \{\n\t\tif \(\(requested & X_OK\) != 0 &&\n\t\t    inode->i_type == INODE_REG &&\n\t\t    \(inode->i_mode & 0111U\) == 0\)\n\t\t\treturn EACCES;\n\t\treturn 0;\n\t\}/if (requested == F_OK)\n\t\treturn 0;\n\tif (cred_is_superuser(cred)) {\n\t\tif ((requested \& X_OK) != 0 \&\&\n\t\t    inode->i_type == INODE_REG \&\&\n\t\t    (inode->i_mode \& 0111U) == 0)\n\t\t\treturn EACCES;\n\t\treturn 0;\n\t}\n\tif (inode->i_mount != NULL \&\&\n\t    inode->i_mount->m_type != NULL \&\&\n\t    inode->i_mount->m_type->access != NULL) {\n\t\terror = inode->i_mount->m_type->access(inode, cred, requested);\n\t\tif (error != 0)\n\t\t\treturn error;\n\t}/s'

# Omit mount_ref(target) in mount_unmount_external.
mutate unmount_ref asan src/kern/vfs/mount.c \
	's/target = mountp;\n\t\tmount_ref\(target\);/target = mountp;/s'

finish
