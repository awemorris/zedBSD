/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the boot configuration's volume, as the UEFI loader's boot
 * menu lists, reads and writes them through the firmware.
 *
 * The caller opens and closes the volume's root directory.  Every function
 * closes all the files it opened before it returns, and the only path any of
 * them opens for writing is the trial configuration's.
 */

#ifndef KERN_BOOTLOADER_UEFI_MENU_FILES_H
#define KERN_BOOTLOADER_UEFI_MENU_FILES_H

#include "include/uefi.h"
#include "bootloader/common/boot-choice.h"
#include "bootloader/common/boot-list.h"

EFI_STATUS zbl_uefi_files_list(EFI_FILE_PROTOCOL *root, struct zbl_boot_list *list);
enum zbl_boot_file_state zbl_uefi_file_read(EFI_FILE_PROTOCOL *root, const CHAR16 *path, void *buffer, UINTN capacity, UINTN *size);
EFI_STATUS zbl_uefi_trial_room(EFI_FILE_PROTOCOL *root, int *enough);
EFI_STATUS zbl_uefi_trial_write(EFI_FILE_PROTOCOL *root, const void *bytes, UINTN size);
EFI_STATUS zbl_uefi_trial_remove(EFI_FILE_PROTOCOL *root);

#endif
