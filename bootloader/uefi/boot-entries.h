/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The other entries of the firmware's boot menu, as the UEFI loader's boot
 * menu offers them, and the way to start one of them: BootNext, which names
 * the entry the firmware starts once at the next start.
 *
 * The variables BootCurrent, BootOrder and Boot#### are only read.  BootNext
 * is the only variable written, and only by zbl_uefi_entry_next_set() and
 * zbl_uefi_entry_next_clear().
 */

#ifndef KERN_BOOTLOADER_UEFI_BOOT_ENTRIES_H
#define KERN_BOOTLOADER_UEFI_BOOT_ENTRIES_H

#include "include/uefi.h"
#include "bootloader/common/boot-menu.h"

/* The most numbers BootOrder holds and the size of one load option that is read. */
#define ZBL_UEFI_BOOT_ORDER_MAX		512U
#define ZBL_UEFI_LOAD_OPTION_MAX	4096U

/* The longest file name of a device path that is compared, the NUL included. */
#define ZBL_UEFI_ENTRY_FILE_MAX		512U

/* The size of a device path's HD() node, which names a partition. */
#define ZBL_UEFI_HARD_DRIVE_NODE_SIZE	42U

/*
 * What an offered entry starts, by which one start listed twice is told: its
 * HD() node, or that of the only volume of the whole disk it names, the file in
 * the compared form, and the size and hash of the option's own data, which a
 * start may take as its arguments.  known is 0 for an entry that leads to no one
 * partition or names too long a file; named is 1 when the entry names a
 * partition and the description gave its name rather than its number.
 */
struct zbl_uefi_entry_target {
	int known;
	int named;
	uint8_t partition[ZBL_UEFI_HARD_DRIVE_NODE_SIZE];
	CHAR16 file[ZBL_UEFI_ENTRY_FILE_MAX];
	size_t data_size;
	uint64_t data_hash;
};

/*
 * The entries of BootOrder that are offered, in its order, and the storage
 * the reading of them works in; cut is 1 when there were more than are kept.
 * The caller holds it, since it is too large for the stack.
 */
struct zbl_uefi_entries {
	unsigned count;
	int cut;
	struct zbl_menu_other table[ZBL_MENU_OTHER_MAX];

	/* What each entry of table starts, by the same place. */
	struct zbl_uefi_entry_target targets[ZBL_MENU_OTHER_MAX];

	/* The work storage of the reading. */
	uint8_t order[ZBL_UEFI_BOOT_ORDER_MAX * 2U];
	uint8_t value[ZBL_UEFI_LOAD_OPTION_MAX];
	CHAR16 own_file[ZBL_UEFI_ENTRY_FILE_MAX];
	CHAR16 file[ZBL_UEFI_ENTRY_FILE_MAX];
};

/* Reads the entries that can be started besides the loader itself; writes nothing. */
void zbl_uefi_entries_find(EFI_SYSTEM_TABLE *system, EFI_HANDLE image, struct zbl_uefi_entries *entries);

/* Names the entry the firmware is to start once at the next start. */
EFI_STATUS zbl_uefi_entry_next_set(EFI_SYSTEM_TABLE *system, uint16_t number);

/* Takes back the entry named for the next start; a firmware that refuses is not told of. */
void zbl_uefi_entry_next_clear(EFI_SYSTEM_TABLE *system);

#endif
