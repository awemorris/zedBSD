/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The zedBSD partitions of the boot disk, as the UEFI loader's boot menu
 * offers them, and the words for the disk they are on.
 */

#ifndef KERN_BOOTLOADER_UEFI_PARTITIONS_H
#define KERN_BOOTLOADER_UEFI_PARTITIONS_H

#include "include/uefi.h"
#include "volume-discovery.h"
#include "bootloader/common/boot-menu.h"
#include "bootloader/common/ufs-read.h"

/* The room of a PARTUUID written as text, the NUL included. */
#define ZBL_UEFI_PARTUUID_SIZE	37U

/* The zedBSD partitions of the boot disk, in the order of their numbers. */
struct zbl_uefi_partitions {
	unsigned count;
	int incomplete;
	struct zbl_menu_partition table[ZBL_MENU_PARTITION_MAX];
	EFI_BLOCK_IO_PROTOCOL *blocks[ZBL_MENU_PARTITION_MAX];
};

/* The block device a UFS mount reads. */
struct zbl_uefi_partition_device {
	EFI_BLOCK_IO_PROTOCOL *block;
	UINT32 media_id;
	UINT32 block_size;
};

/* Whether a block device holds a partition the UFS reader can take. */
int zbl_uefi_partition_usable(const EFI_BLOCK_IO_PROTOCOL *block);

/* Mounts the UFS volume on a usable block device; the reader must outlive the volume. */
enum zbl_ufs_result zbl_uefi_partition_mount(EFI_BLOCK_IO_PROTOCOL *block, struct zbl_uefi_partition_device *reader, struct zbl_ufs_work *work, struct zbl_ufs_volume *volume);

/* Finds them; work is the storage a mount uses, page aligned, and is free again after the call. */
void zbl_uefi_partitions_find(EFI_BOOT_SERVICES *boot, const struct zbl_uefi_partition_path *disk, struct zbl_ufs_work *work, struct zbl_uefi_partitions *partitions);

/* Adds the kernels of every partition's /boot to a list; returns 0 when some could not be read. */
int zbl_uefi_partitions_list(const struct zbl_uefi_partitions *partitions, struct zbl_ufs_work *work, struct zbl_boot_list *list);

/* Names the kind of disk a partition's device path goes through. */
const char *zbl_uefi_disk_name(const EFI_DEVICE_PATH_PROTOCOL *path, size_t size);

/* Names the bus a device path says its disk is on, or returns NULL when it says none. */
const char *zbl_uefi_disk_kind(const EFI_DEVICE_PATH_PROTOCOL *path, size_t size);

/* Writes the PARTUUID of a GPT partition's signature, as rootpart=PARTUUID= takes it. */
void zbl_uefi_partuuid_text(const uint8_t signature[16], char text[ZBL_UEFI_PARTUUID_SIZE]);

#endif
