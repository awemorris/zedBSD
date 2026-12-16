/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The capability parsing of the Intel ACE audio driver.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "ace-caps.h"
#include "ace-regs.h"

/*
 * Walks the controller's capability list and records where each capability
 * lives.
 *
 * Each header is read once.  The first header is found through the register
 * that holds the offset of the list, and every header names the offset of the
 * next, with 0 ending the list.  Real controllers chain the headers in no
 * particular address order, so a link may point backwards; a loop is caught
 * by the limit on the number of headers.  When a capability appears twice
 * the first occurrence is kept.  The capabilities the driver does not use are
 * skipped.
 *
 * Procedure referenced: Linux 7.1 sound/hda/core/controller.c,
 * snd_hdac_bus_parse_capabilities (no address order, a count limit).
 */
int
ace_caps_walk(
	uint32_t (*read32)(void *context, uint32_t offset),
	void *context,
	uint32_t bar_size,
	struct ace_caps *caps)
{
	uint32_t header;
	uint32_t offset;
	uint32_t id;
	unsigned count;

	/* Refuses a call that lacks the register callback or the result. */
	if (read32 == NULL)
		return EINVAL;
	if (caps == NULL)
		return EINVAL;

	/* Starts with every capability recorded as absent. */
	caps->gts = ACE_CAP_ABSENT;
	caps->ml = ACE_CAP_ABSENT;
	caps->pp = ACE_CAP_ABSENT;
	caps->spb = ACE_CAP_ABSENT;
	caps->drsm = ACE_CAP_ABSENT;

	/*
	 * Takes the offset of the first header from the list register.  Only
	 * the low half of the register is an offset.  A first header at or
	 * before the list register itself would make the walk read the list
	 * register as a header.
	 */
	header = read32(context, ACE_REG_LLCH);
	offset = header & ACE_CAP_NEXT_MASK;
	count = 0;

	/* Follows the chain of capability headers until it ends. */
	while (offset != 0) {
		/* Refuses a list that is longer than any real controller's. */
		count++;
		if (count > ACE_CAPS_MAX)
			return EINVAL;

		/* Refuses a link into the registers before the list. */
		if (offset <= ACE_REG_LLCH)
			return EINVAL;

		/* Refuses a header that is not aligned. */
		if ((offset & 3U) != 0)
			return EINVAL;

		/* Refuses a header that lies outside the register window. */
		if (offset > bar_size)
			return EINVAL;
		if (bar_size - offset < 4U)
			return EINVAL;

		/* Reads the header the walk has reached. */
		header = read32(context, offset);

		/* Refuses a header that reads as all ones, a missing device. */
		if (header == 0xFFFFFFFFU)
			return EINVAL;

		/* Records the offset under the identifier the header names. */
		id = (header >> ACE_CAP_ID_SHIFT) & ACE_CAP_ID_MASK;
		switch (id) {
		case ACE_CAP_ID_GTS:
			if (caps->gts == ACE_CAP_ABSENT)
				caps->gts = offset;
			break;
		case ACE_CAP_ID_ML:
			if (caps->ml == ACE_CAP_ABSENT)
				caps->ml = offset;
			break;
		case ACE_CAP_ID_PP:
			if (caps->pp == ACE_CAP_ABSENT)
				caps->pp = offset;
			break;
		case ACE_CAP_ID_SPB:
			if (caps->spb == ACE_CAP_ABSENT)
				caps->spb = offset;
			break;
		case ACE_CAP_ID_DRSM:
			if (caps->drsm == ACE_CAP_ABSENT)
				caps->drsm = offset;
			break;
		default:
			/* A capability the driver does not use is skipped. */
			break;
		}

		/* Moves to the header that this one names. */
		offset = header & ACE_CAP_NEXT_MASK;
	}

	/* Succeeded: every capability the list holds is recorded. */
	return 0;
}

/*
 * Lists the links of the multiple-link capability.
 *
 * The capability's second word holds the number of links less one.  Each
 * link has a block of registers of a fixed size after the capability's own
 * words; an alternate link also has the extended-link pointer, which is not
 * valid on a plain link and is not read there.
 */
