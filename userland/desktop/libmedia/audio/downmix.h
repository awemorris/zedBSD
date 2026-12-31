/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBMEDIA_DOWNMIX_H
#define LIBMEDIA_DOWNMIX_H

#include <stdint.h>

/* Where a channel is heard from. */
#define MEDIA_PLACE_LEFT		0U
#define MEDIA_PLACE_RIGHT		1U
#define MEDIA_PLACE_CENTRE		2U
#define MEDIA_PLACE_LOW			3U
#define MEDIA_PLACE_BACK_LEFT		4U
#define MEDIA_PLACE_BACK_RIGHT		5U
#define MEDIA_PLACE_SIDE_LEFT		6U
#define MEDIA_PLACE_SIDE_RIGHT		7U
#define MEDIA_PLACE_BACK_CENTRE		8U

/*
 * Fills each channel's gain into the left and the right side from its place
 * (1 to 8 channels), scaled so that neither side's gains pass 1 in all; one
 * channel is heard on both sides as it is.
 */
void media_downmix_gains(const uint8_t *places, unsigned channels, float gains[8][2]);

#endif
