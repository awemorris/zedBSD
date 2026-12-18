/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plan that gives the firmware's runtime ranges their kernel addresses.
 *
 * Every range that carries the runtime attribute is passed to
 * SetVirtualAddressMap, whatever its type: the firmware asks for its device
 * ranges, such as the PCIe configuration space and its flash, to be mapped
 * too.  The ranges take consecutive parts of the window in map order, so
 * ranges that touch in physical memory touch in the window and keep one
 * offset between the two, as the firmware's relocation of an image expects.
 *
 * SetVirtualAddressMap is called on a page table that holds both the
 * firmware's one-to-one map and the new addresses (see runtime-pages.c):
 * x86 firmware may touch the new addresses while it is still converting
 * its pointers, and Linux calls it with both mapped.
 *
 * Procedure referenced: Linux 7.2 arch/x86/platform/efi/efi_64.c
 * (efi_map_region) and arch/x86/platform/efi/efi.c
 * (__efi_enter_virtual_mode), which map each runtime range at its physical
 * and its new address before the one SetVirtualAddressMap call.
 *
 * Values referenced: UEFI Specification 2.10, 7.2 (GetMemoryMap, the
 * runtime attribute and EfiMemoryMappedIO) and 8.4 (SetVirtualAddressMap
 * takes the descriptors of every range with the runtime attribute).
 */

#include "runtime-map.h"

/* The size of a UEFI page and of a MiB. */
#define ZBL_RUNTIME_PAGE_SIZE	4096ULL
#define ZBL_RUNTIME_MIB		0x100000ULL

/* The most MiB the detail of a status can carry. */
#define ZBL_RUNTIME_DETAIL_MAX	0xffffffU

static void bytes_copy(uint8_t *to, const uint8_t *from, UINTN size);
static UINTN append_text(char *text, UINTN capacity, UINTN used, const char *string);
static UINTN append_decimal(char *text, UINTN capacity, UINTN used, uint64_t value);

/*
 * Plans the window for the runtime ranges of a memory map.
 *
 * Each runtime range is copied, with the address it will have in the window
 * in its VirtualStart, to copies when copies is not null; without copies
 * only the sizes are worked out.  The whole map is always walked, so
 * needed_bytes is the sum of every runtime range even when it exceeds the
 * window.  count and copied_bytes say what was copied and are set only for
 * a plan that succeeds.  When both the window and the copy are too small
 * the window is the reason reported.
 */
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
	uint64_t *needed_bytes)
{
	const uint8_t *raw;
	const EFI_MEMORY_DESCRIPTOR *descriptor;
	EFI_MEMORY_DESCRIPTOR *copy;
	UINTN offset;
	UINTN used;
	uint64_t needed;
	uint64_t pages;
	uint32_t ranges;
	int copy_full;

	/* Refuses a call with nowhere to publish the sizes. */
	if (count == 0 || copied_bytes == 0 || needed_bytes == 0)
		return ZBL_UEFI_RUNTIME_ARGUMENT;

	/* Clears what a failed plan leaves behind. */
	*count = 0;
	*copied_bytes = 0;
	*needed_bytes = 0;

	/* Refuses a map that is missing or whose descriptors cannot be walked aligned. */
	if (map == 0 || ((uintptr_t)map & 7U) != 0)
		return ZBL_UEFI_RUNTIME_ARGUMENT;

	/* Refuses descriptors without the fields the window needs, or larger than the copy. */
	if (descriptor_size < ZBL6_UEFI_MEMORY_DESCRIPTOR_MIN_SIZE ||
	    descriptor_size > ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES ||
	    (descriptor_size & 7U) != 0)
		return ZBL_UEFI_RUNTIME_DESCRIPTOR_SIZE;

	/* Walks every descriptor, counting what the runtime ranges need. */
	raw = map;
	needed = 0;
	used = 0;
	ranges = 0;
	copy_full = 0;
	for (offset = 0;
	     offset <= map_size && map_size - offset >= descriptor_size;
	     offset += descriptor_size) {
		descriptor = (const void *)(raw + offset);

		/* Skips memory the firmware does not use at runtime, and empty ranges. */
		if ((descriptor->Attribute & EFI_MEMORY_RUNTIME) == 0 ||
		    descriptor->NumberOfPages == 0)
			continue;

		/* Adds the range to the total, which saturates rather than wraps. */
		pages = descriptor->NumberOfPages;
		if (pages > (UINT64_MAX - needed) / ZBL_RUNTIME_PAGE_SIZE) {
			needed = UINT64_MAX;
			continue;
		}

		/* Notes a copy that is full, and copies only while the range still fits the window. */
		if (descriptor_size > ZBL6_UEFI_RUNTIME_MAP_MAX_BYTES - used ||
		    (copies != 0 && descriptor_size > copies_capacity - used)) {
			copy_full = 1;
			needed += pages * ZBL_RUNTIME_PAGE_SIZE;
			continue;
		}

		/* Copies the descriptor and names its place in the window. */
		if (copies != 0 && needed <= window_size &&
		    pages * ZBL_RUNTIME_PAGE_SIZE <= window_size - needed) {
			bytes_copy(copies + used, (const uint8_t *)descriptor, descriptor_size);
			copy = (void *)(copies + used);
			copy->VirtualStart = ZBL6_UEFI_RUNTIME_VIRTUAL_BASE + needed;
		}
		used += descriptor_size;
		needed += pages * ZBL_RUNTIME_PAGE_SIZE;
		ranges++;
	}

	/* Reports the total whatever the outcome. */
	*needed_bytes = needed;

	/* A firmware without runtime memory has nothing to move. */
	if (needed == 0)
		return ZBL_UEFI_RUNTIME_NONE;

	/* Refuses ranges that do not fit the window. */
	if (needed > window_size)
		return ZBL_UEFI_RUNTIME_WINDOW;

	/* Refuses ranges whose descriptors do not fit the copy. */
	if (copy_full)
		return ZBL_UEFI_RUNTIME_COPY;

	/* Succeeded: every runtime range has its place in the window. */
	*count = ranges;
	*copied_bytes = used;
	return ZBL_UEFI_RUNTIME_OK;
}

