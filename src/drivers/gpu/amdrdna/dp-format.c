/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plain functions of a DisplayPort output: how the display engine's
 * encoder mode reads, what a receiver's capabilities say, which link a mode
 * needs and what to try when a link does not train, and the words of a
 * stream's description.
 *
 * Nothing here touches the hardware: every function takes the values the
 * caller read and gives back a decision or a word to write, so the same code
 * runs in the kernel and in the host tests.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <uapi/amdrdna.h>

#include "drivers/gpu/amdrdna/amdrdna-hw.h"

/*
 * The encoder modes of the display engine's back end (bits 18:16 of the
 * back end's control word): 0 is DisplayPort with one stream, 1 is LVDS,
 * 2 is DVI, 3 is HDMI and 5 is DisplayPort with several streams.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (dcn10_link_encoder_setup: the values it writes for each signal).
 */
#define FORMAT_DIG_MODE_DP		0U
#define FORMAT_DIG_MODE_DVI		2U
#define FORMAT_DIG_MODE_HDMI		3U
#define FORMAT_DIG_MODE_DP_MST		5U

/*
 * Translates the display engine's encoder mode to the output kind the
 * driver reports.
 *
 * The engine numbers a DisplayPort output 0, which the driver's output
 * kinds spend on "no output", so the number is translated rather than
 * passed on.  A mode the driver does not drive (LVDS and the unused
 * numbers) reads as no output.
 */
unsigned
amdrdna_dig_mode_kind(
	uint32_t dig_mode)
{
	/* Names the output kind of each encoder mode the engine uses. */
	switch (dig_mode) {
	case FORMAT_DIG_MODE_DP:
		return AMDRDNA_OUTPUT_DP;
	case FORMAT_DIG_MODE_DVI:
		return AMDRDNA_OUTPUT_DVI;
	case FORMAT_DIG_MODE_HDMI:
		return AMDRDNA_OUTPUT_HDMI;
	case FORMAT_DIG_MODE_DP_MST:
		return AMDRDNA_OUTPUT_DP_MST;
	default:
		break;
	}

	/* LVDS and the numbers nothing uses are no output the driver drives. */
	return AMDRDNA_OUTPUT_NONE;
}
