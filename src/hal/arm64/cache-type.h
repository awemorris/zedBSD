/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arm64 cache type (CTR_EL0) and the rules the cache maintenance
 * draws from it.
 *
 * Pure, with no hardware in it, so a host test can run it.
 */

#ifndef KERN_HAL_ARM64_CACHE_TYPE_H
#define KERN_HAL_ARM64_CACHE_TYPE_H

#include <stdint.h>

/*
 * The CTR_EL0 fields below.
 *
 * Values referenced: Arm Architecture Reference Manual for A-profile
 * architecture (DDI 0487), CTR_EL0 (IminLine at bits 0-3, L1Ip at bits
 * 14-15 with 0b10 VIPT and 0b11 PIPT, DminLine at bits 16-19, IDC at bit
 * 28, DIC at bit 29, bit 31 RES1).
 */

/* CTR_EL0: no data cache clean, and no instruction cache invalidation, needed for coherence. */
#define CTR_IDC ((uint64_t)1U << 28)
#define CTR_DIC ((uint64_t)1U << 29)

/* CTR_EL0: log2 of the smallest instruction and data cache lines, in words. */
#define CTR_IMINLINE_MASK ((uint64_t)15U)

/*
 * CTR_EL0: how the level 1 instruction cache is indexed and tagged.  Only
 * PIPT matters here; a type that is not known to be PIPT is taken as VIPT.
 */
#define CTR_L1IP_MASK ((uint64_t)3U << 14)
#define CTR_L1IP_VIPT ((uint64_t)2U << 14)
#define CTR_L1IP_PIPT ((uint64_t)3U << 14)
#define CTR_DMINLINE_SHIFT 16U
#define CTR_DMINLINE_MASK ((uint64_t)15U << CTR_DMINLINE_SHIFT)

/*
 * Merges one CPU's cache type into a merged one: IDC and DIC stay only if
 * both have them, the instruction cache type only if both have the same,
 * and each smallest line is the smaller of the two.
 */
static __inline uint64_t
arm64_cache_type_merge(
	uint64_t merged,
	uint64_t ctr)
{
	/* What one of the two needs, the merged type needs. */
	if ((ctr & CTR_IDC) == 0)
		merged &= ~CTR_IDC;
	if ((ctr & CTR_DIC) == 0)
		merged &= ~CTR_DIC;
	if ((ctr & CTR_L1IP_MASK) != (merged & CTR_L1IP_MASK))
		merged = (merged & ~CTR_L1IP_MASK) | CTR_L1IP_VIPT;

	/* Each loop steps by the smaller line. */
	if ((ctr & CTR_IMINLINE_MASK) < (merged & CTR_IMINLINE_MASK))
		merged = (merged & ~CTR_IMINLINE_MASK) | (ctr & CTR_IMINLINE_MASK);
	if ((ctr & CTR_DMINLINE_MASK) < (merged & CTR_DMINLINE_MASK))
		merged = (merged & ~CTR_DMINLINE_MASK) | (ctr & CTR_DMINLINE_MASK);

	/* Succeeded: the type that suits both. */
	return merged;
}

/*
 * Leaves out of a cache type what may be used only once every CPU is up:
 * IDC and DIC, and an instruction cache type of PIPT.
 */
static __inline uint64_t
arm64_cache_type_unconfirmed(
	uint64_t ctr)
{
	return (ctr & ~(CTR_IDC | CTR_DIC | CTR_L1IP_MASK)) | CTR_L1IP_VIPT;
}

/* How instruction caches are brought in step with bytes written as data. */
enum arm64_icache_sync {
	ARM64_ICACHE_SYNC_NONE,		/* no CPU needs its instruction cache invalidated */
	ARM64_ICACHE_SYNC_BY_ADDRESS,	/* the lines of the range, by its address */
	ARM64_ICACHE_SYNC_WHOLE		/* every line of every instruction cache */
};

/*
 * Chooses how instruction caches are invalidated for a range.
 *
 * With DIC on every CPU, none needs it.  An invalidation by one address
 * drops every line of the bytes there, whatever address they are fetched
 * by, only in a PIPT instruction cache: a VIPT one may keep lines of the
 * same bytes under another address, so any other type is invalidated
 * whole.
 */
static __inline enum arm64_icache_sync
arm64_cache_type_icache_sync(
	uint64_t ctr)
{
	/* No CPU's instruction cache needs invalidating. */
	if ((ctr & CTR_DIC) != 0)
		return ARM64_ICACHE_SYNC_NONE;

	/* Every CPU's instruction cache is tagged by the physical address. */
	if ((ctr & CTR_L1IP_MASK) == CTR_L1IP_PIPT)
		return ARM64_ICACHE_SYNC_BY_ADDRESS;

	/* An instruction cache that may hold the bytes under another address. */
	return ARM64_ICACHE_SYNC_WHOLE;
}

/*
 * Tells whether an earlier synchronization of a frame's instruction
 * stream holds for any later mapping of it, as long as its bytes have not
 * changed.
 *
 * That is so when no CPU needs its instruction cache invalidated (DIC), or
 * when every CPU's instruction cache is PIPT, since the earlier
 * invalidation by the direct map's address dropped the lines of the frame
 * whatever address code reaches it by.
 */
static __inline int
arm64_cache_type_isync_holds(
	uint64_t ctr)
{
	/* Holds where no line of the frame can stay under another address. */
	return arm64_cache_type_icache_sync(ctr) != ARM64_ICACHE_SYNC_WHOLE;
}

#endif
