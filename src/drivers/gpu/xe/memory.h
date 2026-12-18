/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe device's memory: the stolen memory, the global GTT, the page
 * attributes, the kernel's objects and the per-process page tables.
 *
 * The integrated GPU has no memory of its own.  The firmware sets aside a
 * part of system memory, the stolen memory, which the GPU reaches through
 * the GGTT entries marked device memory and the CPU through BAR 2; the
 * microcontrollers keep its top.  Every other page the GPU uses is system
 * memory the kernel allocates.  Each GGTT or page-table entry names a page
 * attribute index, which selects caching and coherency from the table each
 * GT is programmed with; the kernel's objects use the cached coherent
 * index, so the CPU and the GPU see each other's writes without a flush.
 *
 * The firmware's display reads its framebuffer through GGTT entries the
 * firmware wrote.  Those entries and the stolen pages they name are kept:
 * the GGTT is cleared around them, so the firmware's picture stays.
 *
 * The encoders and the range bookkeeping (pte.c, range.c) touch no
 * hardware, so the host tests use them as they are.
 */

#ifndef DRIVERS_GPU_XE_MEMORY_H
#define DRIVERS_GPU_XE_MEMORY_H

#include <stddef.h>
#include <stdint.h>

/* The page every GGTT and page-table entry maps. */
#define XE_PAGE_BYTES			4096U

/* How many entries one page-table page holds, and how many address bits it resolves. */
#define XE_TABLE_ENTRIES		512U
#define XE_TABLE_INDEX_BITS		9U

/* The most ranges one range set records: firmware ranges and objects together. */
#define XE_RANGE_SET_MAX		512U

/*
 * The fields of a GGTT entry: present, device memory (a stolen page named
 * by its offset from the stolen base rather than a bus address), the two
 * page attribute bits, and the address bits.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gtt_defs.h
 * (XE_PAGE_PRESENT, XE_GGTT_PTE_DM, XELPG_GGTT_PTE_PAT0,
 * XELPG_GGTT_PTE_PAT1) and drivers/gpu/drm/xe/xe_ggtt.c
 * (xelpg_ggtt_pte_flags(): indices 0 to 3 only).
 */
#define XE_GGTT_PRESENT			0x0000000000000001ULL
#define XE_GGTT_DEVICE_MEMORY		0x0000000000000002ULL
#define XE_GGTT_PAT_BIT0		0x0010000000000000ULL
#define XE_GGTT_PAT_BIT1		0x0020000000000000ULL
#define XE_GGTT_ADDRESS_MASK		0x00003ffffffff000ULL
#define XE_GGTT_PAT_LIMIT		4U

/*
 * The fields of a page-table entry: present, writable, the page attribute
 * bits (bit 2 of the index sits in bit 7 of a 4 KiB entry but in bit 12 of
 * a 2 MiB or 1 GiB one, where bit 7 says the entry is a page), the null
 * bit that makes a page read zeros and drop writes, and the address bits.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_gtt_defs.h
 * (XE_PAGE_PRESENT, XE_PAGE_RW, XE_PPGTT_PTE_PAT0, XE_PPGTT_PTE_PAT1,
 * XE_PPGTT_PTE_PAT2, XE_PPGTT_PDE_PDPE_PAT2, XELPG_PPGTT_PTE_PAT3,
 * XE2_PPGTT_PTE_PAT4, XE_PDE_PS_2M, XE_PDPE_PS_1G, XE_PTE_NULL,
 * XE_PPGTT_PTE_DM).
 */
