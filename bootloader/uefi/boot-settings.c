/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The configuration files of the volume the UEFI loader boots from: reading
 * them, judging each, and comparing them so the choice can be made.
 *
 * Every file is opened for reading only and closed before the next, and
 * nothing here writes or removes anything.  A file that cannot be read is a
 * state of that file, not a failure, so the reading always ends with a
 * choice.
 *
 * A configuration is valid when the form without its menu. lines passes the
 * loader's parsers.  The loader is single threaded; the buffers are the
 * caller's.
 */

#include "boot-settings.h"
#include "menu-files.h"

/* The path of the usual configuration, the one the loader has always opened. */
static const CHAR16 usual_path[] = { '\\', 'Z', 'E', 'D', 'B', 'S', 'D', '.', 'C', 'F', 'G', 0 };

/* The path of the configuration before the usual one. */
const CHAR16 zbl_uefi_backup_path[] = { '\\', 'Z', 'E', 'D', 'B', 'S', 'D', '.', 'B', 'A', 'K', 0 };

/* The path of the settings saved to be tried. */
const CHAR16 zbl_uefi_trial_path[] = { '\\', 'Z', 'E', 'D', 'T', 'R', 'Y', '.', 'C', 'F', 'G', 0 };

/* The path of the mark that confirms them. */
const CHAR16 zbl_uefi_mark_path[] = { '\\', 'Z', 'E', 'D', 'T', 'R', 'Y', '.', 'O', 'K', 0 };

static enum zbl_boot_file_state read_configuration(EFI_FILE_PROTOCOL *root, const CHAR16 *path, const char *uuid, struct zbl_config_workspace *workspace, struct zbl_config *config, struct zbl_config_report *report);
static enum zbl_boot_file_state read_mark(EFI_FILE_PROTOCOL *root, const struct zbl_config *trial, enum zbl_boot_file_state trial_state, int *names_trial);
static int same_text(const struct zbl_config *left, const struct zbl_config *right);

/*
 * Reads the four configuration files of a volume and chooses the one to
 * boot.
 *
 * uuid is the volume's XXXX-XXXX serial, which the parser takes for boot0=.
 * The workspace is room for the checks and holds nothing afterwards that the
 * caller may rely on.  Every member of the settings is set.
 */
void
zbl_uefi_settings_read(
	EFI_FILE_PROTOCOL *root,
	const char *uuid,
	struct zbl_config_workspace *workspace,
	struct zbl_uefi_settings *settings)
{
	struct zbl_config_report report;
	struct zbl_boot_files *files;

	files = &settings->files;

	/* The usual configuration, whose refusal is told on the console. */
	files->zedbsd = read_configuration(root, usual_path, uuid, workspace, &settings->zedbsd, &settings->zedbsd_report);

	/* The backup and the trial, whose reasons nobody needs. */
	files->backup = read_configuration(root, zbl_uefi_backup_path, uuid, workspace, &settings->backup, &report);
	files->trial = read_configuration(root, zbl_uefi_trial_path, uuid, workspace, &settings->trial, &report);

	/* The mark, compared with the trial it has to name. */
	files->mark = read_mark(root, &settings->trial, files->trial, &files->mark_names_trial);

	/* Whether the usual file is the trial already: the copy finished. */
	files->zedbsd_is_trial = 0;
	if (files->zedbsd == ZBL_BOOT_FILE_GOOD &&
	    files->trial == ZBL_BOOT_FILE_GOOD)
		files->zedbsd_is_trial = same_text(&settings->zedbsd, &settings->trial);

	/* Whether the backup already holds the usual configuration. */
	files->backup_is_zedbsd = 0;
	if (files->backup == ZBL_BOOT_FILE_GOOD &&
	    files->zedbsd == ZBL_BOOT_FILE_GOOD)
		files->backup_is_zedbsd = same_text(&settings->backup, &settings->zedbsd);

	/* The decision is the one the confirming program shares. */
	zbl_boot_choose(files, &settings->choice);
}

