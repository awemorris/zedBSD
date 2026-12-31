/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The saving of the boot menu's settings in the UEFI loader.
 *
 * The trial is written and read back before the mark is set, and the mark is
 * set only when the whole trial stands, so a failure at any step leaves the
 * usual settings to start.  The volume's top is flushed once after the
 * writes; a firmware that cannot do it loses nothing it had not already.
 * Nothing but zedtry.cfg is written or removed.
 */

#include "menu-save.h"

#include "menu-files.h"
#include "menu-firmware.h"

/* The sentences a save is refused with, shown on the Save screen. */
#define SAVE_TEXT_UNFINISHED	"The last save is not finished. Start zedBSD, or see bootconfirm(8)."
#define SAVE_TEXT_NO_USUAL	"zedbsd.cfg cannot be read, so nothing can be saved."
#define SAVE_TEXT_NO_BACKUP	"zedbsd.bak cannot be read, so nothing can be saved."
#define SAVE_TEXT_SETTINGS	"These settings cannot be written to zedbsd.cfg."
#define SAVE_TEXT_BOOT0		"boot0= names another partition, so these settings cannot be saved."
#define SAVE_TEXT_VOLUME	"The EFI partition cannot be written."
#define SAVE_TEXT_ROOM		"The EFI partition has too little room to save."
#define SAVE_TEXT_TRIAL		"zedtry.cfg could not be written. The usual settings are unchanged."
#define SAVE_TEXT_MARK		"The firmware did not take the mark of a trial. The usual settings are unchanged."

static void volume_flush(EFI_FILE_PROTOCOL *root);

/*
 * Says why these settings cannot be saved, in one sentence, or gives 0 when
 * nothing stops the save.  Writes nothing.
 */
const char *
zbl_uefi_save_refusal(
	const struct zbl_uefi_save *save,
	const struct zbl_config *config)
{
	struct zbl_config_report report;
	EFI_STATUS status;
	int enough;
	int passed;
	int same;

	/* A trial still being made the usual configuration is not replaced. */
	if (save->settings->choice.save_refused)
		return SAVE_TEXT_UNFINISHED;

	/* A usual file that cannot be read cannot be kept as the backup. */
	if (save->settings->files.zedbsd == ZBL_BOOT_FILE_UNREADABLE)
		return SAVE_TEXT_NO_USUAL;

	/* A good usual file is copied over the backup, which one that cannot be read must not be. */
	if (save->settings->files.zedbsd == ZBL_BOOT_FILE_GOOD && save->settings->files.backup == ZBL_BOOT_FILE_UNREADABLE)
		return SAVE_TEXT_NO_BACKUP;

	/* Only a text the loader would boot again from the file is written. */
	if (config == 0 || config->size == 0U || config->size > ZBL_KERN_CONFIG_FILE_MAX)
		return SAVE_TEXT_SETTINGS;
	passed = zbl_config_check(config->text, config->size, ZBL_CONFIG_FOR_SAVE, save->uuid, save->workspace, &report);
	if (!passed)
		return SAVE_TEXT_SETTINGS;

	/* A boot0= of another partition would make the saved file that partition's. */
	same = zbl_config_boot0_is(config, save->uuid, save->partuuid);
	if (!same)
		return SAVE_TEXT_BOOT0;

	/* The trial and the files its confirming writes need room. */
	status = zbl_uefi_trial_room(save->root, &enough);
	if (EFI_ERROR(status))
		return SAVE_TEXT_VOLUME;
	if (!enough)
		return SAVE_TEXT_ROOM;

	/* Succeeded: nothing stops the save. */
	return 0;
}

/*
 * Writes the trial and marks this start with it.  Gives 0, or a sentence
 * saying why not; then neither the trial nor the mark is left.
 *
 * The caller has asked zbl_uefi_save_refusal before and boots the trial
 * after a success, without ever returning to the menu.
 */
const char *
zbl_uefi_save_trial(
	const struct zbl_uefi_save *save,
	const struct zbl_config *config)
{
	EFI_STATUS status;
	uint64_t hash;

	/* Writes the trial, which removes itself when it cannot be written whole. */
	status = zbl_uefi_trial_write(save->root, config->text, config->size);
	if (EFI_ERROR(status)) {
		volume_flush(save->root);
		return SAVE_TEXT_TRIAL;
	}

	/* Marks this start as the trial's; a mark that cannot be set takes the trial with it. */
	hash = zbl_boot_hash(config->text, config->size);
	status = zbl_uefi_try_variable_set(save->system, hash);
	if (EFI_ERROR(status)) {
		(void)zbl_uefi_trial_remove(save->root);
		volume_flush(save->root);
		return SAVE_TEXT_MARK;
	}

	/* Succeeded: the trial stands and this start is its. */
	volume_flush(save->root);
	return 0;
}

/* Sends what was written to the medium; a failure changes nothing that was written. */
static void
volume_flush(
	EFI_FILE_PROTOCOL *root)
{
	/* A firmware without Flush has written what it will. */
	if (root->Flush == 0)
		return;

	/* The result is not looked at: the files were read back already. */
	(void)root->Flush(root);
}
