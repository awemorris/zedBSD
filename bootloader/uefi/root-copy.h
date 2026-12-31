/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copy of the usual configuration on a zedBSD partition of the boot disk,
 * which the UEFI loader boots when no file of the volume it boots from can be
 * used.  bootconfirm(8) keeps it as /boot/zedbsd.cfg; the loader only reads
 * it.
 */

#ifndef KERN_BOOTLOADER_UEFI_ROOT_COPY_H
#define KERN_BOOTLOADER_UEFI_ROOT_COPY_H

#include "partitions.h"
#include "bootloader/common/boot-config-edit.h"
#include "bootloader/common/ufs-read.h"

/*
 * Finds the one partition whose /boot/zedbsd.cfg names that partition as the
 * root.  A partition that cannot be mounted, or whose copy cannot be read, is
 * not counted.  Returns 1 with the bytes in copy, 0 when there is none or more
 * than one, or when the table of the disk's partitions is not whole.
 */
int zbl_uefi_root_copy_find(const struct zbl_uefi_partitions *partitions, const char *uuid, struct zbl_ufs_work *work, struct zbl_config_workspace *workspace, struct zbl_config *copy);

#endif
