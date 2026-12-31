/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The disks and partitions the firmware knows, as the boot loader's command
 * line lists them.
 */

#ifndef KERN_BOOTLOADER_UEFI_DISKS_H
#define KERN_BOOTLOADER_UEFI_DISKS_H

#include "include/uefi.h"
#include "volume-discovery.h"
#include "bootloader/common/ok-device.h"

/*
 * Every disk the firmware knows, and the handles behind the tables.  Only
 * handles are kept: a protocol of a disk that was pulled out is gone, so it
 * is asked for again each time it is used.
 */
struct zbl_uefi_disks {
	struct zbl_ok_devices devices;
	EFI_HANDLE disk_handles[ZBL_OK_DISK_MAX];
	EFI_HANDLE partition_handles[ZBL_OK_PARTITION_MAX];
};

/* Reads all of it again; own is the loader's partition, or NULL.  Writes to no disk. */
void zbl_uefi_disks_find(EFI_BOOT_SERVICES *boot, const struct zbl_uefi_partition_path *own, struct zbl_uefi_disks *disks);

#endif
