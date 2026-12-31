/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the early console of the HAL hands the kernel's console, so that the
 * kernel's console goes on from the screen as it stands:
 * hal_get_arch_handoff("early.text") returns a copy of the record, or NULL
 * when the early console shows nothing to go on from.  The grid stands on
 * the screen as drivers/generic/text-draw.h lays it.
 */

#ifndef KERN_DRIVERS_GENERIC_EARLY_TEXT_H
#define KERN_DRIVERS_GENERIC_EARLY_TEXT_H

#include <stdint.h>

#include "drivers/generic/text-draw.h"

#define DRV_EARLY_TEXT_VERSION	1U

/* What the early console of the HAL shows, copied once for the kernel's console. */
struct drv_early_text {
	uint32_t version;
	uint32_t width;		/* the screen, pixels */
	uint32_t height;
	uint32_t columns;
	uint32_t rows;
	uint32_t cell_width;	/* pixels, the scale included */
	uint32_t cell_height;
	uint32_t left;		/* the pixel of cell 0,0 */
	uint32_t top;
	uint32_t cursor_row;
	uint32_t cursor_column;
	uint16_t cells[DRV_TEXT_ROWS * DRV_TEXT_COLUMNS];	/* row * columns + column; the attribute in the high byte */
};

#endif
