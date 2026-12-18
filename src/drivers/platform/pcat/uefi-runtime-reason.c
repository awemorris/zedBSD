/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Why the kernel has no UEFI runtime services, as a sentence.
 *
 * The loader leaves a status for the runtime services in the boot handoff,
 * and the HAL adds why it dropped services the loader had moved.  The codes
 * are the loader's (the same numbers as its own message for them).
 */

#include <stddef.h>
#include <stdint.h>

#include "uefi-runtime-reason.h"

/* The loader's reasons, the low eight bits of its status. */
#define LOADER_DESCRIPTOR_SIZE	1U
#define LOADER_NO_SERVICES	2U
#define LOADER_WINDOW		3U
#define LOADER_COPY		4U
#define LOADER_NO_RANGES	5U
#define LOADER_REFUSED		6U
#define LOADER_ARGUMENT		7U
#define LOADER_PAGE_TABLE	8U
#define LOADER_DISABLED		9U

/* The loader's page table build results, the detail of its page table status. */
#define PAGES_LA57		1U
#define PAGES_POOL		2U
#define PAGES_ARGUMENT		4U

static size_t append_text(char *text, size_t capacity, size_t used, const char *string);
static size_t append_decimal(char *text, size_t capacity, size_t used, uint64_t value);

/*
 * Writes the sentence for a "uefi.runtime-status" word.
 */
size_t
drv_pcat_uefi_runtime_reason(
	uint64_t status,
	char *text,
	size_t capacity)
{
	size_t used;
	uint32_t loader;
	uint32_t code;
	uint32_t detail;
	uint32_t hal;

	/* Leaves a buffer with no room untouched. */
	if (text == NULL || capacity == 0)
		return 0;
	text[0] = '\0';

	/* A boot with no runtime part (a BIOS boot, a loader that does not move them) has no reason. */
	if ((status & UEFI_RUNTIME_STATUS_PRESENT) == 0)
		return append_text(text, capacity, 0, "the boot handed over no runtime services");

	/* Splits the loader's status and the HAL's reason. */
	loader = (uint32_t)status;
	code = loader & 0xffU;
	detail = loader >> 8;
	hal = (uint32_t)(status >> UEFI_RUNTIME_STATUS_HAL_SHIFT) & 0xffU;

	/* Starts with where the reason lies. */
	if (code == 0 && hal == 0)
		return append_text(text, capacity, 0, "the boot handed over no system table");
	if (code == 0) {
		used = append_text(text, capacity, 0, "the HAL dropped the runtime services the loader moved: ");
		if (hal == UEFI_RUNTIME_HAL_ENVELOPE)
			used = append_text(text, capacity, used, "the handoff record was not usable");
		else if (hal == UEFI_RUNTIME_HAL_DESCRIPTORS)
			used = append_text(text, capacity, used, "the runtime ranges were not usable");
		else {
			used = append_text(text, capacity, used, "reason ");
			used = append_decimal(text, capacity, used, hal);
		}
		return used;
	}
	used = append_text(text, capacity, 0, "the loader kept the runtime services where they were: ");

	/* Says what the loader's reason is. */
	switch (code) {
	case LOADER_DESCRIPTOR_SIZE:
		used = append_text(text, capacity, used, "the memory descriptor size is not usable");
		break;
	case LOADER_NO_SERVICES:
		used = append_text(text, capacity, used, "the firmware's services are missing");
		break;
	case LOADER_WINDOW:
		used = append_text(text, capacity, used, "the runtime window is too small, the ranges need ");
		used = append_decimal(text, capacity, used, detail);
		used = append_text(text, capacity, used, " MiB");
		break;
	case LOADER_COPY:
		used = append_text(text, capacity, used, "the descriptor copy is too small");
		break;
	case LOADER_NO_RANGES:
		used = append_text(text, capacity, used, "the firmware has no runtime ranges");
		break;
	case LOADER_REFUSED:
		used = append_text(text, capacity, used, "the firmware refused SetVirtualAddressMap, EFI error ");
		used = append_decimal(text, capacity, used, detail);
		break;
	case LOADER_ARGUMENT:
		used = append_text(text, capacity, used, "the runtime map was not usable");
		break;
	case LOADER_PAGE_TABLE:
		used = append_text(text, capacity, used, "the temporary page table was not built, ");
		if (detail == PAGES_LA57)
			used = append_text(text, capacity, used, "five-level paging is on");
		else if (detail == PAGES_POOL)
			used = append_text(text, capacity, used, "the page pool is too small");
		else if (detail == PAGES_ARGUMENT)
			used = append_text(text, capacity, used, "its arguments were not usable");
		else {
			used = append_text(text, capacity, used, "reason ");
			used = append_decimal(text, capacity, used, detail);
		}
		break;
	case LOADER_DISABLED:
		used = append_text(text, capacity, used, "uefi-runtime=off was given");
		break;
	default:
		used = append_text(text, capacity, used, "reason ");
		used = append_decimal(text, capacity, used, code);
		break;
	}
	return used;
}

/* Appends a string, truncating at the capacity less the terminator. */
static size_t
append_text(
	char *text,
	size_t capacity,
	size_t used,
	const char *string)
{
	/* Copies while there is room, then terminates. */
	while (*string != '\0' && used + 1U < capacity) {
		text[used] = *string;
		used++;
		string++;
	}
	text[used] = '\0';
	return used;
}

/* Appends a decimal number. */
static size_t
append_decimal(
	char *text,
	size_t capacity,
	size_t used,
	uint64_t value)
{
	char digits[24];
	size_t length;

	/* Splits the number into digits, last first. */
	length = 0;
	do {
		digits[length] = (char)('0' + value % 10U);
		length++;
		value /= 10U;
	} while (value != 0);

	/* Appends them in order. */
	while (length != 0 && used + 1U < capacity) {
		length--;
		text[used] = digits[length];
		used++;
	}
	text[used] = '\0';
	return used;
}
