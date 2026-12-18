/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The encodings of the xe device's memory (see memory.h): GGTT entries,
 * page-table entries, the stolen memory's size codes and the size of the
 * firmware's lit plane.
 */

#include "memory.h"
#include "regs.h"

#include <uapi/errno.h>

/* The address bits below a page, which a page's address leaves clear. */
#define XE_PAGE_OFFSET_MASK		((uint64_t)XE_PAGE_BYTES - 1U)

/* The levels below the root whose entries may hold a page: 4 KiB, 2 MiB, 1 GiB. */
#define XE_PT_LEVEL_SPAN_SHIFT		12U

/* The plane tilings whose stride and row height the driver knows. */
#define XE_PLANE_TILING_LINEAR		0U
#define XE_PLANE_TILING_X		1U
#define XE_PLANE_TILING_Y		4U
#define XE_PLANE_TILING_4		5U

/*
 * A Tile4 tile is a page: 128 bytes (32 pixels of 4 bytes) wide, 32 rows
 * high.  A row of the display page table has at least 8 entries.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_fb.c
 * (plane_view_dst_stride_tiles(): the least is 8 tiles).
 */
#define XE_DPT_TILE_ROW_BYTES		128U
#define XE_DPT_TILE_ROWS		32U
#define XE_DPT_ROW_MIN			8U

static uint64_t xe_pt_pat_bits(unsigned pat_index, unsigned level);

/*
 * Encodes a GGTT entry for a page.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ggtt.c
 * (xelp_ggtt_pte_flags(), xelpg_ggtt_pte_flags()).
 */
int
drv_xe_ggtt_entry(
	uint64_t address,
	unsigned pat_index,
	unsigned device_memory,
	uint64_t *entry)
{
	uint64_t value;

	/* A GGTT entry names a whole page with one of four attributes. */
	if ((address & ~XE_GGTT_ADDRESS_MASK) != 0U)
		return EINVAL;
	if (pat_index >= XE_GGTT_PAT_LIMIT)
		return EINVAL;

	/* The page, present. */
	value = address | XE_GGTT_PRESENT;

	/* A stolen page is named by its offset from the stolen base. */
	if (device_memory != 0U)
		value |= XE_GGTT_DEVICE_MEMORY;

	/* The attribute index, one bit at a time. */
	if ((pat_index & 1U) != 0U)
		value |= XE_GGTT_PAT_BIT0;
	if ((pat_index & 2U) != 0U)
		value |= XE_GGTT_PAT_BIT1;

	/* Succeeded: the entry. */
	*entry = value;
	return 0;
}

/*
 * Encodes a page-table entry that maps a page at a level.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_vm.c
 * (pte_encode_pat_index(), pte_encode_ps(), xelp_pte_encode_addr()).
 */
int
drv_xe_pt_page_entry(
	uint64_t address,
	unsigned level,
	unsigned pat_index,
	unsigned writable,
	uint64_t *entry)
{
	uint64_t value;
	uint64_t span;

	/* Only the three lowest levels map pages, and an index has five bits. */
	if (level > XE_PT_LARGE_LEVEL_MAX)
		return EINVAL;
	if (pat_index >= XE_PT_PAT_LIMIT)
		return EINVAL;

	/* The address is a page of the level's size within the address bits. */
	span = drv_xe_pt_entry_span(level);
	if ((address & (span - 1U)) != 0U)
		return EINVAL;
	if ((address & ~XE_PT_ADDRESS_MASK) != 0U)
		return EINVAL;

	/* The page, present, writable unless asked otherwise. */
	value = address | XE_PT_PRESENT;
	if (writable != 0U)
		value |= XE_PT_WRITABLE;

	/* A 2 MiB or 1 GiB page says it is a page and not a table. */
	if (level != 0U)
		value |= XE_PT_LARGE_PAGE;

	/* The attribute index, whose bit 2 moves with the page's size. */
	value |= xe_pt_pat_bits(pat_index, level);

	/* Succeeded: the entry. */
	*entry = value;
	return 0;
}

/*
 * Encodes a page-table entry that points at a table one level down.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_vm.c
 * (pde_encode_pat_index(), xelp_pde_encode_bo()).
 */
