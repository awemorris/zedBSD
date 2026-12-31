/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The maker, the model and the revision of a disk, for the boot loader's
 * lists of the disks.
 */

#ifndef KERN_BOOTLOADER_UEFI_DISK_MODEL_H
#define KERN_BOOTLOADER_UEFI_DISK_MODEL_H

#include "include/uefi.h"
#include "bootloader/common/ok-device.h"

/* Writes the maker, the model and the revision of a disk; the text is empty when the firmware does not tell them. */
void zbl_uefi_disk_model(EFI_BOOT_SERVICES *boot, EFI_HANDLE disk, char model[ZBL_OK_MODEL_SIZE]);

#endif
