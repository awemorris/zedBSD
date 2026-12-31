/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The gains that make sound of more channels stereo, by where each channel
 * is heard from.
 */

#include "downmix.h"

/* Each place's gain into the left and the right side. */
static const float downmix_places[9][2] = {
	{1.0f, 0.0f},
	{0.0f, 1.0f},
	{0.70710678f, 0.70710678f},
	{0.0f, 0.0f},
	{0.70710678f, 0.0f},
	{0.0f, 0.70710678f},
	{0.70710678f, 0.0f},
	{0.0f, 0.70710678f},
	{0.5f, 0.5f}};

/*
 * Fills the channels' gains: one channel is both sides; of two or more each
 * follows its place, scaled so that the sum of the gains into either side
 * does not pass 1.
 */
void
media_downmix_gains(
	const uint8_t *places,
	unsigned channels,
	float gains[8][2])
{
	float sums[2];
	float normal;
	unsigned channel;
	unsigned side;

	/* A single channel is heard on both sides at its own level. */
	if (channels == 1U) {
		gains[0][0] = 1.0f;
		gains[0][1] = 1.0f;
		return;
	}

	/* Each place's gains and their sums into each side. */
	sums[0] = 0.0f;
	sums[1] = 0.0f;
	for (channel = 0U; channel < channels; channel++) {
		for (side = 0U; side < 2U; side++) {
			gains[channel][side] = downmix_places[places[channel]][side];
			sums[side] += downmix_places[places[channel]][side];
		}
	}

	/* The larger sum bounds the sum of the samples, as the AAC mix does. */
	normal = sums[0];
	if (sums[1] > normal)
		normal = sums[1];

	/* A sum below 1 needs no scaling down. */
	if (normal < 1.0f)
		normal = 1.0f;

	/* Every gain divided by it. */
	for (channel = 0U; channel < channels; channel++) {
		for (side = 0U; side < 2U; side++)
			gains[channel][side] /= normal;
	}
}
