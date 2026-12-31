/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memory attributes of a GT: its page attribute table, which every
 * GGTT and page-table entry indexes, and its memory object control states,
 * which commands and surfaces index.
 *
 * Both GTs take the tables of the device's graphics IP, so an index means
 * the same on either.  They are programmed before the GuC runs, because
 * the GuC's own memory accesses already use them, and again after a GT
 * reset or a resume, which lose them.
 */

#include "xe.h"
#include "regs.h"
#include <kern/klog.h>

#include <uapi/errno.h>

static int xe_pat_write(struct xe_gt *gt, uint32_t offset, uint32_t value);
static int xe_mocs_write(struct xe_gt *gt, uint32_t offset, uint32_t value);

/*
 * Programs a GT's page attribute table and memory object control states.
 *
 * The primary GT's table registers are replicated and written to every
 * instance at once; the media GT's page attribute registers are plain and
 * its control state registers replicated or plain as its description says.
 * The address translation entry is written only when the graphics IP has
 * one, and the L3 control table only when the graphics IP has one.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_pat.c lines 328 to
 * 365 (program_pat(), program_pat_mcr()) and
 * drivers/gpu/drm/xe/xe_mocs.c lines 258 to 266 (regs_are_mcr()), 703 to
 * 722 (__init_mocs_table()) and 742 to 762 (init_l3cc_table()).
 */
int
drv_xe_gt_program_attributes(
	struct xe_gt *gt)
{
	const struct xe_graphics_ip *ip;
	uint32_t offset;
	unsigned index;
	int error;

	/* Both GTs take the tables of the device's graphics IP. */
	ip = gt->device->gts[XE_GT_PRIMARY].graphics;
	if (ip == NULL ||
	    ip->pat_table == NULL ||
	    ip->mocs_table == NULL)
		return ENOTSUP;

	/* Writes each page attribute entry: the low eight from one base, the rest from the other. */
	for (index = 0U; index < ip->pat_count; index++) {
		/* Finds the entry's register. */
		if (index < XE_PAT_LOW_ENTRIES) {
			offset = XE_REG_PAT_LOW_BASE + index * 4U;
		} else {
			offset = XE_REG_PAT_HIGH_BASE + (index - XE_PAT_LOW_ENTRIES) * 4U;
		}

		/* Writes the entry; a lost semaphore stops the programming. */
		error = xe_pat_write(gt, offset, ip->pat_table[index]);
		if (error != 0)
			return error;
	}

	/* Writes the entry address translation requests use, if the IP has one. */
	if (ip->no_pat_translation == 0U) {
		error = xe_pat_write(gt, XE_REG_PAT_TRANSLATION, ip->pat_translation);
		if (error != 0)
			return error;
	}

	/* Writes each control state. */
	for (index = 0U; index < ip->mocs_count; index++) {
		error = xe_mocs_write(gt, XE_REG_MOCS_BASE + index * 4U, ip->mocs_table[index]);
		if (error != 0)
			return error;
	}

	/* Writes each L3 control register, if the IP has a table. */
	if (ip->mocs_l3_table != NULL) {
		for (index = 0U; index < ip->mocs_l3_count; index++) {
			error = xe_mocs_write(gt, XE_REG_MOCS_L3_BASE + index * 4U, ip->mocs_l3_table[index]);
			if (error != 0)
				return error;
		}
	}

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: %s GT: %u page attributes, %u object control states and %u L3 controls programmed\n",
			gt->name,
			ip->pat_count,
			ip->mocs_count,
			ip->mocs_l3_table != NULL ? ip->mocs_l3_count : 0U);

	/* Succeeded: the GT's memory attributes are the driver's. */
	return 0;
}

/* Writes one page attribute register: to every instance on the primary GT, plainly on the media GT. */
static int
xe_pat_write(
	struct xe_gt *gt,
	uint32_t offset,
	uint32_t value)
{
	int error;

	/* The media GT's page attribute registers are not replicated. */
	if (gt->index == XE_GT_MEDIA) {
		drv_xe_mmio_write32(&gt->mmio, offset, value);
		return 0;
	}

	/* The primary GT's are, and every instance takes the value. */
	error = drv_xe_gt_multicast_write32(gt, offset, value);
	if (error != 0)
		return error;

	/* Succeeded: every instance holds the value. */
	return 0;
}

/*
 * Writes one object control state or L3 control register: plainly on a media
 * GT whose description says they are plain, otherwise to every instance.
 */
static int
xe_mocs_write(
	struct xe_gt *gt,
	uint32_t offset,
	uint32_t value)
{
	int error;

	/* The media GT's registers are plain when its description says so. */
	if (gt->index == XE_GT_MEDIA &&
	    gt->media != NULL &&
	    gt->media->mocs_unicast != 0U) {
		drv_xe_mmio_write32(&gt->mmio, offset, value);
		return 0;
	}

	/* Every other register is replicated, and every instance takes the value. */
	error = drv_xe_gt_multicast_write32(gt, offset, value);
	if (error != 0)
		return error;

	/* Succeeded: every instance holds the value. */
	return 0;
}
