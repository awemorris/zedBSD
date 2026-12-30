/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The configuration files of the volume the UEFI loader boots from.
 */

#include "boot-settings.h"

const CHAR16 zbl_uefi_backup_path[] = { '\\', 'Z', 'E', 'D', 'B', 'S', 'D', '.', 'B', 'A', 'K', 0 };
const CHAR16 zbl_uefi_trial_path[] = { '\\', 'Z', 'E', 'D', 'T', 'R', 'Y', '.', 'C', 'F', 'G', 0 };
const CHAR16 zbl_uefi_mark_path[] = { '\\', 'Z', 'E', 'D', 'T', 'R', 'Y', '.', 'O', 'K', 0 };

/* Reads the volume's configurations; the skeleton finds nothing. */
void
zbl_uefi_settings_read(
	EFI_FILE_PROTOCOL *root,
	const char *uuid,
	struct zbl_config_workspace *workspace,
	struct zbl_uefi_settings *settings)
{
	(void)root;
	(void)uuid;
	(void)workspace;

	settings->zedbsd_report.usable = 0;
	settings->zedbsd_report.reason = "unknown";
	settings->zedbsd_report.line = 0U;
	settings->files.zedbsd = ZBL_BOOT_FILE_ABSENT;
	settings->files.backup = ZBL_BOOT_FILE_ABSENT;
	settings->files.trial = ZBL_BOOT_FILE_ABSENT;
	settings->files.mark = ZBL_BOOT_FILE_ABSENT;
	settings->files.mark_names_trial = 0;
	settings->files.zedbsd_is_trial = 0;
	settings->files.backup_is_zedbsd = 0;
	zbl_boot_choose(&settings->files, &settings->choice);
}

/* Gives the chosen text; the skeleton has none. */
const struct zbl_config *
zbl_uefi_settings_chosen(
	const struct zbl_uefi_settings *settings)
{
	(void)settings;
	return 0;
}