#define XE_PT_PRESENT			0x0000000000000001ULL
#define XE_PT_WRITABLE			0x0000000000000002ULL
#define XE_PT_PAT_BIT0			0x0000000000000008ULL
#define XE_PT_PAT_BIT1			0x0000000000000010ULL
#define XE_PT_PAT_BIT2_SMALL		0x0000000000000080ULL
#define XE_PT_PAT_BIT2_LARGE		0x0000000000001000ULL
#define XE_PT_PAT_BIT3			0x4000000000000000ULL
#define XE_PT_PAT_BIT4			0x2000000000000000ULL
#define XE_PT_LARGE_PAGE		0x0000000000000080ULL
#define XE_PT_NULL			0x0000000000000200ULL
#define XE_PT_DEVICE_MEMORY		0x0000000000000800ULL
#define XE_PT_ADDRESS_MASK		0x00003ffffffff000ULL
#define XE_PT_PAT_LIMIT			32U

/* The highest level whose entry may map a page itself (1 GiB at level 2). */
#define XE_PT_LARGE_LEVEL_MAX		2U

/* What a recorded range of a range set stands for. */
enum xe_range_kind {
	XE_RANGE_OBJECT = 0,
	XE_RANGE_FIRMWARE
};

/* One recorded range: its first byte, the byte past its end, and what holds it. */
struct xe_range {
	uint64_t first;
	uint64_t end;
	enum xe_range_kind kind;
};

/*
 * What one used run of the GGTT maps, kept for drv_xe_ggtt_restore() to
 * write the run's entries back after the table was lost (a sleep).
 *
 * The run starts at ggtt_address and is bytes long (whole pages); its
 * pages map address onward, page after page: a bus address of system
 * memory, or with device_memory the address a stolen page's entry names
 * (counted from the start of BAR 2; a firmware plane's run of stolen
 * pages), each with pat_index.  A GGTT
 * range may hold several records (a firmware plane's range is kept as
 * the runs its entries name).  The records hang from the device's memory
 * in a list (next), allocated by the bind and freed by the unbind, under
 * the GGTT lock.
 */
struct xe_ggtt_binding {
	struct xe_ggtt_binding *next;
	uint64_t ggtt_address;
	uint64_t address;
	uint64_t bytes;
	unsigned pat_index;
	unsigned device_memory;
};

/*
 * The used ranges of one address space (the GGTT, or the stolen memory),
 * kept sorted and apart.
 *
 * The space runs from first to end; whatever no range covers is a hole.
 * The owner serializes every call.
 */
struct xe_range_set {
	uint64_t first;
	uint64_t end;
	unsigned count;
	struct xe_range ranges[XE_RANGE_SET_MAX];
};

/*
 * Starts a range set over [first, end) with nothing used.
 */
void
drv_xe_range_set_init(
	struct xe_range_set *set,
	uint64_t first,
	uint64_t end);

/*
 * Records a range at a given place.  Returns 0, EINVAL for an empty range
 * or one outside the space, EEXIST when it overlaps a recorded one, or
 * ENOSPC when the set is full.
 */
int
drv_xe_range_reserve(
	struct xe_range_set *set,
	uint64_t first,
	uint64_t bytes,
	enum xe_range_kind kind);

/*
 * Finds and records the lowest free range of the size and alignment (a
 * power of two).  Returns 0 with its first byte, EINVAL, or ENOSPC.
 */
int
drv_xe_range_allocate(
	struct xe_range_set *set,
	uint64_t bytes,
	uint64_t alignment,
	enum xe_range_kind kind,
	uint64_t *first);

/*
 * Forgets the range that starts at first.  Returns 0 or ENOENT.
 */
int
drv_xe_range_release(
	struct xe_range_set *set,
	uint64_t first);

/*
 * Reports the first hole at or after from: 0 with its bounds, or ENOENT.
 */
int
drv_xe_range_next_hole(
	const struct xe_range_set *set,
	uint64_t from,
	uint64_t *first,
	uint64_t *end);

/*
 * Encodes a GGTT entry for a page: a bus address of system memory, or,
 * with device_memory, an offset from the stolen base.  Returns 0, or
 * EINVAL for an address that is not a page or a page attribute index a
 * GGTT entry cannot name.
 */
