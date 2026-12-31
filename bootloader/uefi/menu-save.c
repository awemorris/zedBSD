/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* The saving of the boot menu's settings: not written yet. */

#include "menu-save.h"

/* Says why these settings cannot be saved: nothing is judged yet. */
const char *
zbl_uefi_save_refusal(
	const struct zbl_uefi_save *save,
	const struct zbl_config *config)
{
	(void)save;
	(void)config;
	return 0;
}

/* Writes the trial: nothing is written yet. */
const char *
zbl_uefi_save_trial(
	const struct zbl_uefi_save *save,
	const struct zbl_config *config)
{
	(void)save;
	(void)config;
	return 0;
}