int
drv_xe_pt_table_entry(
	uint64_t table_address,
	unsigned pat_index,
	uint64_t *entry)
{
	uint64_t value;

	/* A table is a page, and a table entry has two attribute bits. */
	if ((table_address & ~XE_PT_ADDRESS_MASK) != 0U)
		return EINVAL;
	if (pat_index >= XE_GGTT_PAT_LIMIT)
		return EINVAL;

	/* The table, present and writable through, with its attribute. */
	value = table_address | XE_PT_PRESENT | XE_PT_WRITABLE;
	if ((pat_index & 1U) != 0U)
		value |= XE_PT_PAT_BIT0;
	if ((pat_index & 2U) != 0U)
		value |= XE_PT_PAT_BIT1;

	/* Succeeded: the entry. */
	*entry = value;
	return 0;
}

/*
 * Encodes the entry an unused address takes at a level that maps pages.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pt.c
 * (__xe_pt_empty_pte(): a null page of the level, with the cached index).
 */
uint64_t
drv_xe_pt_null_entry(
	unsigned level,
	unsigned pat_index)
{
	uint64_t value;

	/* A present, writable null page of address zero reads zeros and drops writes. */
	value = XE_PT_PRESENT | XE_PT_WRITABLE | XE_PT_NULL;

	/* A 2 MiB or 1 GiB null page says it is a page. */
	if (level != 0U)
		value |= XE_PT_LARGE_PAGE;

	/* The attribute index, as for a mapped page. */
	value |= xe_pt_pat_bits(pat_index, level);

	/* The entry. */
	return value;
}

/*
 * Reports the index of an address's entry in a table of a level.
 */
unsigned
drv_xe_pt_index(
	uint64_t address,
	unsigned level)
{
	unsigned shift;

	/* A level resolves nine bits above those of the levels below it. */
	shift = XE_PT_LEVEL_SPAN_SHIFT + level * XE_TABLE_INDEX_BITS;

	/* The index. */
	return (unsigned)((address >> shift) & (XE_TABLE_ENTRIES - 1U));
}

/*
 * Reports how many bytes of address one entry of a level covers.
 */
uint64_t
drv_xe_pt_entry_span(
	unsigned level)
{
	/* A level-0 entry covers a page, each level up 512 times more. */
	return ((uint64_t)1) << (XE_PT_LEVEL_SPAN_SHIFT + level * XE_TABLE_INDEX_BITS);
}

/*
 * Chooses where the data stolen memory lies in system memory.
 *
 * Some devices give 0 in the PCI function's base and the address in the
 * device's own register; the register is then the answer.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ttm_stolen_mgr.c
 * (detect_bar2_integrated(), DSMBASE) and drivers/gpu/drm/i915/i915_gem_stolen.c
 * (BSM).
 */
uint64_t
drv_xe_stolen_physical(
	uint32_t bsm_low,
	uint32_t bsm_high,
	uint64_t dsm_register,
	unsigned *from_register)
{
	uint64_t base;

	*from_register = 0U;

	/* The PCI function's base, where it is given. */
	base = (bsm_low & XE_PCI_BSM_MASK) | ((uint64_t)bsm_high << 32);
	if (base != 0U)
		return base;

	/* Otherwise the device's own register. */
	base = dsm_register & XE_DSMBASE_MASK;
	if (base != 0U)
		*from_register = 1U;
	return base;
}

/*
 * Decodes the stolen memory's size and the microcontrollers' part of it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ttm_stolen_mgr.c
 * (detect_bar2_integrated(), get_wopcm_size()).
 */
int
drv_xe_stolen_decode(
	uint32_t memory_control,
	uint64_t reserved,
	uint64_t *stolen_bytes,
	uint64_t *reserved_bytes)
{
	unsigned table_code;
	unsigned stolen_code;
	unsigned reserved_code;

	/* The GGTT's table must be 8 MiB, the 4 GiB the driver expects. */
	table_code = (memory_control >> XE_MEMORY_CONTROL_GGMS_SHIFT) & XE_MEMORY_CONTROL_GGMS_MASK;
	if (table_code != XE_MEMORY_CONTROL_GGMS_8MIB)
		return EINVAL;

	/* The stolen size comes in 32 MiB steps from 0 to 4, or in 4 MiB steps from 0xf0 to 0xfe. */
	stolen_code = (memory_control >> XE_MEMORY_CONTROL_GMS_SHIFT) & XE_MEMORY_CONTROL_GMS_MASK;
	if (stolen_code <= 0x04U) {
		*stolen_bytes = (uint64_t)stolen_code * 32U * 1024U * 1024U;
	} else if (stolen_code >= 0xf0U && stolen_code <= 0xfeU) {
		*stolen_bytes = (uint64_t)(stolen_code - 0xf0U + 1U) * 4U * 1024U * 1024U;
	} else {
		return ENODEV;
	}

	/* The microcontrollers' part: codes 0 to 3 are 1 to 8 MiB, 5 and 6 are 16 and 32 MiB. */
	reserved_code = (unsigned)((reserved >> XE_STOLEN_RESERVED_SIZE_SHIFT) & XE_STOLEN_RESERVED_SIZE_MASK);
	if (reserved_code <= 3U) {
		*reserved_bytes = ((uint64_t)1 << reserved_code) * 1024U * 1024U;
	} else if (reserved_code == 5U || reserved_code == 6U) {
		*reserved_bytes = ((uint64_t)1 << (reserved_code - 1U)) * 1024U * 1024U;
	} else {
		return ENODEV;
	}

	/* A part larger than the whole is a misread. */
	if (*reserved_bytes > *stolen_bytes)
		return ENODEV;

	/* Succeeded: both sizes. */
	return 0;
}

