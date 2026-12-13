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
	 * Write remap_value into the remap_mask field of remap_register (a
	 * BAR offset), read it back, then use bar_offset.
	 */
	MT792X_REMAP_L1 = 3,
	/*
	 * The two-register sequence of connac3: write remap_value into the
	 * remap_mask field of remap_register (selecting the L2 block), write
	 * second_value (the whole logical address) to second_register (a BAR
	 * offset), read remap_register back, then use bar_offset.
	 */
	MT792X_REMAP_L2 = 4
};

/*
 * The plan for one access, written by drv_mt792x_remap_translate().
 * second_register and second_value are 0 unless kind is MT792X_REMAP_L2.
 */
struct mt792x_remap_result {
	enum mt792x_remap_kind kind;
	uint32_t bar_offset;
	uint32_t remap_register;
	uint32_t remap_value;
	uint32_t remap_mask;
	uint32_t second_register;
	uint32_t second_value;
};

/*
 * Plans the access to one logical address.
 *
 * Order: direct (address < direct_limit); fixed windows in table order (a
 * window covers logical <= address <= logical + size, the end included, but
 * is skipped when bar_offset + 4 would pass bar_size); the L1 ranges; then,
 * when the layout has an L2 register, every other address.  For L1,
 * remap_value = (address >> 16) << l1_shift, remap_mask = 0xffff <<
 * l1_shift and bar_offset = l1_window + (address & 0xffff).  For L2,
 * remap_register, remap_mask and the shift are those of L1, remap_value =
 * (l2_window >> 16) << l1_shift (the L2 block's base), second_register =
 * l2_register, second_value = address and bar_offset = l1_window (the
 * window's first word shows the address the L2 register names).  An
 * address no rule covers is refused with ERANGE (a layout without an L2
 * register).
 *
 * Example (connac3 layout): 0x80000010 gives L2 with remap_register
 * 0x155024, remap_value 0x18500000, remap_mask 0xffff0000, second_register
 * 0x120, second_value 0x80000010, bar_offset 0x130000.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/pci.c (__mt7925_reg_addr, mt7925_reg_map_l1, mt7925_reg_map_l2).
 *
 * Returns 0 with *result written (all fields, the unused ones 0); EINVAL
 * for NULL arguments; ERANGE as above (the caller logs it and does not
 * access the BAR).  On success bar_offset + 4 <= bar_size.
 */
int drv_mt792x_remap_translate(const struct mt792x_remap_layout *layout,
	uint32_t address, struct mt792x_remap_result *result);

#endif
