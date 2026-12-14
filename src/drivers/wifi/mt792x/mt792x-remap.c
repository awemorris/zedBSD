/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x register address translation.
 *
 * Declared in mt792x-remap.h.  The module only decides how one logical
 * address is reached; the accesses themselves are the MMIO module's.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-remap.h"

/*
 * The width of the L1 remap field in bits, and the largest value its low
 * bit position may take so that the field stays inside a 32-bit register.
 */
#define MT792X_REMAP_FIELD_BITS 16U
#define MT792X_REMAP_FIELD_MAX_SHIFT 16U

/* The number of bytes of one register access, which must fit the BAR. */
#define MT792X_REMAP_ACCESS_BYTES 4U

/* The mask of the 16 bits of an address the remap register does not hold. */
#define MT792X_REMAP_LOW_MASK 0x0000ffffU

static int remap_fits(const struct mt792x_remap_layout *layout, uint32_t bar_offset);
static int remap_window_find(const struct mt792x_remap_layout *layout, uint32_t address, uint32_t *bar_offset);
static int remap_l1_covers(const struct mt792x_remap_layout *layout, uint32_t address);
static int remap_l2_plan(const struct mt792x_remap_layout *layout, uint32_t address, struct mt792x_remap_result *plan);

/*
 * Plans the access to one logical address.
 *
 * The plan is the BAR offset to use and, for an address behind the L1
 * window, the remap register write that must come first.
 */
int
drv_mt792x_remap_translate(
	const struct mt792x_remap_layout *layout,
	uint32_t address,
	struct mt792x_remap_result *result)
{
	struct mt792x_remap_result plan;
	uint32_t bar_offset;
	uint32_t low_bits;
	int covered;
	int plan_l2;
	int fits;

	/* Refuses a missing argument. */
	if (layout == NULL)
		return EINVAL;
	if (result == NULL)
		return EINVAL;

	/* Refuses a layout whose window table or L1 field cannot be used. */
	if (layout->windows == NULL && layout->window_count != 0U)
		return EINVAL;
	if (layout->l1_shift > MT792X_REMAP_FIELD_MAX_SHIFT)
		return EINVAL;

	/* Starts a plan that changes no register. */
	plan.kind = MT792X_REMAP_DIRECT;
	plan.bar_offset = 0U;
	plan.remap_register = 0U;
	plan.remap_value = 0U;
	plan.remap_mask = 0U;
	plan.second_register = 0U;
	plan.second_value = 0U;

	/* A low address is a BAR offset already, if its access fits the BAR. */
	if (address < layout->direct_limit) {
		fits = remap_fits(layout, address);
		if (fits == 0)
			return ERANGE;

		plan.bar_offset = address;
		*result = plan;

		/* Succeeded: the address is reached directly. */
		return 0;
	}

	/* Looks for a fixed window that covers the address. */
	covered = remap_window_find(layout, address, &bar_offset);
	if (covered != 0) {
		plan.kind = MT792X_REMAP_FIXED;
		plan.bar_offset = bar_offset;
		*result = plan;

		/* Succeeded: the address is inside a fixed window. */
		return 0;
	}

	/* Looks for an L1 range that covers the address. */
	covered = remap_l1_covers(layout, address);
	if (covered != 0) {
		/*
		 * The remap register takes address bits 31:16 in its field;
		 * the access then lands in the L1 window at the low 16 bits.
		 */
		low_bits = address & MT792X_REMAP_LOW_MASK;
		if (low_bits > 0xffffffffU - layout->l1_window)
			return ERANGE;

		bar_offset = layout->l1_window + low_bits;
		fits = remap_fits(layout, bar_offset);
		if (fits == 0)
			return ERANGE;

		plan.kind = MT792X_REMAP_L1;
		plan.bar_offset = bar_offset;
		plan.remap_register = layout->l1_register;
		plan.remap_value = (address >> MT792X_REMAP_FIELD_BITS) << layout->l1_shift;
		plan.remap_mask = MT792X_REMAP_LOW_MASK << layout->l1_shift;
		*result = plan;

		/* Succeeded: the address is behind the L1 window. */
		return 0;
	}

