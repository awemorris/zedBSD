/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The partitions of an installation into a free range (layout.h).  What
 * the disk already holds is not to be lost, so the change is first made on
 * the loaded table in memory and compared with the table as it was, and a
 * check that cannot be passed refuses the installation before anything is
 * written.  The same file holds the judgments that need no device of their
 * own (layout.h).
 */

#include "layout.h"

#include <uapi/gpt-type.h>

#include <errno.h>
#include <string.h>
#include <strings.h>

static int layout_find_deletes(const struct dp_table *table, const struct install_plan *plan, struct layout_free *layout);
static int layout_keep(const struct dp_table *table, const struct install_plan *plan, struct layout_free *layout);
static int layout_range_free(const struct plan_extent *range, const struct layout_free *layout);
static int layout_place(const struct plan_disk *disk, const struct install_plan *plan, struct layout_free *layout);
static int layout_slots(const struct dp_table *table, const struct install_plan *plan, struct layout_free *layout);
static int layout_slot_usable(const struct dp_table *table, const struct install_plan *plan, const struct layout_free *layout, unsigned slot);
static int layout_rehearse(struct dp_table *table, const struct install_plan *plan, const struct layout_free *layout);
static const struct dp_part *layout_entry(const struct dp_table *table, unsigned slot);
static int layout_entry_same(const struct dp_part *entry, const struct dp_part *kept);
static int layout_entry_new(const struct dp_table *table, const struct plan_tuple *tuple, unsigned slot, const char *type);

/*
 * Plans the partitions inside the range and rehearses the change on the
 * loaded table, in memory only.  The caller sets the three PARTUUIDs of the
 * layout first; the rest of it is filled here.  Returns 0, or the errno
 * value of the first check that fails: EOPNOTSUPP for a table that may not
 * be edited, ESTALE for a partition to delete that is not the table's,
 * ENOSPC for a table without room, EEXIST for a range that holds a
 * partition that stays, EINVAL for a range the table does not use, EIO for
 * a change that would not be the planned one.
 */
int
layout_free_make(
	struct dp_table *table,
	const struct plan_disk *disk,
	const struct install_plan *plan,
	struct layout_free *layout)
{
	int error;

	/* A missing table, disk, plan or layout. */
	if (table == NULL ||
	    disk == NULL ||
	    plan == NULL ||
	    layout == NULL)
		return EINVAL;

	/* Only a GPT that the editor may change. */
	if (table->format != DP_GPT || table->restrictions != 0U)
		return EOPNOTSUPP;

	/* The slots of the partitions to delete. */
	error = layout_find_deletes(table, plan, layout);
	if (error != 0)
		return error;

	/* The entries that stay. */
	error = layout_keep(table, plan, layout);
	if (error != 0)
		return error;

	/* The range, clear of every entry that stays. */
	error = layout_range_free(&plan->free, layout);
	if (error != 0)
		return error;

	/* Where the three partitions go, and the slots they take. */
	error = layout_place(disk, plan, layout);
	if (error != 0)
		return error;

	/* The slots the three take. */
	error = layout_slots(table, plan, layout);
	if (error != 0)
		return error;

	/* The change made in memory, then looked at. */
	error = layout_rehearse(table, plan, layout);
	if (error != 0)
		return error;

	/* The table in memory must be the planned one. */
	error = layout_free_check(table, layout);
	if (error != 0)
		return error;

	/* Succeeded: the layout may be written. */
	return 0;
}

/*
 * Checks that a table is the planned one: as many entries as the kept and
 * the three new ones, each kept entry unchanged in its slot, and each new
 * one in its slot with its range, type and PARTUUID.  The order of the
 * table's entries does not matter.  Returns 0 or EIO.
 */