int
ace_ml_enumerate(
	uint32_t (*read32)(void *context, uint32_t offset),
	void *context,
	uint32_t bar_size,
	uint32_t ml_offset,
	struct ace_ml_link *links,
	unsigned max,
	unsigned *count)
{
	uint64_t base;
	uint32_t declared;
	uint32_t cap;
	uint32_t leptr;
	unsigned total;
	unsigned i;

	/* Refuses a call that lacks the result count. */
	if (count == NULL)
		return EINVAL;

	/* Reports no link until the whole list has been read. */
	*count = 0;

	/* Refuses a call that lacks the callback or the array. */
	if (read32 == NULL)
		return EINVAL;
	if (links == NULL)
		return EINVAL;

	/* Refuses a capability whose two header words are not readable. */
	if ((ml_offset & 3U) != 0)
		return EINVAL;
	if (ml_offset > bar_size)
		return EINVAL;
	if (bar_size - ml_offset < 8U)
		return EINVAL;

	/*
	 * Takes the number of links from the capability.  The register holds
	 * the count less one, so a count that is not below max is refused
	 * before it is turned into a number of links.
	 */
	declared = read32(context, ml_offset + ACE_ML_REG_COUNT);
	if (declared >= max)
		return EINVAL;
	total = (unsigned)declared + 1U;

	/* Reads the capability word of each link and, if alternate, more. */
	for (i = 0; i < total; i++) {
		/* Refuses a link whose register block is not in the window. */
		base = (uint64_t)ml_offset + ACE_ML_LINK_BASE +
		       (uint64_t)ACE_ML_LINK_STRIDE * i;
		if (base + ACE_ML_LINK_STRIDE > bar_size)
			return EINVAL;

		/* Reads the link's capability word. */
		cap = read32(context, (uint32_t)base + ACE_LINK_REG_LCAP);

		/* Refuses a capability word that reads as all ones. */
		if (cap == 0xFFFFFFFFU)
			return EINVAL;

		/* Describes the link by the capability word. */
		links[i].index = i;
		links[i].offset = (uint32_t)base;
		links[i].cap = cap;
		links[i].leptr = 0;
		links[i].alt = 0;
		links[i].sublinks = 1;
		links[i].id = 0;
		links[i].ptr = 0;

		/* Leaves a plain link as it is, it has no extended pointer. */
		if ((cap & ACE_LCAP_ALT) == 0)
			continue;

		/* Reads the extended-link pointer of an alternate link. */
		leptr = read32(context, (uint32_t)base + ACE_LINK_REG_LEPTR);

		/* Describes the alternate link by its two words. */
		links[i].leptr = leptr;
		links[i].alt = 1;
		links[i].sublinks =
			((cap & ACE_LCAP_SLCOUNT_MASK) >> ACE_LCAP_SLCOUNT_SHIFT) + 1U;
		links[i].id = (leptr >> ACE_LEPTR_ID_SHIFT) & ACE_LEPTR_ID_MASK;
		links[i].ptr = leptr & ACE_LEPTR_PTR_MASK;
	}

	/* Succeeded: publishes the number of links that were read. */
	*count = total;
	return 0;
}

/*
 * Chooses the link that carries SoundWire.
 *
 * Only an alternate link whose extended-link identifier is the SoundWire one
 * qualifies.  A second qualifying link is an error, because the driver has
 * no way to tell which one is meant.
 */
int
ace_ml_find_soundwire(
	const struct ace_ml_link *links,
	unsigned count,
	unsigned *index)
{
	unsigned found;
	unsigned chosen;
	unsigned i;

	/* Refuses a call that lacks the array or the result. */
	if (links == NULL)
		return EINVAL;
	if (index == NULL)
		return EINVAL;

	/* Looks for the alternate links that carry SoundWire. */
	found = 0;
	chosen = 0;
	for (i = 0; i < count; i++) {
		/* Skips a link that is not an alternate SoundWire link. */
		if (links[i].alt == 0)
			continue;
		if (links[i].id != ACE_LEPTR_ID_SDW)
			continue;

		/* Refuses a second SoundWire link, the choice is ambiguous. */
		if (found != 0)
			return EINVAL;

		found = 1;
		chosen = i;
	}

	/* Reports that no link carries SoundWire. */
	if (found == 0)
		return ENODEV;

	/* Succeeded: publishes the position of the SoundWire link. */
	*index = chosen;
	return 0;
}
