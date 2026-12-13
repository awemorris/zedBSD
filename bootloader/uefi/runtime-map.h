/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plan that gives the firmware's runtime ranges their kernel addresses.
 */

#ifndef KERN_BOOTLOADER_UEFI_RUNTIME_MAP_H
#define KERN_BOOTLOADER_UEFI_RUNTIME_MAP_H

#include "include/uefi.h"
#include "bootloader/include/amd64-handoff.h"

/*
 * The outcome of planning the runtime window.
 *
 * Every value other than ZBL_UEFI_RUNTIME_OK is a reason the runtime
 * services cannot be moved, and equals the ZBL6_UEFI_RUNTIME_STATUS_* code
 * the loader leaves in the handoff.
 */
enum zbl_uefi_runtime_result {
	ZBL_UEFI_RUNTIME_OK = 0,
	ZBL_UEFI_RUNTIME_DESCRIPTOR_SIZE = ZBL6_UEFI_RUNTIME_STATUS_DESCRIPTOR_SIZE,
	ZBL_UEFI_RUNTIME_WINDOW = ZBL6_UEFI_RUNTIME_STATUS_WINDOW,
	ZBL_UEFI_RUNTIME_COPY = ZBL6_UEFI_RUNTIME_STATUS_COPY,
	ZBL_UEFI_RUNTIME_NONE = ZBL6_UEFI_RUNTIME_STATUS_NO_RANGES,
	ZBL_UEFI_RUNTIME_ARGUMENT = ZBL6_UEFI_RUNTIME_STATUS_ARGUMENT,
};

enum zbl_uefi_runtime_result
zbl_uefi_runtime_plan(
	const void *map,
	UINTN map_size,
	UINTN descriptor_size,
	uint8_t *copies,
	UINTN copies_capacity,
	uint64_t window_size,
	uint32_t *count,
	UINTN *copied_bytes,
	uint64_t *needed_bytes);

UINT32
zbl_uefi_runtime_mib(
	uint64_t bytes);

UINTN
zbl_uefi_runtime_message(
	uint32_t status,
	uint64_t window_size,
	char *text,
	UINTN capacity);

#endif
