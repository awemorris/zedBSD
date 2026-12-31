/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the boot configuration's volume and the steps that turn the
 * trial saved in the boot menu into the usual configuration.
 *
 * Which step comes next is decided by bootloader/common/boot-choice.c, the
 * same code the loader decides with.  What is here finds the files, reads
 * them, writes them and removes them, and stands between those steps and the
 * machine so that a test can take the machine's place.
 *
 * A step never renames a file, and the volume is read again after every step,
 * so a power cut at any point leaves a state that the next run carries on
 * from.
 */

#ifndef BOOTCONFIRM_CONFIRM_H
#define BOOTCONFIRM_CONFIRM_H

#include <stddef.h>
#include <stdint.h>

#include "bootloader/common/boot-choice.h"
#include "bootloader/common/boot-config-edit.h"

/*
 * The volume that holds the configuration, as the steps reach it.
 *
 * The caller opens both descriptors and keeps them open while it uses the
 * value.  lock is the file the steps are serialized by, or -1 for none.
 */
struct confirm_volume {
	int directory;
	int lock;
};

/*
 * What was read off the volume: what each file was found to be, and the
 * bytes of the three configurations for the steps to write.
 */
struct confirm_state {
	struct zbl_boot_files files;
	struct zbl_config zedbsd;
	struct zbl_config backup;
	struct zbl_config trial;

	/* The hash of the trial's bytes, 0 when the trial was not read. */
	uint64_t trial_hash;
};

/* How a run of the steps ended. */
enum confirm_end {
	/* There was nothing to confirm or to drop. */
	CONFIRM_NOTHING = 0,

	/* The trial is now the usual configuration. */
	CONFIRM_KEPT,

	/* The trial was dropped, since it did not start the system. */
	CONFIRM_DISCARDED,

	/* A file that matters cannot be read, so nothing more was done. */
	CONFIRM_STOPPED,

	/* The login is not known to be reachable here, so the trial is left. */
	CONFIRM_WAITS
};

/* How dropping the trial ended. */
enum confirm_drop_end {
	/* The trial, and the mark when there was one, are gone. */
	CONFIRM_DROPPED = 0,

	/* There was neither a trial nor a mark. */
	CONFIRM_DROP_NONE,

	/* The mark may confirm the trial, so it takes force to drop it. */
	CONFIRM_DROP_REFUSED,

	/* The usual configuration cannot be fallen back to. */
	CONFIRM_DROP_BROKEN
};

/* Whether this start was made with the trial. */
enum confirm_trial {
	CONFIRM_TRIAL_NO = 0,
	CONFIRM_TRIAL_YES,
	CONFIRM_TRIAL_UNKNOWN
};

int confirm_state_read(struct confirm_volume *volume, struct confirm_state *state);
int confirm_step(struct confirm_volume *volume, const struct confirm_state *state, enum zbl_boot_confirm_step step);
int confirm_run(struct confirm_volume *volume, int booted_trial, int (*login_reached)(void *context), void *context, enum confirm_end *end);
int confirm_keep(struct confirm_volume *volume, enum confirm_end *end, enum zbl_boot_file_state *trial);
int confirm_drop(struct confirm_volume *volume, int force, struct confirm_state *state, enum confirm_drop_end *end);
enum confirm_trial confirm_trial_booted(const struct confirm_state *state, int error, const void *value, size_t size);
int confirm_trial_elsewhere(const struct confirm_state *state, int error, const void *value, size_t size);
int confirm_lock(const struct confirm_volume *volume);
void confirm_unlock(const struct confirm_volume *volume);

#endif
