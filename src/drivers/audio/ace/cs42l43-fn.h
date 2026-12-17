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

#include "ace-fn.h"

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