	/* A chip with an L2 remap reaches every other address through it. */
	if (layout->l2_register != 0U) {
		plan_l2 = remap_l2_plan(layout, address, &plan);
		if (plan_l2 != 0)
			return plan_l2;

		*result = plan;

		/* Succeeded: the address is behind the L2 remap. */
		return 0;
	}

	/* No rule covers the address. */
	return ERANGE;
}

/*
 * Plans an access through the L2 remap.
 *
 * Value(s) referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt7925/
 * pci.c (the L2 branch of the address translation) and regs.h (the L1 remap
 * field and the L2 register).
 * Procedure referenced: the same file (the L2 remap): the L1 field selects the
 * L2 block, the L2 register receives the whole address, and the word is read
 * at the start of the L1 window.
 */
static int
remap_l2_plan(
	const struct mt792x_remap_layout *layout,
	uint32_t address,
	struct mt792x_remap_result *plan)
{
	int fits;

	/* The window's first word shows the address the L2 register names. */
	fits = remap_fits(layout, layout->l1_window);
	if (fits == 0)
		return ERANGE;

	plan->kind = MT792X_REMAP_L2;
	plan->bar_offset = layout->l1_window;
	plan->remap_register = layout->l1_register;
	plan->remap_value = (layout->l2_window >> MT792X_REMAP_FIELD_BITS) << layout->l1_shift;
	plan->remap_mask = MT792X_REMAP_LOW_MASK << layout->l1_shift;
	plan->second_register = layout->l2_register;
	plan->second_value = address;

	/* Succeeded: the plan holds every field. */
	return 0;
}

/* Tells whether a four-byte access at the BAR offset ends inside the BAR. */
static int
remap_fits(
	const struct mt792x_remap_layout *layout,
	uint32_t bar_offset)
{
	/* A BAR smaller than one access holds none. */
	if (layout->bar_size < MT792X_REMAP_ACCESS_BYTES)
		return 0;

	/* The offset must leave room for the whole access. */
	if (bar_offset > layout->bar_size - MT792X_REMAP_ACCESS_BYTES)
		return 0;

	/* The access fits. */
	return 1;
}

/*
 * Finds the first fixed window that covers an address and fits the BAR.
 *
 * A window covers its start up to and including start + size.  One whose
 * mapped offset leaves no room for the access, or overflows, is skipped so a
 * later window or the L1 ranges may still serve the address.
 */
static int
remap_window_find(
	const struct mt792x_remap_layout *layout,
	uint32_t address,
	uint32_t *bar_offset)
{
	const struct mt792x_remap_window *window;
	uint32_t offset_in_window;
	size_t i;
	int fits;

	/* Searches the windows in table order. */
	for (i = 0; i < layout->window_count; i++) {
		window = &layout->windows[i];

		/* An address below the window's start is not in it. */
		if (address < window->logical)
			continue;

		/* The end of the window is included. */
		offset_in_window = address - window->logical;
		if (offset_in_window > window->size)
			continue;

		/* A mapped offset that would wrap is not usable. */
		if (offset_in_window > 0xffffffffU - window->bar)
			continue;

		/* A mapped offset that leaves no room for the access is skipped. */
		fits = remap_fits(layout, window->bar + offset_in_window);
		if (fits == 0)
			continue;

		*bar_offset = window->bar + offset_in_window;

		/* Succeeded: the window serves the address. */
		return 1;
	}

	/* No window serves the address. */
	return 0;
}

/*
 * Tells whether an address is inside one of the L1 ranges.
 *
 * Each range is a start (included) and an end (excluded); an all-zero pair
 * ends the list.
 */
static int
remap_l1_covers(
	const struct mt792x_remap_layout *layout,
	uint32_t address)
{
	size_t count;
	size_t i;

	/* Searches the ranges until the empty pair. */
	count = sizeof(layout->l1_ranges) / sizeof(layout->l1_ranges[0]);
	for (i = 0; i < count; i++) {
		if (layout->l1_ranges[i][0] == 0U && layout->l1_ranges[i][1] == 0U)
			break;

		if (address < layout->l1_ranges[i][0])
			continue;

		if (address >= layout->l1_ranges[i][1])
			continue;

		/* The address is inside the range. */
		return 1;
	}

	/* No range holds the address. */
	return 0;
}