int
layout_free_check(
	const struct dp_table *table,
	const struct layout_free *layout)
{
	const struct dp_part *entry;
	unsigned i;
	int same;
	int error;

	/* A missing table or layout. */
	if (table == NULL || layout == NULL)
		return EINVAL;

	/* No entry more or less than the planned ones. */
	if (table->count != layout->kept_count + LAYOUT_NEW)
		return EIO;

	/* Every kept entry as it was. */
	for (i = 0; i < layout->kept_count; i++) {
		entry = layout_entry(table, layout->kept[i].slot);
		if (entry == NULL)
			return EIO;

		/* Refuses an entry that changed in any field. */
		same = layout_entry_same(entry, &layout->kept[i]);
		if (!same)
			return EIO;
	}

	/* The ESP, the swap partition and the root as planned. */
	error = layout_entry_new(table, &layout->esp, layout->esp_slot, KERN_GPT_TYPE_EFI_SYSTEM);
	if (error != 0)
		return error;

	/* The swap partition. */
	error = layout_entry_new(table, &layout->swap, layout->swap_slot, KERN_GPT_TYPE_ZEDBSD_SWAP);
	if (error != 0)
		return error;

	/* The root. */
	error = layout_entry_new(table, &layout->root, layout->root_slot, KERN_GPT_TYPE_ZEDBSD_UFS);
	if (error != 0)
		return error;

	/* Succeeded: the table is the planned one. */
	return 0;
}

/*
 * Reports whether a disk bears the marks of a GPT.  A table that cannot be
 * read on such a disk is not the absence of one: its partitions may still
 * hold another system's data.  A sector that cannot be read shows no mark.
 */
int
layout_gpt_marked(
	const struct dp_io *io)
{
	uint8_t sector[4096];
	uint64_t header[2];
	unsigned i;
	int same;
	int error;

	/* A disk that cannot be read, or one of a sector size no table is read at. */
	if (io == NULL || io->read == NULL)
		return 0;

	/* A sector of 512 or 4096 bytes. */
	if (io->sector_size != 512U && io->sector_size != 4096U)
		return 0;

	/* A header needs the second sector. */
	if (io->sectors < 2U)
		return 0;

	/* A protective record among the four of the first sector. */
	error = io->read(io->context, 0U, sector, io->sector_size);
	if (error == 0 &&
	    sector[510] == 0x55U &&
	    sector[511] == 0xaaU) {
		for (i = 0; i < 4U; i++) {
			if (sector[446U + i * 16U + 4U] == 0xeeU)
				return 1;
		}
	}

	/* A header where the primary one is, or where the backup one is. */
	header[0] = 1U;
	header[1] = io->sectors - 1U;
	for (i = 0; i < 2U; i++) {
		error = io->read(io->context, header[i] * io->sector_size, sector, io->sector_size);
		if (error != 0)
			continue;

		/* The signature of a GPT header. */
		same = memcmp(sector, "EFI PART", 8U);
		if (same == 0)
			return 1;
	}

	/* No mark of a GPT. */
	return 0;
}

/*
 * Judges a failed diskpart run.  A table that changed under it may hold a
 * part of the write, which is not the same as a disk that had changed before
 * anything was written (ESTALE): it is EIO, and partly is set.  Only a run
 * that left the table as it was, on the disk the request names, is tried
 * again.
 */
int
layout_diskpart_failed(
	int load_error,
	int changed,
	unsigned tries_left,
	int *partly)
{
	/* Nothing is known to be partly written yet. */
	*partly = 0;

	/* A disk that could not be looked at again. */
	if (load_error != 0 && load_error != ESTALE)
		return load_error;

	/* Another table than the one diskpart was run on. */
	if (changed) {
		*partly = 1;
		return EIO;
	}

	/* The same table on a disk the request does not name any more. */
	if (load_error == ESTALE)
		return ESTALE;

	/* Nothing was written, and no run is left. */
	if (tries_left == 0U)
		return EIO;

	/* Succeeded: diskpart may be run again. */
	return 0;
}

/*
 * Reports whether a device opened now is the partition looked at before: a
 * device's name may come to mean another partition when a table is read
 * again, so what is written to is compared before a byte is written.
 */
