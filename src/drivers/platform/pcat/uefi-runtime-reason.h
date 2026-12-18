/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Why the kernel has no UEFI runtime services, as a sentence.
 */

#ifndef KERN_DRIVERS_PLATFORM_PCAT_UEFI_RUNTIME_REASON_H
#define KERN_DRIVERS_PLATFORM_PCAT_UEFI_RUNTIME_REASON_H

#include <stddef.h>
#include <stdint.h>

/*
 * The layout of the "uefi.runtime-status" word the boot hands over.
 *
 * The low 32 bits are the loader's status: the low eight bits say why it
 * left the firmware's runtime services where they were, the upper 24 bits
 * are what the reason adds (the MiB the ranges need, the firmware's status
 * for a refusal, the page table build result).  Bits 32 to 39 say why the
 * HAL dropped runtime services the loader had moved.  The top bit says the
 * boot carried a runtime part at all.
 */
#define UEFI_RUNTIME_STATUS_PRESENT		(1ULL << 63)
#define UEFI_RUNTIME_STATUS_HAL_SHIFT		32U
#define UEFI_RUNTIME_HAL_ENVELOPE		1U
#define UEFI_RUNTIME_HAL_DESCRIPTORS		2U

/*
 * Writes the sentence for a "uefi.runtime-status" word, without a line end.
 *
 * Returns the length written, not counting the terminator; the text is cut
 * to capacity and always ends with a terminator when capacity is not zero.
 */
size_t drv_pcat_uefi_runtime_reason(uint64_t status, char *text, size_t capacity);

#endif
