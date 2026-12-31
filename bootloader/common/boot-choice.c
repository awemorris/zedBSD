/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The choice of the configuration to boot and the next step that makes a
 * trial the usual configuration.
 *
 * Each of the two decisions is a list of rules where the first one that
 * matches answers; the functions below keep one rule to one decision, in
 * that order.  The order matters: each rule relies on the ones before it
 * having been ruled out.
 *
 * Nothing here calls the firmware or a C library, so the same file goes into
 * the loader and into the program that confirms a trial.
 */

#include "boot-choice.h"

/* The number of hexadecimal digits in the mark, ahead of its newline. */
#define BOOT_MARK_DIGITS 16U

/* The FNV-1a 64-bit offset basis, the hash of no bytes. */
#define BOOT_HASH_BASIS UINT64_C(0xcbf29ce484222325)

/* The FNV-1a 64-bit prime each byte is multiplied through. */
#define BOOT_HASH_PRIME UINT64_C(0x100000001b3)

static int boot_trial_confirmed(const struct zbl_boot_files *files);
static int boot_usual_doubtful(const struct zbl_boot_files *files);
static int boot_save_refused(const struct zbl_boot_files *files);
static int boot_trial_unused(const struct zbl_boot_files *files);

/*
 * Chooses the configuration the loader boots from the files it found.
 *
 * Also reports whether a new save has to be refused and whether the settings
 * saved last are still waiting for a boot that reaches the login.  Every
 * member of the choice is set.
 */
void
zbl_boot_choose(
	const struct zbl_boot_files *files,
	struct zbl_boot_choice *choice)
{
	int confirmed;
	int doubtful;

	/* Reports the two facts that do not depend on which file is chosen. */
	choice->save_refused = boot_save_refused(files);
	choice->trial_unused = boot_trial_unused(files);

	/* A confirmed trial wins: the copy to the usual file may be half done. */
	confirmed = boot_trial_confirmed(files);
	if (confirmed != 0) {
		choice->source = ZBL_BOOT_SOURCE_TRIAL;
		return;
	}

	/* A usual file that may be half written is passed over for the backup. */
	doubtful = boot_usual_doubtful(files);
	if (doubtful != 0 && files->backup == ZBL_BOOT_FILE_GOOD) {
		choice->source = ZBL_BOOT_SOURCE_BACKUP;
		return;
	}

	/* The usual configuration. */
	if (files->zedbsd == ZBL_BOOT_FILE_GOOD) {
		choice->source = ZBL_BOOT_SOURCE_ZEDBSD;
		return;
	}

	/* The one before it, when the usual one cannot be used. */
	if (files->backup == ZBL_BOOT_FILE_GOOD) {
		choice->source = ZBL_BOOT_SOURCE_BACKUP;
		return;
	}

	/* Nothing on the volume can be booted. */
	choice->source = ZBL_BOOT_SOURCE_NONE;
}

/*
 * Reports the next step that makes the trial the usual configuration.
 *
 * The answer depends only on the files and the two facts about this boot, so
 * after a power cut the same function carries the work on.  booted_trial is 1
 * when this boot used the trial, and login_reached is 1 once the boot came as
 * far as the login.  The caller performs the step, reads the files again and
 * asks once more until the answer is DONE, STOP or WAIT.
 */