int
layout_same_partition(
	const struct kern_block_info *seen,
	const struct kern_block_info *opened)
{
	/* Nothing to compare. */
	if (seen == NULL || opened == NULL)
		return 0;

	/* A partition, not a whole disk. */
	if (opened->parent_device == 0U)
		return 0;

	/* The same registration on the same disk. */
	if (opened->device != seen->device || opened->parent_device != seen->parent_device)
		return 0;

	/* The same range in the same sectors. */
	if (opened->parent_offset != seen->parent_offset || opened->sector_count != seen->sector_count)
		return 0;

	/* Sectors of the same size. */
	if (opened->sector_size != seen->sector_size)
		return 0;

	/* The same partition. */
	return 1;
}

/*
 * The word for a disk's table: "gpt" or "mbr" for a table that loaded,
 * "damaged" for one that did not on a disk with a GPT's marks (its two
 * copies may disagree after a write cut short), else "none".
 */
const char *
layout_table_format(
	const struct dp_table *table,
	int load_error,
	int marked)
{
	/* A table that loaded. */
	if (load_error == 0 && table != NULL) {
		if (table->format == DP_GPT)
			return "gpt";

		/* An MBR. */
		if (table->format == DP_MBR)
			return "mbr";
	}

	/* A GPT that is there and cannot be read. */
	if (marked)
		return "damaged";

	/* No table. */
	return "none";
}

/* Finds the slot of each partition to delete by its range and PARTUUID. */
static int
layout_find_deletes(
	const struct dp_table *table,
	const struct install_plan *plan,
	struct layout_free *layout)
{
	const struct plan_tuple *tuple;
	const struct dp_part *part;
	unsigned i;
	unsigned j;
	unsigned slot;
	int differs;

	/* A request names no more than a table holds. */
	if (plan->delete_count > PLAN_DELETES_MAX)
		return EINVAL;

	/* Each partition to delete. */
	for (i = 0; i < plan->delete_count; i++) {
		tuple = &plan->deleted[i];

		/* Looks for the entry with the range and the PARTUUID. */
		slot = 0U;
		for (j = 0; j < table->count; j++) {
			part = &table->parts[j];
			if (part->start != tuple->start || part->count != tuple->sectors)
				continue;

			/* Its PARTUUID, the case of the digits apart. */
			differs = strcasecmp(part->uuid, tuple->partuuid);
			if (differs == 0)
				slot = part->slot;
		}

		/* Refuses a partition the table no longer has. */
		if (slot == 0U)
			return ESTALE;

		/* The slot the delete clears. */
		layout->delete_slot[i] = slot;
	}

	/* Succeeded: every partition to delete is the table's. */
	return 0;
}

/* Copies the entries that stay, refusing a table with no room for three more. */
static int
layout_keep(
	const struct dp_table *table,
	const struct install_plan *plan,
	struct layout_free *layout)
{
	const struct dp_part *part;
	unsigned i;
	unsigned j;
	int deleted;

	/* Each entry that no delete names. */
	layout->kept_count = 0U;
	for (i = 0; i < table->count; i++) {
		part = &table->parts[i];

		/* Looks for the entry's slot among the deleted ones. */
		deleted = 0;
		for (j = 0; j < plan->delete_count; j++) {
			if (layout->delete_slot[j] == part->slot)
				deleted = 1;
		}

		/* Leaves a deleted entry out. */
		if (deleted)
			continue;

		/* Refuses a table that holds more than the array. */
		if (layout->kept_count == LAYOUT_ENTRIES_MAX)
			return ENOSPC;

		/* Kept as it is. */
		layout->kept[layout->kept_count] = *part;
		layout->kept_count++;
	}

	/* Three more entries have to fit in a table. */
	if (layout->kept_count + LAYOUT_NEW > LAYOUT_ENTRIES_MAX)
		return ENOSPC;

	/* Succeeded: the entries that stay are copied. */
	return 0;
}

/* Refuses a range that shares a sector with an entry that stays. */
static int
layout_range_free(
	const struct plan_extent *range,
	const struct layout_free *layout)
{
	const struct dp_part *part;
	unsigned i;

	/* Each entry that stays, compared by subtracting so that no sum wraps. */
	for (i = 0; i < layout->kept_count; i++) {
		part = &layout->kept[i];

		/* The entry begins inside the range. */
		if (part->start >= range->start && part->start - range->start < range->sectors)
			return EEXIST;

		/* The range begins inside the entry. */
		if (range->start >= part->start && range->start - part->start < part->count)
			return EEXIST;
	}

	/* Succeeded: no entry that stays is in the range. */
	return 0;
}

