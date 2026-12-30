/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The configuration files of the volume the UEFI loader boots from, and the
 * one to boot.
 *
 * zedbsd.cfg, zedbsd.bak, zedtry.cfg and zedtry.ok are read and judged here
 * and the choice among them is zbl_boot_choose's.  Nothing on the volume is
 * written or removed.
 */

#ifndef KERN_BOOTLOADER_UEFI_BOOT_SETTINGS_H
#define KERN_BOOTLOADER_UEFI_BOOT_SETTINGS_H

#include "include/uefi.h"
#include "menu-files.h"
#include "bootloader/common/boot-choice.h"
#include "bootloader/common/boot-config-edit.h"

/*
 * The configuration files of the selected volume and the one to boot.
 *
 * The loader has one, static, since each text takes 4 KiB.
 */
struct zbl_uefi_settings {
	struct zbl_config zedbsd;
	struct zbl_config backup;
	struct zbl_config trial;
	struct zbl_config_report zedbsd_report;
	struct zbl_boot_files files;
	struct zbl_boot_choice choice;
};

/* The names of the files that can mark a volume to boot from, at its top. */
extern const CHAR16 zbl_uefi_backup_path[];
extern const CHAR16 zbl_uefi_trial_path[];
extern const CHAR16 zbl_uefi_mark_path[];

void zbl_uefi_settings_read(EFI_FILE_PROTOCOL *root, const char *uuid, struct zbl_config_workspace *workspace, struct zbl_uefi_settings *settings);
const struct zbl_config *zbl_uefi_settings_chosen(const struct zbl_uefi_settings *settings);

#endif