enum zbl_boot_confirm_step
zbl_boot_confirm_next(
	const struct zbl_boot_files *files,
	int booted_trial,
	int login_reached)
{
	int confirmed;

	/*
	 * Acts on nothing it cannot read: removing the mark after an I/O error
	 * could leave only a half written usual file.  The backup is not asked
	 * about here because the copy after the commit does not need it.
	 */
	if (files->zedbsd == ZBL_BOOT_FILE_UNREADABLE ||
	    files->trial == ZBL_BOOT_FILE_UNREADABLE ||
	    files->mark == ZBL_BOOT_FILE_UNREADABLE)
		return ZBL_BOOT_CONFIRM_STOP;

	/* A committed trial is copied to the usual file, without any wait. */
	confirmed = boot_trial_confirmed(files);
	if (confirmed != 0 &&
	    (files->zedbsd != ZBL_BOOT_FILE_GOOD ||
	     files->zedbsd_is_trial == 0))
		return ZBL_BOOT_CONFIRM_COPY_TRIAL;

	/* With the copy done, the mark has served its purpose. */
	if (confirmed != 0)
		return ZBL_BOOT_CONFIRM_REMOVE_MARK;

	/* A mark that confirms nothing, torn or left over, is removed. */
	if (files->mark != ZBL_BOOT_FILE_ABSENT)
		return ZBL_BOOT_CONFIRM_REMOVE_MARK;

	/* With no trial there is nothing to confirm. */
	if (files->trial == ZBL_BOOT_FILE_ABSENT)
		return ZBL_BOOT_CONFIRM_DONE;

	/*
	 * A trial the usual file already equals is removed.  This stands ahead
	 * of the copy to the backup, which would otherwise overwrite the previous
	 * settings with the new ones after a cut between the last two removals.
	 */
	if (files->trial == ZBL_BOOT_FILE_GOOD &&
	    files->zedbsd == ZBL_BOOT_FILE_GOOD &&
	    files->zedbsd_is_trial != 0)
		return ZBL_BOOT_CONFIRM_REMOVE_TRIAL;

	/* A trial is judged only by a boot that came as far as the login. */
	if (login_reached == 0)
		return ZBL_BOOT_CONFIRM_WAIT;

	/* A trial that is not valid, or that was not what booted, is dropped. */
	if (files->trial != ZBL_BOOT_FILE_GOOD || booted_trial == 0)
		return ZBL_BOOT_CONFIRM_DISCARD_TRIAL;

	/* A backup that cannot be read is not overwritten. */
	if (files->zedbsd == ZBL_BOOT_FILE_GOOD &&
	    files->backup == ZBL_BOOT_FILE_UNREADABLE)
		return ZBL_BOOT_CONFIRM_STOP;

	/* The usual configuration is kept in the backup before the commit. */
	if (files->zedbsd == ZBL_BOOT_FILE_GOOD &&
	    (files->backup != ZBL_BOOT_FILE_GOOD ||
	     files->backup_is_zedbsd == 0))
		return ZBL_BOOT_CONFIRM_COPY_BACKUP;

	/* Commits the trial. */
	return ZBL_BOOT_CONFIRM_WRITE_MARK;
}

/*
 * Computes the FNV-1a 64-bit hash of a configuration's bytes.
 *
 * The hash tells a whole trial from a half written or a different one; it is
 * no defence against a file made to collide.
 */
uint64_t
zbl_boot_hash(
	const void *bytes,
	size_t size)
{
	const unsigned char *data;
	uint64_t hash;
	size_t index;

	/* Folds in one byte at a time: exclusive or first, then the prime. */
	data = bytes;
	hash = BOOT_HASH_BASIS;
	for (index = 0; index < size; index++) {
		hash ^= (uint64_t)data[index];
		hash *= BOOT_HASH_PRIME;
	}

	/* Succeeded: reports the hash. */
	return hash;
}

/*
 * Writes the text of the confirmation mark for one hash.
 *
 * The text is sixteen lowercase hexadecimal digits, the highest first, and a
 * newline, with no terminating NUL.
 */
void
zbl_boot_mark_text(
	uint64_t hash,
	char text[ZBL_BOOT_MARK_LENGTH])
{
	static const char digits[] = "0123456789abcdef";
	unsigned index;
	unsigned shift;

	/* Takes four bits for each digit, from the top of the hash down. */
	for (index = 0; index < BOOT_MARK_DIGITS; index++) {
		shift = (BOOT_MARK_DIGITS - 1U - index) * 4U;
		text[index] = digits[(hash >> shift) & 0xfU];
	}

	/* Ends the line. */
	text[BOOT_MARK_DIGITS] = '\n';
}

