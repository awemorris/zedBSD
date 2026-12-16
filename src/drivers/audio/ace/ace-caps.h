/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Parsing of the controller's capability list and of the multiple-link
 * capability, and the choice of the SoundWire link.
 *
 * The functions read registers only through a callback and keep no state, so
 * they can be run against a fabricated register image.
 */

#ifndef ACE_CAPS_H
#define ACE_CAPS_H

#include <stddef.h>
#include <stdint.h>

/*
 * The offset recorded for a capability the list does not contain.
 */
#define ACE_CAP_ABSENT 0xFFFFFFFFU

/*
 * The most capability headers a list may hold before it is called corrupt.
 */
#define ACE_CAPS_MAX 11U

/*
 * The most links the multiple-link capability may describe.
 */
#define ACE_ML_LINKS_MAX 8U

/*
 * The offsets of the capabilities found in the controller's list.
 *
 * One instance stands for one walk of the list; it is filled by
 * ace_caps_walk and copied into the controller, which keeps it for its life.
 * An absent capability has the offset ACE_CAP_ABSENT.
 */
struct ace_caps {
	/* fields: begin */
	unsigned reserved;
	uint32_t gts;		/* offset of the global time stamp capability */
	uint32_t ml;		/* offset of the multiple-link capability */
	uint32_t pp;		/* offset of the processing pipe capability */
	uint32_t spb;		/* offset of the software position capability */
	uint32_t drsm;		/* offset of the DMA resume capability */
	/* fields: end */
};

/*
 * One link of the multiple-link capability.
 *
 * One instance stands for one entry returned by ace_ml_enumerate; it holds
 * the link's capability word, its extended-link pointer and the offset of
 * its register block.
 */
struct ace_ml_link {
	/* fields: begin */
	unsigned reserved;
	unsigned index;		/* the position of the link in the capability */
	uint32_t offset;	/* offset of the link's register block */
	uint32_t cap;		/* the link capability word as read */
	uint32_t leptr;		/* the extended-link pointer word, 0 unless alt */
	unsigned alt;		/* nonzero for an alternate (extended) link */
	unsigned sublinks;	/* the number of sublinks, 1 unless alt */
	unsigned id;		/* the extended-link identifier, 0 unless alt */
	uint32_t ptr;		/* offset of the extended link, 0 unless alt */
	/* fields: end */
};

/*
 * Walks the controller's capability list and records where each capability
 * lives.
 *
 * Input: read32 reads a 32-bit register at an offset and is not NULL;
 * context is passed to it; bar_size is the size in bytes of the register
 * window; caps is not NULL.
 * Output: on success every capability found is recorded in caps and the rest
 * hold ACE_CAP_ABSENT.  On error caps is unspecified.
 * Precondition: the controller is out of reset.
 * Errors: EINVAL when the list is corrupt (an offset outside the window,
 * pointing backwards, repeated, a header reading all ones, or more than
 * ACE_CAPS_MAX entries) or an argument is NULL.
 * Spec: High Definition Audio Specification 1.0a for the register layout;
 * the capability header layout is vendor specific.
 * Untrusted input: the register content is arbitrary; every offset is
 * checked against bar_size before it is read and the walk always
 * terminates.
 * Locks: none required; the callback must be safe to call from the caller's
 * context.
 */
int
ace_caps_walk(
	uint32_t (*read32)(void *context, uint32_t offset),
	void *context,
	uint32_t bar_size,
	struct ace_caps *caps);

/*
 * Lists the links of the multiple-link capability.
 *
 * Input: read32, context and bar_size as in ace_caps_walk; ml_offset is the
 * offset of the multiple-link capability; links is an array of max entries;
 * count is not NULL.
 * Output: on success *count entries of links are filled in the order of the
 * link number.  On error *count is 0.
 * Precondition: ml_offset came from ace_caps_walk.
 * Errors: EINVAL when the capability is corrupt, a link block lies outside
 * the window or the link count exceeds max.
 * Spec: High Definition Audio Specification 1.0a for the register layout;
 * the multiple-link layout is vendor specific.
 * Untrusted input: the register content is arbitrary; every offset is
 * checked against bar_size and the loop is bounded by max.
 * Locks: none required.
 */
int
ace_ml_enumerate(
	uint32_t (*read32)(void *context, uint32_t offset),
	void *context,
	uint32_t bar_size,
	uint32_t ml_offset,
	struct ace_ml_link *links,
	unsigned max,
	unsigned *count);

/*
 * Chooses the link that carries SoundWire.
 *
 * Input: links is an array of count entries from ace_ml_enumerate; index is
 * not NULL.
 * Output: on success *index is the position of the SoundWire link in links.
 * Precondition: none.
 * Errors: ENODEV when no link has the alternate-link flag with the
 * SoundWire extended-link identifier, EINVAL when two links qualify or an
 * argument is NULL.
 * Spec: none; vendor specific layout.
 * Untrusted input: entries are only compared, never used as offsets.
 * Locks: none required.
 */
int
ace_ml_find_soundwire(
	const struct ace_ml_link *links,
	unsigned count,
	unsigned *index);

#endif
