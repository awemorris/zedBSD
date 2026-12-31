/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The directories of a partition, read through the firmware on a FAT volume
 * and through the loader's UFS reader on a UFS one, for the boot loader's
 * command line.
 */

#ifndef KERN_BOOTLOADER_UEFI_DISK_DIRECTORY_H
#define KERN_BOOTLOADER_UEFI_DISK_DIRECTORY_H

#include "include/uefi.h"
#include "partitions.h"
#include "bootloader/common/ok-prompt.h"
#include "bootloader/common/ufs-read.h"

/* The longest path that is opened, and the room of a name, both with the NUL. */
#define ZBL_UEFI_DIRECTORY_PATH_SIZE	256U
#define ZBL_UEFI_DIRECTORY_NAME_SIZE	256U

/* What came of opening a directory or of reading one name of it. */
enum zbl_uefi_directory_result {
	ZBL_UEFI_DIRECTORY_OK = 0,
	ZBL_UEFI_DIRECTORY_END,
	ZBL_UEFI_DIRECTORY_NOT_FOUND,
	ZBL_UEFI_DIRECTORY_NOT_DIRECTORY,
	ZBL_UEFI_DIRECTORY_NO_FILE_SYSTEM,
	ZBL_UEFI_DIRECTORY_IO
};

/* One name of a directory; modified is in seconds since 1970 UTC. */
struct zbl_uefi_directory_item {
	char name[ZBL_UEFI_DIRECTORY_NAME_SIZE];
	uint64_t size;
	int64_t modified;
	int is_directory;
};

/* A directory being read, of a FAT volume through the firmware or of a UFS volume through the loader's reader. */
struct zbl_uefi_directory {
	EFI_FILE_PROTOCOL *fat;
	struct zbl_uefi_partition_device device;
	struct zbl_ufs_volume volume;
	struct zbl_ufs_directory ufs;
	struct zbl_ufs_inode_cache *cache;
	enum zbl_uefi_directory_result state;
	unsigned read;
};

/* Opens a directory; work and cache are the storage the reader uses until the close, work page aligned. */
enum zbl_uefi_directory_result zbl_uefi_directory_open(EFI_BOOT_SERVICES *boot, EFI_HANDLE partition, struct zbl_ok_text path, struct zbl_ufs_work *work, struct zbl_ufs_inode_cache *cache, struct zbl_uefi_directory *directory);

/* Reads the next name; after the end or an error it gives the same again. */
enum zbl_uefi_directory_result zbl_uefi_directory_next(struct zbl_uefi_directory *directory, struct zbl_uefi_directory_item *item);

/* Closes the directory; a second close does nothing. */
void zbl_uefi_directory_close(struct zbl_uefi_directory *directory);

#endif