/*
 * Reads the hash out of the text of a confirmation mark.
 *
 * Returns 1 and sets the hash for sixteen lowercase hexadecimal digits, with
 * or without a newline after them.  Returns 0 and leaves the hash as it was
 * for anything else, which is how a torn mark is told apart.
 */
int
zbl_boot_mark_parse(
	const void *bytes,
	size_t size,
	uint64_t *hash)
{
	const char *text;
	uint64_t value;
	unsigned digit;
	unsigned index;

	/* Takes only the two lengths a whole mark can have. */
	if (size != BOOT_MARK_DIGITS && size != ZBL_BOOT_MARK_LENGTH)
		return 0;

	/* A seventeenth byte can only be the newline. */
	text = bytes;
	if (size == ZBL_BOOT_MARK_LENGTH && text[BOOT_MARK_DIGITS] != '\n')
		return 0;

	/* Gathers the digits, the highest first. */
	value = 0;
	for (index = 0; index < BOOT_MARK_DIGITS; index++) {
		if (text[index] >= '0' && text[index] <= '9') {
			digit = (unsigned)(text[index] - '0');
		} else if (text[index] >= 'a' && text[index] <= 'f') {
			digit = (unsigned)(text[index] - 'a') + 10U;
		} else {
			return 0;
		}

		value = (value << 4) | (uint64_t)digit;
	}

	/* Succeeded: the caller gets the hash the mark names. */
	*hash = value;
	return 1;
}

/* Reports whether the mark confirms the trial: the commit has happened. */
static int
boot_trial_confirmed(
	const struct zbl_boot_files *files)
{
	/* All three must hold; a torn file of either kind confirms nothing. */
	if (files->trial != ZBL_BOOT_FILE_GOOD ||
	    files->mark != ZBL_BOOT_FILE_GOOD ||
	    files->mark_names_trial == 0)
		return 0;

	/* Succeeded: the trial is the configuration from now on. */
	return 1;
}

/*
 * Reports whether the usual file may be half written without it showing: a
 * copy may have been under way, and the files that would tell cannot be read.
 */
static int
boot_usual_doubtful(
	const struct zbl_boot_files *files)
{
	/* The mark confirms something, but the trial it names cannot be read. */
	if (files->mark == ZBL_BOOT_FILE_GOOD &&
	    files->trial == ZBL_BOOT_FILE_UNREADABLE)
		return 1;

	/*
	 * The mark itself cannot be read while there is a trial.  A usual file
	 * equal to the trial is a copy that already finished.
	 */
	if (files->mark == ZBL_BOOT_FILE_UNREADABLE &&
	    files->trial != ZBL_BOOT_FILE_ABSENT &&
	    files->zedbsd_is_trial == 0)
		return 1;

	/* Without a mark no copy was under way. */
	return 0;
}

/* Reports whether writing a new trial now could lose what protects a copy. */
static int
boot_save_refused(
	const struct zbl_boot_files *files)
{
	int confirmed;

	/* A confirmed trial is still being copied to the usual file. */
	confirmed = boot_trial_confirmed(files);
	if (confirmed != 0)
		return 1;

	/* An unreadable mark may be a confirmation. */
	if (files->mark == ZBL_BOOT_FILE_UNREADABLE)
		return 1;

	/* A good mark may name the trial that cannot be read. */
	if (files->mark == ZBL_BOOT_FILE_GOOD &&
	    files->trial == ZBL_BOOT_FILE_UNREADABLE)
		return 1;

	/* A save replaces nothing that is needed. */
	return 0;
}

/* Reports whether the settings saved last were never confirmed. */
static int
boot_trial_unused(
	const struct zbl_boot_files *files)
{
	int confirmed;

	/* Only a whole trial is a set of saved settings. */
	if (files->trial != ZBL_BOOT_FILE_GOOD)
		return 0;

	/* A confirmed trial is in use. */
	confirmed = boot_trial_confirmed(files);
	if (confirmed != 0)
		return 0;

	/* A trial equal to the usual file is in use under the usual name. */
	if (files->zedbsd_is_trial != 0)
		return 0;

	/* The user's last settings are not the ones being booted. */
	return 1;
}