/*
 * Rounds a byte count up to MiB, saturating at what a status can carry.
 */
UINT32
zbl_uefi_runtime_mib(
	uint64_t bytes)
{
	uint64_t mib;

	/* Rounds up without wrapping. */
	mib = bytes / ZBL_RUNTIME_MIB;
	if (bytes % ZBL_RUNTIME_MIB != 0)
		mib++;

	/* Saturates at the most the status's detail holds. */
	if (mib > ZBL_RUNTIME_DETAIL_MAX)
		mib = ZBL_RUNTIME_DETAIL_MAX;
	return (UINT32)mib;
}

/*
 * Writes the line that says why the runtime services stayed, as text.
 *
 * The line names the reason and, for a window too small, the MiB the
 * ranges need and the MiB the window has.  It returns the length written,
 * not counting the terminator, and truncates to capacity.
 */
UINTN
zbl_uefi_runtime_message(
	uint32_t status,
	uint64_t window_size,
	char *text,
	UINTN capacity)
{
	UINTN used;
	uint32_t code;

	/* Leaves a buffer with no room untouched. */
	if (text == 0 || capacity == 0)
		return 0;

	/* Starts with the reason. */
	code = ZBL6_UEFI_RUNTIME_STATUS_CODE(status);
	used = append_text(text, capacity, 0, "loader: UEFI runtime: ");
	switch (code) {
	case ZBL6_UEFI_RUNTIME_STATUS_DESCRIPTOR_SIZE:
		used = append_text(text, capacity, used, "the descriptor size is not usable");
		break;
	case ZBL6_UEFI_RUNTIME_STATUS_NO_SERVICES:
		used = append_text(text, capacity, used, "services are missing");
		break;
	case ZBL6_UEFI_RUNTIME_STATUS_WINDOW:
		used = append_text(text, capacity, used, "the window is too small, needs ");
		used = append_decimal(text, capacity, used, ZBL6_UEFI_RUNTIME_STATUS_DETAIL(status));
		used = append_text(text, capacity, used, " MiB, window ");
		used = append_decimal(text, capacity, used, window_size / ZBL_RUNTIME_MIB);
		used = append_text(text, capacity, used, " MiB");
		break;
	case ZBL6_UEFI_RUNTIME_STATUS_COPY:
		used = append_text(text, capacity, used, "the descriptor copy is too small");
		break;
	case ZBL6_UEFI_RUNTIME_STATUS_NO_RANGES:
		used = append_text(text, capacity, used, "there are no ranges");
		break;
	case ZBL6_UEFI_RUNTIME_STATUS_REFUSED:
		used = append_text(text, capacity, used, "SetVirtualAddressMap was refused, status ");
		used = append_decimal(text, capacity, used, ZBL6_UEFI_RUNTIME_STATUS_DETAIL(status));
		break;
	case ZBL6_UEFI_RUNTIME_STATUS_PAGE_TABLE:
		used = append_text(text, capacity, used, "the page table is not built, reason ");
		used = append_decimal(text, capacity, used, ZBL6_UEFI_RUNTIME_STATUS_DETAIL(status));
		break;
	case ZBL6_UEFI_RUNTIME_STATUS_DISABLED:
		used = append_text(text, capacity, used, "off (uefi-runtime=off)");
		break;
	default:
		used = append_text(text, capacity, used, "services were not moved");
		break;
	}

	/* Ends the line. */
	used = append_text(text, capacity, used, "\n");
	return used;
}

/* Copies bytes without the C library, which the loader does not link. */
static void
bytes_copy(
	uint8_t *to,
	const uint8_t *from,
	UINTN size)
{
	UINTN index;

	/* Copies one byte at a time. */
	for (index = 0; index < size; index++)
		to[index] = from[index];
}

/* Appends a string, truncating at the capacity less the terminator. */
static UINTN
append_text(
	char *text,
	UINTN capacity,
	UINTN used,
	const char *string)
{
	/* Copies while there is room, then terminates. */
	while (*string != 0 && used + 1U < capacity) {
		text[used] = *string;
		used++;
		string++;
	}
	text[used] = 0;
	return used;
}

/* Appends a decimal number. */
static UINTN
append_decimal(
	char *text,
	UINTN capacity,
	UINTN used,
	uint64_t value)
{
	char digits[24];
	UINTN length;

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
	text[used] = 0;
	return used;
}
