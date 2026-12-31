/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PC/AT early console's screen, as the kernel's text console takes it
 * over.
 *
 * The hardware layer's early console draws a grid of 80 columns in the
 * middle of the firmware framebuffer, as the loader's text screen lays it
 * (drivers/generic/text-draw.h).  It keeps what it drew in a record, which
 * the kernel reads once through the architecture handoff "pcat.early-screen",
 * so that its own console goes on from the same cells and does not clear the
 * screen.  The record keeps changing while the early console prints; a reader
 * takes a consistent copy through its sequence.
 * The record belongs to the hardware layer; the kernel only reads it.
 * Pure code, shared with the host test.
 */

#ifndef KERN_DRIVERS_PLATFORM_PCAT_GRAPHICS_EARLY_SCREEN_H
#define KERN_DRIVERS_PLATFORM_PCAT_GRAPHICS_EARLY_SCREEN_H

#include <stdint.h>

/* The layout of struct pcat_early_screen below. */
#define PCAT_EARLY_SCREEN_VERSION	2U

/* The early console's columns, and the most rows its grid has. */
#define PCAT_EARLY_SCREEN_COLUMNS	80U
#define PCAT_EARLY_SCREEN_ROWS		34U
#define PCAT_EARLY_SCREEN_CELLS		(PCAT_EARLY_SCREEN_COLUMNS * PCAT_EARLY_SCREEN_ROWS)

/* How many copies a reader tries, without waiting between them, before it gives up. */
#define PCAT_EARLY_SCREEN_COPY_TRIES	4U

/* A blank cell: a space with the normal attribute. */
#define PCAT_EARLY_SCREEN_BLANK		0x0720U

/*
 * The record.  Written only by the CPU that owns the early console's output.
 *
 * version     PCAT_EARLY_SCREEN_VERSION from the console's initialization on;
 *             0 before it.  Never changes after that.
 * sequence    odd while a CPU owns the console's output (cells, cursor and
 *             drawn may be changing), even while nobody does.  Starts at 0.
 *             An owner makes it odd when it takes the output (also when it
 *             takes it again from inside, as a fault or NMI does) and the
 *             outermost release makes it the next even value.
 * drawn       1 while the console draws these cells on the framebuffer below
 *             (not quiet, framebuffer usable, not yet released); else 0.
 *             Changes only with sequence odd.
 * cursor_row, cursor_column
 *             where the next character goes; < rows and < COLUMNS (the console
 *             starts a new row as soon as a row is full).  Changes only with
 *             sequence odd.
 * origin_x, origin_y, physical, width, height, stride, rgbx, rows,
 * cell_width, cell_height
 *             the pixel of cell (0,0), the framebuffer drawn on (physical
 *             base, pixels, pixels per row, 1 for RGBX8888 and 0 for
 *             BGRX8888), the rows of the grid and the pixels of a cell.  0
 *             when no framebuffer is usable.  Written once at the console's
 *             initialization, never changed after.
 * cells       ROWS rows of COLUMNS cells, of which the first rows rows are
 *             used, character in the low byte and VGA attribute in the high
 *             byte, as drawn, without the cursor image.  Changes only with
 *             sequence odd.
 */
struct pcat_early_screen {
	uint32_t version;
	uint32_t sequence;
	uint32_t drawn;
	uint32_t cursor_row;
	uint32_t cursor_column;
	uint32_t origin_x;
	uint32_t origin_y;
	uint32_t rgbx;
	uint64_t physical;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t rows;
	uint32_t cell_width;
	uint32_t cell_height;
	uint16_t cells[PCAT_EARLY_SCREEN_CELLS];
};

/* What a take did. */
enum pcat_early_screen_result {
	PCAT_EARLY_SCREEN_KEPT = 0,	/* copied to the target */
	PCAT_EARLY_SCREEN_ABSENT,	/* no record, another version, or a missing argument */
	PCAT_EARLY_SCREEN_NOT_DRAWN,	/* the console did not draw the cells (quiet, no framebuffer, released) */
	PCAT_EARLY_SCREEN_OTHER,	/* another framebuffer, origin, cell size or grid, or a cursor out of range */
	PCAT_EARLY_SCREEN_BUSY		/* no try saw the same even sequence before and after its copy */
};

/* The kernel's side: the framebuffer it draws on and its grid. */
struct pcat_early_screen_target {
	uint64_t physical;	/* the framebuffer's physical base */
	uint32_t width;		/* pixels */
	uint32_t height;	/* pixels */
	uint32_t stride;	/* pixels per row */
	int rgbx;		/* 1 for RGBX8888, 0 for BGRX8888 */
	uint32_t origin_x;	/* the pixel of cell (0,0) */
	uint32_t origin_y;
	uint32_t cell_width;	/* pixels of a cell */
	uint32_t cell_height;
	unsigned columns;	/* the grid */
	unsigned rows;
	uint16_t *cells;	/* columns * rows cells, row-major; owned by the caller */
};

/*
 * One consistent copy of the record's changing part; the caller's storage,
 * which the take uses as its scratch so that a failed take leaves the
 * target alone.
 */
struct pcat_early_screen_copy {
	uint32_t drawn;
	uint32_t cursor_row;
	uint32_t cursor_column;
	uint16_t cells[PCAT_EARLY_SCREEN_CELLS];
};

/*
 * Copies the early console's cells into the target's grid, which must be the
 * same grid at the same place, and reports the early console's cursor.
 *
 * screen: the record, or NULL (ABSENT).
 * target: the kernel's grid; NULL, or target->cells NULL, gives ABSENT.
 * scratch: the caller's storage for one copy; NULL gives ABSENT.
 * cursor_row, cursor_column: written only on KEPT; NULL gives ABSENT.
 *
 * Checks, in order: version (ABSENT); origin, physical, width, height,
 * stride, rgbx, cell_width and cell_height equal to the target's (OTHER);
 * rows equal to the target's rows and 1 to ROWS, and the target's columns
 * COLUMNS (OTHER).  Then tries at most COPY_TRIES times, without waiting: reads sequence (acquire), and
 * when it is even reads drawn, the cursor and all the cells into scratch,
 * then an acquire fence and sequence again; the try succeeds when both
 * reads are the same.  No success gives BUSY.  From the successful copy
 * only: drawn not 1 gives NOT_DRAWN; a cursor row >= rows or column >=
 * COLUMNS gives OTHER.  Otherwise writes the copied cells of the rows 0 to
 * rows - 1 into the target, writes the cursor and returns KEPT.
 *
 * On every result other than KEPT the target's cells and the cursor
 * arguments are not written.  The target's cells past its rows are never
 * written.  The record is read through volatile
 * loads; whatever it holds, every loop is bounded and no index leaves the
 * arrays.
 */
enum pcat_early_screen_result
drv_pcat_early_screen_take(
	const volatile struct pcat_early_screen *screen,
	const struct pcat_early_screen_target *target,
	struct pcat_early_screen_copy *scratch,
	unsigned *cursor_row,
	unsigned *cursor_column);

/*
 * The word the log uses for a result: "kept", "absent", "not drawn",
 * "other", "busy"; "unknown" for any other value.  Never NULL.
 */
const char *
drv_pcat_early_screen_result_name(
	enum pcat_early_screen_result result);

#ifdef PCAT_EARLY_SCREEN_TEST_HOOK
/*
 * Defined by the host test only: called in every try of
 * drv_pcat_early_screen_take(), after the first row of cells was read into
 * the scratch and before the other rows, with the try's index (0 first).
 * The test may change its own record there.
 */
void
pcat_early_screen_test_hook(
	unsigned try_index);
#endif

#endif
