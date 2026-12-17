/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of the SoundWire codecs and sidecar amplifiers the Intel ACE
 * driver knows.
 *
 * This is the one place that names a vendor's codec or amplifier to the
 * controller code.  A peripheral or amplifier that is not in a table is left
 * to other drivers.
 */

#include <stddef.h>
#include <stdint.h>

#include "ace-fn.h"

/*
 * The codecs the driver knows, by the manufacturer and part of the
 * peripheral's address.
 *
 * The operations are NULL until the codec's driver supplies them.  The
 * table is constant and lives for the life of the driver.
 */
const struct ace_fn_codec_entry ace_fn_codecs[] = {
	{ 0x01FAU, 0x4243U, NULL }
};

const unsigned ace_fn_codec_count = sizeof(ace_fn_codecs) / sizeof(ace_fn_codecs[0]);

/*
 * The sidecar amplifiers the driver knows, by the manufacturer of the codec
 * they sit under and the type the firmware lists.
 *
 * The operations are NULL until the amplifier's driver supplies them.  The
 * table is constant and lives for the life of the driver.
 */
const struct ace_fn_amp_entry ace_fn_amps[] = {
	{ 0x01FAU, 0x3556U, NULL }
};

const unsigned ace_fn_amp_count = sizeof(ace_fn_amps) / sizeof(ace_fn_amps[0]);
