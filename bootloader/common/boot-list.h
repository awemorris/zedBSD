/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot loaders' list of the kernels and system images on a disk.
 *
 * It decides which file names are a kernel, a system image or a data image,
 * reads them from a directory of a UFS volume, keeps the newest ones up to a
 * limit and puts them in the order a menu shows them.  It is freestanding:
 * the caller supplies the list's storage, and nothing is allocated.
 */

#ifndef KERN_BOOTLOADER_COMMON_BOOT_LIST_H
#define KERN_BOOTLOADER_COMMON_BOOT_LIST_H

#include <stddef.h>
#include <stdint.h>

#include "bootloader/common/ufs-read.h"

/* How many items a list holds. */
#define ZBL_BOOT_LIST_MAX 1024U

/* How many names one scan looks at before it stops. */
#define ZBL_BOOT_LIST_EXAMINED_MAX 16384U

/* How many names a scan gathers before it reads their inodes. */
#define ZBL_BOOT_LIST_BATCH 128U

/* The room of an item's name, its NUL included. */
#define ZBL_BOOT_NAME_STORAGE 64U

/* The longest version a name carries. */
#define ZBL_BOOT_VERSION_MAX 31U

/* What a file name says the file is. */
enum zbl_boot_item_kind {
	ZBL_BOOT_ITEM_NONE = 0,
	ZBL_BOOT_ITEM_KERNEL,
	ZBL_BOOT_ITEM_SYSTEM,
	ZBL_BOOT_ITEM_DATA
};

/* The place of an item: a UFS partition by its number, or the FAT volume. */
#define ZBL_BOOT_PLACE_FAT 0xffffU

/*
 * One kernel or image the list found.
 *
 * modified is in seconds since 1970 UTC.
 */
struct zbl_boot_item {
	uint64_t size;
	int64_t modified;
	uint32_t number;                       /* the inode, 0 on FAT */
	uint16_t place;
	uint8_t kind;
	char name[ZBL_BOOT_NAME_STORAGE];
};

/*
 * The list and the storage a scan uses.
 *
 * It is large, so the caller keeps it static.  order names the items in the
 * order zbl_boot_list_sort() gave them; before a sort it is the order of
 * arrival.  truncated says that some name or item was left out.
 */
struct zbl_boot_list {
	uint32_t count;
	int truncated;
	uint16_t order[ZBL_BOOT_LIST_MAX];
	struct zbl_boot_item items[ZBL_BOOT_LIST_MAX];
	struct zbl_boot_item batch[ZBL_BOOT_LIST_BATCH];
	struct zbl_ufs_inode_cache cache;
};

void zbl_boot_list_init(struct zbl_boot_list *list);
enum zbl_boot_item_kind zbl_boot_name_kind(const char *name);
size_t zbl_boot_name_version(const char *name, const char **version);
int zbl_boot_names_pair(const char *kernel, const char *system);
int zbl_boot_list_add(struct zbl_boot_list *list, const struct zbl_boot_item *item);
enum zbl_ufs_result zbl_boot_list_scan(struct zbl_boot_list *list, struct zbl_ufs_volume *volume, const char *path, uint16_t place);
void zbl_boot_list_sort(struct zbl_boot_list *list);
int zbl_boot_name_matches(const char *name, const char *part);
int64_t zbl_boot_seconds(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute, unsigned second);
void zbl_boot_calendar(int64_t seconds, unsigned *year, unsigned *month, unsigned *day, unsigned *hour, unsigned *minute);

#endif