/* Places the ESP, the swap partition and the root, the rest, one after another in the range. */
static int
layout_place(
	const struct plan_disk *disk,
	const struct install_plan *plan,
	struct layout_free *layout)
{
	uint64_t esp_sectors;
	uint64_t swap_sectors;

	/* The sizes in sectors. */
	if (disk->sector_bytes == 0U)
		return EINVAL;

	/* Each in whole sectors. */
	esp_sectors = plan->free_esp_bytes / disk->sector_bytes;
	swap_sectors = plan->free_swap_bytes / disk->sector_bytes;

	/* Refuses sizes that leave the root nothing. */
	if (esp_sectors == 0U || swap_sectors == 0U)
		return EINVAL;

	/* Each leaves some of the range for the next. */
	if (esp_sectors >= plan->free.sectors || swap_sectors >= plan->free.sectors - esp_sectors)
		return EINVAL;

	/* The ESP at the start of the range. */
	layout->esp.disk = disk->registration;
	layout->esp.start = plan->free.start;
	layout->esp.sectors = esp_sectors;

	/* The swap partition after it. */
	layout->swap.disk = disk->registration;
	layout->swap.start = layout->esp.start + esp_sectors;
	layout->swap.sectors = swap_sectors;

	/* The root, the rest of the range. */
	layout->root.disk = disk->registration;
	layout->root.start = layout->swap.start + swap_sectors;
	layout->root.sectors = plan->free.sectors - esp_sectors - swap_sectors;

	/* Succeeded: the three partitions fill the range. */
	return 0;
}

/*
 * Gives the three partitions their slots.  They come after every entry
 * that stays, when the table has slots left there: another system's loader
 * may look through the FAT partitions in the table's order, and an ESP made
 * now is not to come before the ones already there.  Otherwise the three
 * lowest usable slots are used.
 */
static int
layout_slots(
	const struct dp_table *table,
	const struct install_plan *plan,
	struct layout_free *layout)
{
	unsigned slot[LAYOUT_NEW];
	unsigned highest;
	unsigned found;
	unsigned candidate;
	unsigned i;
	int usable;

	/* The highest slot an entry that stays holds. */
	highest = 0U;
	for (i = 0; i < layout->kept_count; i++) {
		if (layout->kept[i].slot > highest)
			highest = layout->kept[i].slot;
	}

	/* The first usable ones after it. */
	found = 0U;
	for (candidate = highest + 1U; candidate <= table->slots && found < LAYOUT_NEW; candidate++) {
		usable = layout_slot_usable(table, plan, layout, candidate);
		if (!usable)
			continue;

		/* Takes it. */
		slot[found] = candidate;
		found++;
	}

	/* Else, when the table does not go that far, the lowest usable ones. */
	if (found < LAYOUT_NEW) {
		found = 0U;
		for (candidate = 1U; candidate <= table->slots && found < LAYOUT_NEW; candidate++) {
			usable = layout_slot_usable(table, plan, layout, candidate);
			if (!usable)
				continue;

			/* Takes it. */
			slot[found] = candidate;
			found++;
		}
	}

	/* Refuses a table without three usable slots. */
	if (found < LAYOUT_NEW)
		return ENOSPC;

	/* The ESP first, then the swap partition and the root. */
	layout->esp_slot = slot[0];
	layout->swap_slot = slot[1];
	layout->root_slot = slot[2];

	/* Succeeded: each partition has a slot. */
	return 0;
}

/*
 * Reports whether a new partition may be made in a slot: no entry that
 * stays holds it, and its record is deleted now or is all zero.  A record
 * with no type but other bytes is one the table codec does not write over.
 */
