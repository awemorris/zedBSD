#!/bin/sh
# Mutation check of tests/gpu-mmap-admission-host-test.c.
#
#   sh tests/gpu-mmap-admission-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/drivers/gpu/gpu.c; the
# test, built against the copy, must FAIL.  Prints `mmN: KILLED` or `mmN:
# SURVIVED` and a last line with the count; exits 1 if any mutation survived
# or did not apply.  The unmutated source must PASS first.  The tree's source
# is not changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
SRC=$ROOT/src/drivers/gpu/gpu.c
WORK=${1:-${TMPDIR:-$ROOT/build/tmp}/gpu-mmap-admission-mut}
CC=${CC:-clang}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
survived=0
n=0

# build_run NAME SOURCE: builds the test against SOURCE and runs it.
build_run() {
	"$CC" -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
		-isystem "$("$CC" -print-resource-dir)/include" -DKERN_UAPI_NATIVE \
		-DHAL_ARCH_X86_64 \
		-DGPU_MMAP_ADMISSION_TEST_SOURCE="\"$2\"" -I"$ROOT/include" \
		-I"$ROOT/include/libc" -I"$ROOT/src" -I"$ROOT/src/drivers/gpu" \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-no-pie -Wl,--unresolved-symbols=ignore-all \
		"$ROOT/tests/gpu-mmap-admission-host-test.c" -o "$WORK/$1" \
		>"$WORK/$1.log" 2>&1 || return 2
	ASAN_OPTIONS=detect_leaks=1 timeout 60 "$WORK/$1" >>"$WORK/$1.log" 2>&1 && return 0
	return 1
}

# mutate ID OLD NEW: replaces the unique OLD (an exact string) with NEW in a
# copy and runs the test.
mutate() {
	id=$1
	n=$((n + 1))
	if ! OLD=$2 NEW=$3 SRC=$SRC OUT=$WORK/$id.c /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
old = os.environ["OLD"]
if s.count(old) != 1:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(old, os.environ["NEW"], 1))
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	build_run "$id" "$WORK/$id.c"
	case $? in
	0)
		echo "$id: SURVIVED"
		survived=$((survived + 1))
		;;
	1)
		if grep -q '^FAIL ' "$WORK/$id.log"; then
			echo "$id: KILLED ($(grep -m1 '^FAIL ' "$WORK/$id.log"))"
		else
			echo "$id: FAILED WITHOUT A CHECK"
			survived=$((survived + 1))
		fi
		;;
	*)
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
		;;
	esac
}

build_run base "$SRC" || { echo "unmutated source fails"; cat "$WORK/base.log"; exit 1; }

# mm1: put gpu_session_enter back in gpu_mmap.
mutate mm1 '	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = gpu_session_error_locked(session);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Refuses mappings once the device is withdrawn or the open has failed. */
	if (error != 0)
		return error;' '	error = gpu_session_enter(session);
	if (error != 0)
		return error;
	gpu_session_leave(session);'

# mm2: omit the second mapping_count check under table_lock in gpu_destroy_ioctl.
mutate mm2 '	/* A concurrent gpu_mmap may have taken a hold before or during the pin wait. */
	mapping_count = atomic_raw_load_acquire(&resource->mapping_count);
	if (mapping_count != 0U) {
		spin_unlock_irqrestore(&session->table_lock, irq);
		return EBUSY;
	}' '	/* Mutation: omit the second mapping_count check under table_lock. */'

# mm3: omit gpu_mapping_release after vm_device_create fails.
mutate mm3 '	if (error != 0) {
		gpu_mapping_release(resource);
		return error;
	}' '	if (error != 0)
		return error;'