int
drv_xe_ggtt_entry(
	uint64_t address,
	unsigned pat_index,
	unsigned device_memory,
	uint64_t *entry);

/*
 * Encodes a page-table entry that maps a page at a level: 4 KiB at level
 * 0, 2 MiB at level 1, 1 GiB at level 2.  Returns 0, or EINVAL.
 */
int
drv_xe_pt_page_entry(
	uint64_t address,
	unsigned level,
	unsigned pat_index,
	unsigned writable,
	uint64_t *entry);

/*
 * The tiles in a row of the display page table that maps a Tile4 frame
 * (the display reads a tiled frame through the table with a row of the
 * tiles' count rounded up to a power of two, at least 8): the frame's
 * width in tiles of 32 pixels of 4 bytes rounded up like that.  The plane
 * is given the frame's own stride in tiles, which the display rounds the
 * same way, so 0 is returned for a frame whose stride would round
 * differently, which the table cannot serve.
 */
uint32_t
drv_xe_dpt_tile4_pitch(
	uint32_t width,
	uint32_t stride);

/* The bytes of the display page table of a Tile4 frame of the given width and height, whole pages (0 for a stride it cannot serve). */
uint64_t
drv_xe_dpt_tile4_bytes(
	uint32_t width,
	uint32_t stride,
	uint32_t height);

/*
 * Fills the display page table of a Tile4 frame whose first page is at a
 * bus address: each row of the table has pitch entries, the first of
 * them the frame's tiles of that row of tiles (GGTT-format entries) and the
 * rest unused, left zero.  Returns 0, or EINVAL for a stride the table
 * cannot serve or the encoding's.
 */
int
drv_xe_dpt_tile4_fill(
	uint64_t *table,
	uint64_t bus_address,
	uint32_t width,
	uint32_t stride,
	uint32_t height,
	unsigned pat_index);

/*
 * Encodes a page-table entry that points at a table one level down.
 * Returns 0, or EINVAL (a table entry names only indices 0 to 3).
 */
int
drv_xe_pt_table_entry(
	uint64_t table_address,
	unsigned pat_index,
	uint64_t *entry);

/*
 * Encodes the entry an unused address takes at a level that maps pages
 * (0 to 2): a null page, which reads zeros and drops writes.
 */
uint64_t
drv_xe_pt_null_entry(
	unsigned level,
	unsigned pat_index);

/*
 * Reports the index of an address's entry in a table of a level.
 */
unsigned
drv_xe_pt_index(
	uint64_t address,
	unsigned level);

/*
 * Reports how many bytes of address one entry of a level covers.
 */
uint64_t
drv_xe_pt_entry_span(
	unsigned level);

/*
 * Decodes the stolen memory's size from the graphics memory control and
 * the microcontrollers' part of it from the reserved register.  Returns 0,
 * EINVAL when the GGTT's table is not 8 MiB, or ENODEV when a size code is
 * unknown.
 */
int
drv_xe_stolen_decode(
	uint32_t memory_control,
	uint64_t reserved,
	uint64_t *stolen_bytes,
	uint64_t *reserved_bytes);

/*
 * Chooses where the data stolen memory lies in system memory: the PCI
 * function's base of it (the two config words) where that is not 0, else
 * the device's own register (all 64 bits read).  Returns the address with
 * its low 20 bits dropped, or 0 when neither names one; *from_register is
 * set to 1 when the register's value was used.
 */
uint64_t
drv_xe_stolen_physical(
	uint32_t bsm_low,
	uint32_t bsm_high,
	uint64_t dsm_register,
	unsigned *from_register);

/*
 * Works out how many bytes of GGTT a lit plane reads from its control,
 * stride and size registers.  Returns 0, or EINVAL for a plane that is not
 * enabled or whose tiling the driver does not know.
 */
int
drv_xe_plane_bytes(
	uint32_t control,
	uint32_t stride,
	uint32_t size,
	uint64_t *bytes);

#endif