static int
layout_slot_usable(
	const struct dp_table *table,
	const struct install_plan *plan,
	const struct layout_free *layout,
	unsigned slot)
{
	const uint8_t *record;
	unsigned i;

	/* Not the slot of an entry that stays. */
	for (i = 0; i < layout->kept_count; i++) {
		if (layout->kept[i].slot == slot)
			return 0;
	}

	/* The slot of an entry deleted now, which the delete clears. */
	for (i = 0; i < plan->delete_count; i++) {
		if (layout->delete_slot[i] == slot)
			return 1;
	}

	/* Else a record that is empty, 128 bytes as an editable GPT's are. */
	record = table->edited + (size_t)(slot - 1U) * 128U;
	for (i = 0; i < 128U; i++) {
		if (record[i] != 0U)
			return 0;
	}

	/* Succeeded: the slot is free. */
	return 1;
}

/* Makes the deletes and the three additions on the loaded table, in memory only. */
static int
layout_rehearse(
	struct dp_table *table,
	const struct install_plan *plan,
	const struct layout_free *layout)
{
	unsigned i;
	int error;

	/* Every delete first, which frees the slots and the sectors. */
	for (i = 0; i < plan->delete_count; i++) {
		error = dp_delete(table, layout->delete_slot[i]);
		if (error != 0)
			return error;
	}

	/* The ESP. */
	error = dp_add(table, layout->esp_slot, layout->esp.start, layout->esp.sectors,
		       KERN_GPT_TYPE_EFI_SYSTEM, layout->esp.partuuid, SESSION_ESP_NAME);
	if (error != 0)
		return error;

	/* The swap partition. */
	error = dp_add(table, layout->swap_slot, layout->swap.start, layout->swap.sectors,
		       KERN_GPT_TYPE_ZEDBSD_SWAP, layout->swap.partuuid, SESSION_SWAP_NAME);
	if (error != 0)
		return error;

	/* The root. */
	error = dp_add(table, layout->root_slot, layout->root.start, layout->root.sectors,
		       KERN_GPT_TYPE_ZEDBSD_UFS, layout->root.partuuid, SESSION_ROOT_NAME);
	if (error != 0)
		return error;

	/* Succeeded: the proposed table has the change. */
	return 0;
}

/* Finds the entry a slot holds, or gives NULL. */
static const struct dp_part *
layout_entry(
	const struct dp_table *table,
	unsigned slot)
{
	unsigned i;

	/* Each entry. */
	for (i = 0; i < table->count; i++) {
		if (table->parts[i].slot == slot)
			return &table->parts[i];
	}

	/* No entry is in the slot. */
	return NULL;
}

/* Reports whether an entry is the kept one, every field of it. */
static int
layout_entry_same(
	const struct dp_part *entry,
	const struct dp_part *kept)
{
	int differs;

	/* Its range and attributes. */
	if (entry->start != kept->start || entry->count != kept->count)
		return 0;

	/* Its attribute bits. */
	if (entry->attributes != kept->attributes)
		return 0;

	/* Its type and PARTUUID, the case of the digits apart. */
	differs = strcasecmp(entry->type, kept->type);
	if (differs != 0)
		return 0;

	/* The PARTUUID. */
	differs = strcasecmp(entry->uuid, kept->uuid);
	if (differs != 0)
		return 0;

	/* Its name. */
	differs = strcmp(entry->name, kept->name);
	if (differs != 0)
		return 0;

	/* The same entry. */
	return 1;
}

/* Checks a new entry: the slot's range, type and PARTUUID are the planned ones. */
static int
layout_entry_new(
	const struct dp_table *table,
	const struct plan_tuple *tuple,
	unsigned slot,
	const char *type)
{
	const struct dp_part *entry;
	int differs;

	/* The entry in the slot. */
	entry = layout_entry(table, slot);
	if (entry == NULL)
		return EIO;

	/* Its range. */
	if (entry->start != tuple->start || entry->count != tuple->sectors)
		return EIO;

	/* Its type and PARTUUID. */
	differs = strcasecmp(entry->type, type);
	if (differs != 0)
		return EIO;

	/* The PARTUUID. */
	differs = strcasecmp(entry->uuid, tuple->partuuid);
	if (differs != 0)
		return EIO;

	/* Succeeded: the entry is the planned one. */
	return 0;
}
