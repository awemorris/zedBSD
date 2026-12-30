/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "partitions.h"

void
zbl_uefi_partitions_find(EFI_BOOT_SERVICES *boot, const struct zbl_uefi_partition_path *disk, struct zbl_ufs_work *work, struct zbl_uefi_partitions *partitions)
{
	(void)boot;
	(void)disk;
	(void)work;
	partitions->count = 0;
	partitions->incomplete = 0;
}

int
zbl_uefi_partitions_list(const struct zbl_uefi_partitions *partitions, struct zbl_ufs_work *work, struct zbl_boot_list *list)
{
	(void)partitions;
	(void)work;
	(void)list;
	return 0;
}

const char *
zbl_uefi_disk_name(const EFI_DEVICE_PATH_PROTOCOL *path, size_t size)
{
	(void)path;
	(void)size;
	return "Disk";
}

void
zbl_uefi_partuuid_text(const uint8_t signature[16], char text[ZBL_UEFI_PARTUUID_SIZE])
{
	(void)signature;
	text[0] = '\0';
}
