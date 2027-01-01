/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Watches SD card slots: a card that is taken out has its disk retired, and
 * a card that is put in is published as a new disk.
 */

#ifndef KERN_DRIVERS_MMC_MMC_SLOT_H
#define KERN_DRIVERS_MMC_MMC_SLOT_H

#include <stdint.h>

struct disk;

/* How many slots can be watched at once. */
#define MMC_SLOT_MAX	4U

/*
 * What a board's glue tells the watcher about one slot.
 *
 * The structure is copied at the registration; the functions and the context
 * must stay valid for the life of the system.
 */
struct mmc_slot_config {
	/* The controller driver's unit number, which check() and attach() are given. */
	unsigned unit;

	/*
	 * Asks whether the card the unit published is still in: 0, or ENXIO
	 * when the card is gone for good.  Anything else leaves the disk.
	 */
	int (*check)(unsigned unit);

	/* Brings up the card now in the slot as a new disk, or fails and may be called again. */
	int (*attach)(unsigned unit, struct disk **disk);

	/*
	 * Reads the slot's card detect line, or NULL when the slot has none.
	 * Returns 0 with *present nonzero for a card in the slot, or an errno.
	 * The line is believed only while it said present for a card that
	 * works.
	 */
	int (*card_present)(void *context, int *present);
	void *context;
};

/*
 * Watches a slot.  disk is the disk of the card that was brought up, or NULL
 * for a slot without a card, whose disk is made when one is put in.  The glue
 * registers from the boot thread only.  Returns 0, EINVAL for a description
 * without check() or attach(), or ENOSPC when every slot is taken; a disk
 * works either way.
 */
int mmc_slot_register(const struct mmc_slot_config *config, struct disk *disk);

/*
 * Looks at every watched slot once and returns how many milliseconds later
 * the next look is due.  The watcher's own thread calls it; it does nothing
 * until the root is mounted.
 */
uint64_t mmc_slot_step(void);

#endif
