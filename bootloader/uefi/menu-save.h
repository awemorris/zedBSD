/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The saving of the boot menu's settings in the UEFI loader.
 *
 * A save does not replace zedbsd.cfg.  It writes the settings to zedtry.cfg
 * and marks this start with a volatile variable; the system that reaches the
 * login makes them the usual ones.  Nothing is saved that would certainly be
 * dropped again, and a save that fails leaves neither the trial nor the mark.
 *
 * The caller keeps the volume's root open and, after a trial was written,
 * boots it: the mark must not outlive a start that was not the trial's.
 */

#ifndef KERN_BOOTLOADER_UEFI_MENU_SAVE_H
#define KERN_BOOTLOADER_UEFI_MENU_SAVE_H

#include "include/uefi.h"
#include "boot-settings.h"

/*
 * What a save reads and writes; the loader keeps all of it, and root stays
 * open.  partuuid is the boot partition's, or NULL when it is not known.
 */
struct zbl_uefi_save {
	EFI_SYSTEM_TABLE *system;
	EFI_FILE_PROTOCOL *root;
	const char *uuid;
	const char *partuuid;
	const struct zbl_uefi_settings *settings;
	struct zbl_config_workspace *workspace;
};

/* Says why these settings cannot be saved, in one sentence, or gives 0.  Writes nothing. */
const char *zbl_uefi_save_refusal(const struct zbl_uefi_save *save, const struct zbl_config *config);

/*
 * Writes the trial and marks this start with it.  Gives 0, or a sentence
 * saying why not; then neither the trial nor the mark is left.
 */
const char *zbl_uefi_save_trial(const struct zbl_uefi_save *save, const struct zbl_config *config);

#endif
