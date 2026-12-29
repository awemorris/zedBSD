/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Persistent peer identifier management for the Display Sink application.
 */

#ifndef ZEDBSD_DISPSINK_IDENTITY_H
#define ZEDBSD_DISPSINK_IDENTITY_H

#include "apps/terminal/common/netdisp-proto.h"

#include <stdint.h>

/*
 * Loads the persistent 16-byte peer identifier from desktop settings, or
 * generates and saves a fresh identifier when none is stored or the stored
 * value is malformed.  Returns 0 on success (including when settings cannot
 * be saved, in which case the generated identifier is returned for this run),
 * EINVAL when id is NULL, or EIO when random byte generation fails.
 */
int dispsink_identity(uint8_t id[NETDISP_DEVICE_ID_LEN]);

#endif