# mm4: call vm_device_create while still holding table_lock.
mutate mm4 '	(void)atomic_raw_fetch_add_relaxed(&resource->mapping_count, 1U);
	view = resource->mapping;

	spin_unlock_irqrestore(&session->table_lock, irq);

	/* Translates the resource'\''s backend memory attributes for the VM layer. */
	attributes = 0U;
	if ((view.attributes & DRV_GPU_MAPPING_DEVICE) != 0)
		attributes = VM_DEVICE_MMIO;

	/* Device memory the backend asked to write-combine keeps that policy in the user translation. */
	if ((view.attributes & DRV_GPU_MAPPING_WRITE_COMBINE) != 0)
		attributes |= VM_DEVICE_WRITE_COMBINE;

	/* Normal uncached RAM keeps the backend'\''s cache policy in every user translation. */
	if ((view.attributes & DRV_GPU_MAPPING_UNCACHED_RAM) != 0)
		attributes = VM_DEVICE_UNCACHED_RAM;

	/*
	 * The mapping stays with the process that made it.  A forked child
	 * would otherwise keep the resource mapped until it execs, and this
	 * session could not destroy the resource in the meantime.
	 */
	attributes |= VM_DEVICE_NO_FORK;

	/* A successful VM owner consumes the release callback and independently retains the file. */
	error = vm_device_create(
		file,
		view.physical + displacement,
		(uint8_t *)view.address + (size_t)displacement,
		bytes,
		attributes,
		maximum,
		gpu_mapping_release,
		resource,
		result);' '	(void)atomic_raw_fetch_add_relaxed(&resource->mapping_count, 1U);
	view = resource->mapping;

	attributes = 0U;
	if ((view.attributes & DRV_GPU_MAPPING_DEVICE) != 0)
		attributes = VM_DEVICE_MMIO;
	if ((view.attributes & DRV_GPU_MAPPING_WRITE_COMBINE) != 0)
		attributes |= VM_DEVICE_WRITE_COMBINE;
	if ((view.attributes & DRV_GPU_MAPPING_UNCACHED_RAM) != 0)
		attributes = VM_DEVICE_UNCACHED_RAM;
	attributes |= VM_DEVICE_NO_FORK;

	error = vm_device_create(
		file,
		view.physical + displacement,
		(uint8_t *)view.address + (size_t)displacement,
		bytes,
		attributes,
		maximum,
		gpu_mapping_release,
		resource,
		result);
	spin_unlock_irqrestore(&session->table_lock, irq);'

# mm5: omit the device/session health check in gpu_mmap.
mutate mm5 '	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = gpu_session_error_locked(session);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Refuses mappings once the device is withdrawn or the open has failed. */
	if (error != 0)
		return error;' '	/* Mutation: omit the device and session health check. */'

# mm6: increment mapping_count after releasing table_lock.
mutate mm6 '	(void)atomic_raw_fetch_add_relaxed(&resource->mapping_count, 1U);
	view = resource->mapping;

	spin_unlock_irqrestore(&session->table_lock, irq);' '	view = resource->mapping;

	spin_unlock_irqrestore(&session->table_lock, irq);
	(void)atomic_raw_fetch_add_relaxed(&resource->mapping_count, 1U);'

# mm7: ignore device->online and inspect only device->error and session->error.
mutate mm7 '	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = gpu_session_error_locked(session);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Refuses mappings once the device is withdrawn or the open has failed. */' '	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = session->device->error;
	if (error == 0)
		error = session->error;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Refuses mappings once the device is withdrawn or the open has failed. */'

# mm8: omit table_lock around token publication in gpu_map_ioctl.
mutate mm8 '		irq = spin_lock_irqsave(&session->table_lock);

		resource->mapping = view;
		resource->mapping_offset = offset;
		session->next_mapping_offset = offset + view.bytes;

		spin_unlock_irqrestore(&session->table_lock, irq);' '		(void)irq;
		resource->mapping = view;
		resource->mapping_offset = offset;
		session->next_mapping_offset = offset + view.bytes;'

echo "survived: $survived of $n"
[ "$survived" -eq 0 ]
