/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS42L43 codec as the controller's codec driver sees it: the operations
 * record that serves the codec in the table, and the control bus through
 * which the codec lends its SPI master to the amplifiers beneath it.
 *
 * The module is private to the driver.
 */

#ifndef ACE_CS42L43_FN_H
#define ACE_CS42L43_FN_H

#include <stdint.h>

#include "ace-fn.h"
#include "cs42l43.h"

/* The most amplifiers the codec's property list may name. */
#define CS42L43_FN_SIDECARS_MAX	4U

/*
 * The data of one codec: the codec itself, the control bus it lends and the
 * amplifier list the vendor properties gave.
 *
 * One instance stands for one codec on the bus.  The controller holds it,
 * with the size the operations record states.  The amplifier list is copied
 * out of the property array at creation, so the array is not kept.
 */
struct cs42l43_fn {
	/* fields: begin */
	struct cs42l43 codec;
	struct ace_ctrl_bus spi;
	unsigned child_count;
	uint32_t child_type[CS42L43_FN_SIDECARS_MAX];
	uint32_t child_mask[CS42L43_FN_SIDECARS_MAX];
	unsigned child_cal_valid[CS42L43_FN_SIDECARS_MAX];
	unsigned child_cal_index[CS42L43_FN_SIDECARS_MAX];
	/* fields: end */
};

/*
 * The operations of the CS42L43 codec's driver.
 *
 * Every operation takes the driver's own data, which is a struct cs42l43_fn
 * whose size the record states.  The record is constant and lives for the
 * life of the driver.
 */
extern const struct ace_codec_ops cs42l43_fn_ops;

/*
 * The control bus that reaches the codec's SPI master.
 *
 * Its hooks take the codec given as the context: a copy of the record with
 * the context set to the codec is a control bus for that codec.  The record
 * itself has no context and is never used as it stands.
 */
extern const struct ace_ctrl_bus cs42l43_spi_ctrl_bus;

#endif
