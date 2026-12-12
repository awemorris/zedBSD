/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Translation of the MT792x logical register addresses to BAR0 offsets.
 *
 * The chip's registers live in a 32-bit logical address space much larger
 * than BAR0.  Low addresses are BAR offsets; some ranges are fixed windows;
 * the rest is reached by first writing a remap register.  This module only
 * computes what to do; mt792x-mmio performs the accesses and serializes the
 * remap register.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_REMAP_H
#define KERN_DRIVERS_MT792X_REMAP_H

#include <stdint.h>

#include "mt792x-devices.h"

/* How one logical address is reached. */
enum mt792x_remap_kind {
	/* bar_offset is final. */
	MT792X_REMAP_DIRECT = 1,
	/* A fixed window; bar_offset is final. */
	MT792X_REMAP_FIXED = 2,
	/*
	 * Write remap_value to remap_register (a BAR offset), read it back,
	 * then use bar_offset.
	 */
	MT792X_REMAP_L1 = 3,
	/* Reserved for the connac3 L2 sequence. */
	MT792X_REMAP_L2 = 4
};

/* The plan for one access, written by drv_mt792x_remap_translate(). */
struct mt792x_remap_result {
	enum mt792x_remap_kind kind;
	uint32_t bar_offset;
	uint32_t remap_register;
	uint32_t remap_value;
	uint32_t remap_mask;
};

/*
 * Plans the access to one logical address.
 *
 * Order: direct (address < direct_limit); fixed windows in table order (a
 * window covers logical <= address <= logical + size, the end included, but
 * is skipped when bar_offset + 4 would pass bar_size); the L1 ranges.  For
 * L1, remap_value = (address >> 16) << l1_shift, remap_mask = 0xffff <<
 * l1_shift and bar_offset = l1_window + (address & 0xffff).  An address no
 * rule covers is refused; with an L2 register present that is ENOTSUP (the
 * L2 sequence is not built yet), otherwise ERANGE.
 *
 * Returns 0 with *result written; EINVAL for NULL arguments; ERANGE or
 * ENOTSUP as above (the caller logs it and does not access the BAR).  On
 * success bar_offset + 4 <= bar_size.
 */
int drv_mt792x_remap_translate(const struct mt792x_remap_layout *layout,
	uint32_t address, struct mt792x_remap_result *result);

#endif