/*
 * Gives the text of the chosen configuration, or 0 when none can be booted.
 * The one-time configuration is not among them.
 */
const struct zbl_config *
zbl_uefi_settings_chosen(
	const struct zbl_uefi_settings *settings)
{
	/* The choice names the file. */
	switch (settings->choice.source) {
	case ZBL_BOOT_SOURCE_ZEDBSD:
		return &settings->zedbsd;
	case ZBL_BOOT_SOURCE_TRIAL:
		return &settings->trial;
	case ZBL_BOOT_SOURCE_BACKUP:
		return &settings->backup;
	default:
		return 0;
	}
}

/*
 * Reads one configuration file and judges it.  The text is left in config
 * when the file was read whole; the report gives why a file that was read is
 * refused.
 */
static enum zbl_boot_file_state
read_configuration(
	EFI_FILE_PROTOCOL *root,
	const CHAR16 *path,
	const char *uuid,
	struct zbl_config_workspace *workspace,
	struct zbl_config *config,
	struct zbl_config_report *report)
{
	enum zbl_boot_file_state state;
	UINTN size;
	int usable;

	/* Starts with no text and nothing to blame. */
	config->size = 0U;
	report->usable = 0;
	report->reason = "unknown";
	report->line = 0U;

	/* Reads the file into the text; a longer one does not fit and is refused. */
	size = 0U;
	state = zbl_uefi_file_read(root, path, config->text, sizeof(config->text), &size);
	if (state == ZBL_BOOT_FILE_REJECTED) {
		report->reason = zbl_uefi_kern_config_result_name(ZBL_UEFI_KERN_CONFIG_FILE_TOO_LONG);
		return state;
	}

	/* A missing or unreadable file has nothing to judge. */
	if (state != ZBL_BOOT_FILE_GOOD)
		return state;

	/* Runs it through the parsers, without the loader's own lines. */
	config->size = size;
	usable = zbl_config_check(config->text, config->size, ZBL_CONFIG_FOR_BOOT, uuid, workspace, report);
	if (!usable)
		return ZBL_BOOT_FILE_REJECTED;

	/* The file is valid. */
	return ZBL_BOOT_FILE_GOOD;
}

/*
 * Reads the confirmation mark and reports whether it names the trial.  A mark
 * that is not whole is refused; only a good trial can be named.
 */
static enum zbl_boot_file_state
read_mark(
	EFI_FILE_PROTOCOL *root,
	const struct zbl_config *trial,
	enum zbl_boot_file_state trial_state,
	int *names_trial)
{
	unsigned char text[ZBL_BOOT_MARK_LENGTH];
	enum zbl_boot_file_state state;
	uint64_t hash;
	uint64_t trial_hash;
	UINTN size;
	int parsed;

	/* Nothing is named until a whole mark matches. */
	*names_trial = 0;

	/* Reads the mark; more than its length is no mark. */
	size = 0U;
	state = zbl_uefi_file_read(root, zbl_uefi_mark_path, text, sizeof(text), &size);
	if (state != ZBL_BOOT_FILE_GOOD)
		return state;

	/* A torn mark confirms nothing. */
	parsed = zbl_boot_mark_parse(text, size, &hash);
	if (!parsed)
		return ZBL_BOOT_FILE_REJECTED;

	/* Compares the hash of the whole trial, menu. lines and all. */
	if (trial_state == ZBL_BOOT_FILE_GOOD) {
		trial_hash = zbl_boot_hash(trial->text, trial->size);
		if (trial_hash == hash)
			*names_trial = 1;
	}

	/* The mark is whole. */
	return ZBL_BOOT_FILE_GOOD;
}

/* Reports whether two texts are the same byte for byte. */
static int
same_text(
	const struct zbl_config *left,
	const struct zbl_config *right)
{
	size_t index;

	/* Different lengths cannot be equal. */
	if (left->size != right->size)
		return 0;

	/* Compares each byte. */
	for (index = 0U; index < left->size; index++) {
		if (left->text[index] != right->text[index])
			return 0;
	}

	/* The texts are the same. */
	return 1;
}