/*
 * Works out how many bytes of GGTT a lit plane reads.
 *
 * The stride counts 64-byte units for a linear surface and tile widths for
 * a tiled one, and a tiled surface is read in whole rows of tiles.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (PLANE_CTL_TILED_LINEAR, PLANE_CTL_TILED_X, PLANE_CTL_TILED_Y,
 * PLANE_CTL_TILED_4) and drivers/gpu/drm/i915/display/intel_fb.c
 * (intel_tile_width_bytes(), intel_tile_height(): X tiles 512 bytes by 8
 * rows, Y and 4 tiles 128 bytes by 32 rows, in 4 KiB tiles).
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (skl_get_initial_plane_config(), skl_plane_stride_mult()).
 */
int
drv_xe_plane_bytes(
	uint32_t control,
	uint32_t stride,
	uint32_t size,
	uint64_t *bytes)
{
	unsigned tiling;
	uint64_t unit;
	uint64_t rows;
	uint64_t row_height;
	uint64_t pitch;

	/* A plane that is off reads nothing. */
	if ((control & XE_PLANE_ENABLED) == 0U)
		return EINVAL;

	/* The tiling sets the stride's unit and the rows read together. */
	tiling = (control >> XE_PLANE_TILING_SHIFT) & XE_PLANE_TILING_MASK;

	/* Picks the stride unit and the row height of the tiling. */
	switch (tiling) {
	case XE_PLANE_TILING_LINEAR:
		unit = 64U;
		row_height = 1U;
		break;
	case XE_PLANE_TILING_X:
		unit = 512U;
		row_height = 8U;
		break;
	case XE_PLANE_TILING_Y:
	case XE_PLANE_TILING_4:
		unit = 128U;
		row_height = 32U;
		break;
	default:
		return EINVAL;
	}

	/* The bytes between rows, and the rows the plane shows rounded up to whole tile rows. */
	pitch = (uint64_t)(stride & XE_PLANE_STRIDE_MASK) * unit;
	rows = (uint64_t)((size >> XE_PLANE_HEIGHT_SHIFT) & XE_PLANE_HEIGHT_MASK) + 1U;
	rows = (rows + row_height - 1U) / row_height * row_height;

	/* A plane without a stride reads nothing the driver can keep. */
	if (pitch == 0U)
		return EINVAL;

	/* Succeeded: the bytes the plane reads. */
	*bytes = pitch * rows;
	return 0;
}

/* Reports the attribute bits of a page entry, whose index bit 2 moves with the page's size. */
static uint64_t
xe_pt_pat_bits(
	unsigned pat_index,
	unsigned level)
{
	uint64_t bits;

	/* Bits 0 and 1 of the index. */
	bits = 0U;
	if ((pat_index & 1U) != 0U)
		bits |= XE_PT_PAT_BIT0;
	if ((pat_index & 2U) != 0U)
		bits |= XE_PT_PAT_BIT1;

	/* Bit 2 is bit 7 of a 4 KiB entry; a larger page uses bit 7 to say it is one. */
	if ((pat_index & 4U) != 0U) {
		if (level == 0U) {
			bits |= XE_PT_PAT_BIT2_SMALL;
		} else {
			bits |= XE_PT_PAT_BIT2_LARGE;
		}
	}

	/* Bits 3 and 4 of the index. */
	if ((pat_index & 8U) != 0U)
		bits |= XE_PT_PAT_BIT3;
	if ((pat_index & 16U) != 0U)
		bits |= XE_PT_PAT_BIT4;

	/* The bits. */
	return bits;
}

