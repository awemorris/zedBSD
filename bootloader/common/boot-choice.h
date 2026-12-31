/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Which configuration to boot, and how a trial becomes the usual one.
 *
 * Four files stand at the top of the FAT volume that holds the
 * configuration:
 *
 *   zedbsd.cfg   the usual configuration
 *   zedbsd.bak   the one before it
 *   zedtry.cfg   settings saved to be tried
 *   zedtry.ok    the confirmation mark: the hash of zedtry.cfg as sixteen
 *                lowercase hexadecimal digits and a newline
 *
 * The loader writes zedtry.cfg and boots it.  Once that boot reaches the
 * login, the system copies zedbsd.cfg to zedbsd.bak, writes the mark, copies
 * zedtry.cfg to zedbsd.cfg, and removes the mark and then the trial.  The
 * moment the mark is written whole is the commit: a power cut before it
 * leaves the old settings chosen, and one after it the new ones.
 *
 * The functions here decide from what was found on the volume and touch no
 * file, so the loader and the system make the same decisions.  They keep no
 * state of their own, and none of their pointer arguments may be NULL.
 */

#ifndef KERN_BOOTLOADER_BOOT_CHOICE_H
#define KERN_BOOTLOADER_BOOT_CHOICE_H

#include <stddef.h>
#include <stdint.h>

/* What one configuration file was found to be. */
enum zbl_boot_file_state {
	/* There is no such file. */
	ZBL_BOOT_FILE_ABSENT = 0,

	/* The medium reported an error, so what the file holds is not known. */
	ZBL_BOOT_FILE_UNREADABLE,

	/* The file was read and is not valid. */
	ZBL_BOOT_FILE_REJECTED,

	/* The file was read and is valid. */
	ZBL_BOOT_FILE_GOOD
};

/*
 * What is on the volume.
 *
 * The three comparisons are 1 only when both files are GOOD and agree; the
 * caller compares the whole contents (or, for the mark, the hash it holds
 * with the hash of the trial).
 */
struct zbl_boot_files {
	enum zbl_boot_file_state zedbsd;
	enum zbl_boot_file_state backup;
	enum zbl_boot_file_state trial;
	enum zbl_boot_file_state mark;
	int mark_names_trial;
	int zedbsd_is_trial;
	int backup_is_zedbsd;
};

/* The configuration to boot. */
enum zbl_boot_source {
	ZBL_BOOT_SOURCE_NONE = 0,
	ZBL_BOOT_SOURCE_ZEDBSD,
	ZBL_BOOT_SOURCE_TRIAL,
	ZBL_BOOT_SOURCE_BACKUP
};

/* What the loader does with the files it found. */
struct zbl_boot_choice {
	enum zbl_boot_source source;

	/* 1 when a save would replace a trial that is still being made the usual one. */
	int save_refused;

	/* 1 when the settings saved last did not reach the login. */
	int trial_unused;
};

/* The next step that makes the trial the usual configuration. */
enum zbl_boot_confirm_step {
	ZBL_BOOT_CONFIRM_DONE = 0,
	ZBL_BOOT_CONFIRM_STOP,
	ZBL_BOOT_CONFIRM_WAIT,
	ZBL_BOOT_CONFIRM_COPY_BACKUP,
	ZBL_BOOT_CONFIRM_WRITE_MARK,
	ZBL_BOOT_CONFIRM_COPY_TRIAL,
	ZBL_BOOT_CONFIRM_REMOVE_MARK,
	ZBL_BOOT_CONFIRM_REMOVE_TRIAL,
	ZBL_BOOT_CONFIRM_DISCARD_TRIAL
};

/* The length of the mark's text, its newline included. */
#define ZBL_BOOT_MARK_LENGTH 17U

void zbl_boot_choose(const struct zbl_boot_files *files, struct zbl_boot_choice *choice);
enum zbl_boot_confirm_step zbl_boot_confirm_next(const struct zbl_boot_files *files, int booted_trial, int login_reached);
uint64_t zbl_boot_hash(const void *bytes, size_t size);
void zbl_boot_mark_text(uint64_t hash, char text[ZBL_BOOT_MARK_LENGTH]);
int zbl_boot_mark_parse(const void *bytes, size_t size, uint64_t *hash);

#endif
