/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The partitions of an installation into a free range of a disk, planned
 * and checked against the disk's table: where the ESP, the swap partition
 * and the root go, which slots they take, which entries are deleted and
 * which have to stay exactly as they are.  With it are the judgments the
 * session and the probe make before and after a write: whether a disk that
 * does not load has a GPT, what a failed diskpart run is taken for and
 * whether a device opened is the partition looked at.  Nothing here opens a
 * device (the sectors are read through diskpart's dp_io), so all of it is
 * checked on the host.
 */

#ifndef USERLAND_DESKTOP_INSTALLER_ADMIN_LAYOUT_H
#define USERLAND_DESKTOP_INSTALLER_ADMIN_LAYOUT_H

#include "plan.h"

#include "userland/base/diskpart/table.h"

#include <uapi/block.h>

/* The names the partitions an installation makes take. */
#define SESSION_ESP_NAME	"EFI System"
#define SESSION_ROOT_NAME	"zedBSD installed root"
#define SESSION_SWAP_NAME	"zedBSD installed swap"

/* The most entries a table may have, and the partitions an installation makes. */
#define LAYOUT_ENTRIES_MAX	16U
#define LAYOUT_NEW		3U

/*
 * An installation into a free range as it is planned: the three partitions
 * with their slots, the slots deleted, and the entries that have to stay
 * exactly as they are.
 */
struct layout_free {
	struct plan_tuple esp;
	struct plan_tuple swap;
	struct plan_tuple root;
	unsigned esp_slot;
	unsigned swap_slot;
	unsigned root_slot;
	unsigned delete_slot[PLAN_DELETES_MAX];
	struct dp_part kept[LAYOUT_ENTRIES_MAX];
	unsigned kept_count;
};

/*
 * Plans the partitions inside the range and rehearses the change on the
 * loaded table, in memory only.  The caller sets the three PARTUUIDs first.
 * Returns 0, or the errno value of the first check that fails.
 */
int layout_free_make(struct dp_table *table, const struct plan_disk *disk, const struct install_plan *plan, struct layout_free *layout);

/* Checks that a table is the planned one: the kept entries unchanged, the three new ones exact, nothing else. */
int layout_free_check(const struct dp_table *table, const struct layout_free *layout);

/*
 * Reports whether a disk bears the marks of a GPT: a protective record in
 * its first sector, or a GPT header's signature in its second or its last
 * sector.
 */
int layout_gpt_marked(const struct dp_io *io);

/*
 * Judges a failed diskpart run by the disk looked at again: load_error is
 * what looking at it said, changed whether its table is not the one diskpart
 * was run on, tries_left how many more runs are allowed.  Returns 0 to run it
 * again, or the errno value to stop with; partly is set when the table may
 * have been partly written.
 */
int layout_diskpart_failed(int load_error, int strict, int changed, unsigned tries_left, int *partly);

/*
 * Reports whether a device opened now is the partition looked at before:
 * the same registration on the same disk, at the same range.
 */
int layout_same_partition(const struct kern_block_info *seen, const struct kern_block_info *opened);

/*
 * The word for a disk's table: "gpt" or "mbr" for a table that loaded,
 * "damaged" for one that did not on a disk with a GPT's marks, else "none".
 */
const char *layout_table_format(const struct dp_table *table, int load_error, int marked);

#endif