/*
 * Reports the tiles in a row of a Tile4 frame's display page table.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_fb.c (intel_fb_needs_pot_stride_remap(),
 * plane_view_dst_stride_tiles(): a power of two, at least 8, from the
 * frame's width in tiles; plane_view_scanout_stride(): the plane is given
 * the frame's own stride in tiles).
 */
uint32_t
drv_xe_dpt_tile4_pitch(
	uint32_t width,
	uint32_t stride)
{
	uint64_t width_tiles;
	uint64_t src_tiles;
	uint64_t pitch;

	/* The frame's tiles across, and the stride's. */
	width_tiles = ((uint64_t)width * 4U + XE_DPT_TILE_ROW_BYTES - 1U) / XE_DPT_TILE_ROW_BYTES;
	src_tiles = stride / XE_DPT_TILE_ROW_BYTES;
	if (width_tiles == 0U || (stride % XE_DPT_TILE_ROW_BYTES) != 0U || src_tiles < width_tiles)
		return 0U;

	/* The width's count rounded up to a power of two, at least 8. */
	pitch = XE_DPT_ROW_MIN;
	while (pitch < width_tiles)
		pitch <<= 1;

	/* The plane is given the stride, which the display rounds the same way: a stride that rounds higher is unserved. */
	if (src_tiles > pitch)
		return 0U;

	/* Succeeded: the row of the table. */
	return (uint32_t)pitch;
}

/*
 * Reports the bytes of a Tile4 frame's display page table: an entry of
 * 8 bytes for each of a row's tiles, for each row of tiles.
 */
uint64_t
drv_xe_dpt_tile4_bytes(
	uint32_t width,
	uint32_t stride,
	uint32_t height)
{
	uint64_t pitch;
	uint64_t rows;
	uint64_t bytes;

	/* A stride the table cannot serve has no table. */
	pitch = drv_xe_dpt_tile4_pitch(width, stride);
	if (pitch == 0U)
		return 0U;

	/* The rows of tiles, the height rounded up to whole tiles. */
	rows = ((uint64_t)height + XE_DPT_TILE_ROWS - 1U) / XE_DPT_TILE_ROWS;

	/* Succeeded: the entries, in whole pages. */
	bytes = pitch * rows * 8U;
	return (bytes + XE_PAGE_BYTES - 1U) & ~((uint64_t)XE_PAGE_BYTES - 1U);
}

/*
 * Fills a Tile4 frame's display page table.  The display reads the entry
 * of the tile in column i of row of tiles t at t times the row's pitch
 * plus i and ignores the entries past the width.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/display/xe_fb_pin.c (write_dpt_remapped(): the tiles
 * of a row, then the row's padding skipped).
 */
int
drv_xe_dpt_tile4_fill(
	uint64_t *table,
	uint64_t bus_address,
	uint32_t width,
	uint32_t stride,
	uint32_t height,
	unsigned pat_index)
{
	uint64_t pitch;
	uint64_t rows;
	uint64_t width_tiles;
	uint64_t src_tiles;
	uint64_t row;
	uint64_t column;
	uint64_t entry;
	int error;

	/* A stride the table cannot serve has no table. */
	pitch = drv_xe_dpt_tile4_pitch(width, stride);
	if (pitch == 0U)
		return EINVAL;

	/* The tiles of a row, those the frame's width needs, and the stride's. */
	width_tiles = ((uint64_t)width * 4U + XE_DPT_TILE_ROW_BYTES - 1U) / XE_DPT_TILE_ROW_BYTES;
	src_tiles = stride / XE_DPT_TILE_ROW_BYTES;
	rows = ((uint64_t)height + XE_DPT_TILE_ROWS - 1U) / XE_DPT_TILE_ROWS;

	/* Each row of tiles: its tiles' pages, then padding that the display ignores. */
	for (row = 0U; row < rows; row++) {
		for (column = 0U; column < pitch; column++) {
			/* Past the width the entry is unused. */
			if (column >= width_tiles) {
				table[row * pitch + column] = 0U;
				continue;
			}

			/* The page of the tile: a row of tiles is the stride's tiles in a run of pages. */
			error = drv_xe_ggtt_entry(bus_address + (row * src_tiles + column) * XE_PAGE_BYTES, pat_index, 0U, &entry);
			if (error != 0)
				return error;

			table[row * pitch + column] = entry;
		}
	}

	/* Succeeded: the table maps every tile the plane reads. */
	return 0;
}
