/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of the HVS6 display-list planes the flip code writes (the
 * Raspberry Pi 5), and the order a list stacks them in.
 *
 * These are pure functions of a plane's description: no register, lock or
 * memory of the kernel is touched, so a host test can compare their words
 * with values worked out by hand.  An overlay shows an RGB32 image unscaled,
 * or a two-plane NV12 picture in linear rows at its own size or scaled to
 * its destination; a list stacks
 * the console (when it shows), the overlays below the primary, the primary
 * (with per-pixel alpha while an overlay lies below it), the other
 * overlays and the cursor, in that order from the bottom, since the HVS6
 * blends a list's planes in the order they come.
 */

#ifndef KERN_DRIVERS_GPU_BCM2711_DISPLAY_HVS6_PLANES_H
#define KERN_DRIVERS_GPU_BCM2711_DISPLAY_HVS6_PLANES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The formats a plane's image may have: RGB32 in either byte order, and two-plane NV12. */
#define HVS6_FORMAT_BGRA		0U
#define HVS6_FORMAT_RGBA		1U
#define HVS6_FORMAT_NV12		2U

/* The colour spaces of an NV12 picture, as the image descriptor names them. */
#define HVS6_COLOUR_BT601		0U
#define HVS6_COLOUR_BT709		1U
#define HVS6_COLOUR_BT2020		2U

/*
 * An unscaled RGB32 plane is eight words, an NV12 picture at its own size
 * nineteen, a scaled one at most twenty-six (the Y half shrunk by the
 * trapezoid on both axes, the CbCr half by the trapezoid on one).
 */
#define HVS6_RGB_WORDS			8U
#define HVS6_NV12_WORDS			19U
#define HVS6_NV12_MAX_WORDS		26U

/* The most words an overlay's plane takes, and the planes a list stacks besides the console. */
#define HVS6_OVERLAY_MAX_WORDS		HVS6_NV12_MAX_WORDS
#define HVS6_OVERLAYS			2U

/* The words of the resident polyphase filter kernel. */
#define HVS6_FILTER_WORDS		11U

/* The line buffer's words each overlay owns (half of the 1024-word buffer each). */
#define HVS6_LINE_BUFFER_REGION		512U

/* The widest NV12 row an overlay's pixel memory holds, in bytes. */
#define HVS6_NV12_PITCH_MAX		8160U

/* The rows of a picture read for one output row when it is shrunk as far as a compositor does. */
#define HVS6_NV12_ROWS			3U

/*
 * How one axis of one channel is scaled: not at all, by the polyphase
 * filter, or by the trapezoid filter.
 */
#define HVS6_SCALE_NONE			0U
#define HVS6_SCALE_PPF			1U
#define HVS6_SCALE_TPZ			2U

/*
 * Values referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_regs.h
 * (SCALER6_CTL0_*, SCALER6_CTL2_*, SCALER6D_CTL0_ALPHA_MASK_FIXED,
 * SCALER6D_CTL2_CSC_ENABLE, SCALER6D_CTL2_BRCM_CFC_CONTROL_MASK,
 * SCALER6_PTR0_*, SCALER_PPF_*, SCALER_TPZ0_*, SCALER_TPZ1_*,
 * HVS_PIXEL_FORMAT_YCBCR_YUV420_2PLANE, HVS_PIXEL_ORDER_XYCBCR): the plane
 * words' fields.
 */
#define HVS6_WORD_VALID			0x40000000U
#define HVS6_WORD_NEXT_SHIFT		24U
#define HVS6_WORD_FIXED_ALPHA		0x000c0000U
#define HVS6_WORD_UNITY			0x00008000U
#define HVS6_WORD_YUV420_2PLANE		9U
#define HVS6_WORD_PREMULTIPLIED		0x20000000U
#define HVS6_WORD_ALPHA_OPAQUE		0x0000fff0U
#define HVS6_WORD_CONTEXT		0xc0c0c0c0U
#define HVS6_WORD_AUTO_GAIN		0x40000000U
#define HVS6_WORD_RATIO_MASK		0x01ffff00U
#define HVS6_WORD_PHASE_MASK		0x0000007fU
#define HVS6_WORD_LUMA_METHOD_SHIFT	8U
#define HVS6_WORD_CHROMA_METHOD_SHIFT	5U
#define HVS6_WORD_TRAPEZOID_RATIO_MASK	0x1fffff00U
#define HVS6_WORD_RECIPROCAL_MASK	0x0000ffffU
#define HVS6_WORD_POSITION_MASK		0x1fffU

/*
 * The pixel memory of the first overlay's two NV12 halves: the Y half
 * keeps that overlay's handle (field 28) and the first 64 words of its
 * 129-word range, the CbCr half the spare handle (field 31) and the other
 * 65 words, so a row of up to HVS6_NV12_PITCH_MAX bytes fits each (the
 * fields are the base in 256-byte words, bits 28:16, and the handle less
 * one, bits 14:10).
 */
#define HVS6_UPM_NV12_LUMA		((763U << 16) | (28U << 10))
#define HVS6_UPM_NV12_CHROMA		((827U << 16) | (31U << 10))

/*
 * The words of a plane that differ between the HVS's versions.  csc_enable
 * and conversion_shift are an NV12 plane's colour-conversion bit and table
 * field in the alpha word.  A plane without alpha of its own has its alpha
 * fixed by opaque_control in the control word (D0) or by opaque_alpha in
 * the alpha word (C0, alpha mode fixed); nv12_alpha is the alpha word an
 * NV12 plane starts from.  Planes with premultiplied per-pixel alpha are
 * alike on both.
 *
 * Values referenced: Linux v7.2 drivers/gpu/drm/vc4/vc4_regs.h
 * (SCALER6C_CTL2_CSC_ENABLE, SCALER6C_CTL2_BRCM_CFC_CONTROL_MASK,
 * SCALER6D_CTL2_CSC_ENABLE, SCALER6D_CTL2_BRCM_CFC_CONTROL_MASK,
 * SCALER6D_CTL0_ALPHA_MASK_FIXED, SCALER5_CTL2_ALPHA_MODE_FIXED,
 * SCALER5_CTL2_ALPHA_PREMULT).
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_hvs6_get_alpha_mask_mode, vc4_hvs5_get_alpha_blend_mode,
 * vc6_plane_get_csc_mode).
 */
struct hvs6_version_words {
	uint32_t version;
	uint32_t csc_enable;
	uint32_t conversion_shift;
	uint32_t opaque_control;
	uint32_t opaque_alpha;
	uint32_t nv12_alpha;
};

/*
 * C0's colour-conversion tables: six blocks, the table's number (the space,
 * plus three for full range) its place, each with its control word (bit 15
 * turns it on) and, from 8 bytes in, three rows of five coefficients; and
 * the BT.709 limited range coefficients (row by row: Y, Cb, Cr, unused,
 * offset), which every table holds.
 *
 * Values referenced: Linux v7.2 drivers/gpu/drm/vc4/vc4_hvs.c
 * (CFC1_N_NL_CSC_CTRL, CFC1_N_MA_CSC_COEFF_C00 to C24, the BT.709 limited
 * range entry of csc_coeffs).
 */
#define HVS6_C0_TABLE_BASE		0xa000U
#define HVS6_C0_TABLE_STRIDE		0x3000U
#define HVS6_C0_TABLE_COUNT		6U
#define HVS6_C0_TABLE_COEFFICIENTS	0x08U
#define HVS6_C0_TABLE_ENABLE		0x8000U

static const uint32_t hvs6_c0_bt709[15] = {
	0x004a8542U, 0x00000000U, 0x0072bc44U, 0x00000000U, 0xff83f312U,
	0x004a8542U, 0xfff25a22U, 0xffdde4d0U, 0x00000000U, 0x00267064U,
	0x004a8542U, 0x00873197U, 0x00000000U, 0x00000000U, 0xff6f7dc0U
};

/*
 * One overlay as a list shows it: an image (physical is its first byte,
 * pitch its row length; an NV12 picture's CbCr rows start chroma_offset
 * bytes after it), the source rectangle inside it and the destination
 * inside the output, and whether it lies below the primary.
 */
struct hvs6_overlay {
	bool shown;
	bool below;
	uint32_t format;
	uint64_t physical;
	uint32_t pitch;
	uint32_t chroma_offset;
	uint32_t colour;
	bool full_range;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_x;
	uint32_t dst_y;
	uint32_t dst_width;
	uint32_t dst_height;
};

/*
 * The places a list's planes name: each overlay's pixel memory for an
 * RGB32 image, the first overlay's line-buffer region and the list word
 * the resident filter kernel starts at.
 */
struct hvs6_plane_places {
	uint32_t rgb_memory[HVS6_OVERLAYS];
	uint32_t line_buffer;
	uint32_t filter;
	const struct hvs6_version_words *layout;
};

/*
 * The pieces a list is stacked from: the console's words (none when it
 * does not show), the primary's eight words (none when hidden), the
 * overlays' words with their stacking, and the cursor's words.
 */
struct hvs6_list_parts {
	const uint32_t *console;
	uint32_t console_words;
	const uint32_t *primary;
	uint32_t overlay_words[HVS6_OVERLAYS][HVS6_OVERLAY_MAX_WORDS];
	uint32_t overlay_counts[HVS6_OVERLAYS];
	bool overlay_below[HVS6_OVERLAYS];
	const uint32_t *cursor;
	uint32_t cursor_words;
};

static inline uint32_t hvs6_chroma_step(uint32_t source, uint32_t destination);
static inline uint32_t hvs6_luma_step(uint32_t source, uint32_t destination);
static inline uint32_t hvs6_scale_mode(uint32_t source, uint32_t destination);
static inline uint32_t hvs6_method(uint32_t horizontal, uint32_t vertical);
static inline uint32_t hvs6_trapezoid_words(uint32_t source, uint32_t destination, uint32_t *words);
static inline uint32_t hvs6_channel_words(bool chroma, uint32_t source_width, uint32_t source_height, uint32_t destination_width, uint32_t destination_height, uint32_t horizontal, uint32_t vertical, uint32_t *words);
static inline uint32_t hvs6_nv12_line_buffer_words(uint32_t src_width);
static inline uint32_t hvs6_nv12_conversion(uint32_t colour, bool full_range);
static inline uint32_t hvs6_rgb_overlay_words(const struct hvs6_overlay *overlay, uint32_t memory, uint32_t *words);
static inline const struct hvs6_version_words *hvs6_version_words(uint32_t version);
static inline bool hvs6_nv12_fits(uint32_t width, uint32_t height, uint32_t refresh_millihz, uint64_t budget, uint32_t core_hz);
static inline bool hvs6_nv12_read_fits(uint32_t width, uint32_t height, uint32_t src_width, uint32_t src_height, uint32_t refresh_millihz, uint64_t budget);
static inline bool hvs6_nv12_largest(uint32_t width, uint32_t height, uint32_t refresh_millihz, uint64_t budget, uint32_t *src_width, uint32_t *src_height);
static inline bool hvs6_nv12_load_fits(uint64_t unscaled_pixels, uint32_t dst_width, uint32_t dst_height, uint32_t refresh_millihz, uint32_t core_hz);
static inline uint32_t hvs6_nv12_overlay_words(const struct hvs6_overlay *overlay, const struct hvs6_plane_places *places, uint32_t *words);
static inline uint32_t hvs6_overlay_words(const struct hvs6_overlay *overlay, uint32_t index, const struct hvs6_plane_places *places, uint32_t *words);
static inline bool hvs6_below_shown(const struct hvs6_overlay *overlays, uint32_t count);
static inline void hvs6_filter_words(uint32_t *words);
static inline uint32_t hvs6_list_stack(const struct hvs6_list_parts *parts, uint32_t *words);

/* Names the plane words of an HVS version, NULL for an unknown version. */
static inline const struct hvs6_version_words *
hvs6_version_words(
	uint32_t version)
{
	static const struct hvs6_version_words versions[] = {
		{ 0x53U, 0x02000000U, 16U, 0U, 0x40000000U, 0x40000000U },
		{ 0x54U, 0x00080000U, 20U, 0x000c0000U, 0U, 0x20000000U }
	};
	uint32_t index;

	/* The row of that version. */
	for (index = 0; index < sizeof(versions) / sizeof(versions[0]); index++) {
		/* A match names it. */
		if (versions[index].version == version)
			return &versions[index];
	}

	/* The version is unknown. */
	return NULL;
}

/*
 * Tells whether an output of a size and refresh rate can show a page and a
 * 1920x1080 NV12 picture below it at any size: the bytes read a second
 * within the budget, and the HVS's cycles within its clock
 * (hvs6_nv12_load_fits).  The bytes count the picture read three rows for
 * each output row, the most a compositor shrinks it vertically; the cycles
 * a picture over the whole output.  Measured only at 1920x1080 60 Hz; other
 * modes are not measured.
 */
static inline bool
hvs6_nv12_fits(
	uint32_t width,
	uint32_t height,
	uint32_t refresh_millihz,
	uint64_t budget,
	uint32_t core_hz)
{
	uint64_t pixels;

	/* The bytes of the page and a 1920x1080 picture. */
	if (!hvs6_nv12_read_fits(width, height, 1920U, 1080U, refresh_millihz, budget))
		return false;

	/* The page unscaled, the picture filling the output. */
	pixels = (uint64_t)width * height;
	return hvs6_nv12_load_fits(pixels, width, height, refresh_millihz, core_hz);
}

/*
 * Tells whether the bytes read a second for an output's page and an NV12
 * picture of a source size are within the budget: the page's four bytes a
 * pixel and the picture's one and a half, its rows read HVS6_NV12_ROWS
 * times for each output row.
 */
static inline bool
hvs6_nv12_read_fits(
	uint32_t width,
	uint32_t height,
	uint32_t src_width,
	uint32_t src_height,
	uint32_t refresh_millihz,
	uint64_t budget)
{
	uint64_t bytes;

	/* The page's bytes and the picture's. */
	bytes = (uint64_t)width * height * 4U + (uint64_t)src_width * src_height * 3U / 2U * HVS6_NV12_ROWS;

	/* Succeeded: whether that fits each second. */
	return bytes * refresh_millihz / 1000U <= budget;
}

/*
 * Names the largest NV12 source an output's overlay should offer: the
 * largest of the common picture sizes that fits the budget with the page
 * (hvs6_nv12_read_fits).  False, with a source of 0 by 0, when not even a
 * 1920x1080 picture does.
 */
static inline bool
hvs6_nv12_largest(
	uint32_t width,
	uint32_t height,
	uint32_t refresh_millihz,
	uint64_t budget,
	uint32_t *src_width,
	uint32_t *src_height)
{
	static const uint32_t sizes[][2] = {
		{ 4096U, 2160U },
		{ 3840U, 2160U },
		{ 2560U, 1440U },
		{ 1920U, 1080U }
	};
	uint32_t index;

	/* The first of the sizes, the largest first, that fits. */
	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		/* A size that fits is offered. */
		if (hvs6_nv12_read_fits(width, height, sizes[index][0], sizes[index][1], refresh_millihz, budget)) {
			*src_width = sizes[index][0];
			*src_height = sizes[index][1];
			return true;
		}
	}

	/* None fits. */
	*src_width = 0;
	*src_height = 0;
	return false;
}

/*
 * Tells whether the HVS's clock keeps up with planes that show an NV12
 * picture, at the output's refresh rate.  The cycles count the output's
 * pixels of each plane: a cycle for every four of the unscaled planes (given
 * as unscaled_pixels) and one for every pixel of the picture, whose CbCr
 * half is always filtered, so that both halves go at the scaled rate.
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_plane_calc_load: two pixels a cycle for each format plane of a plane
 * that scales either half, four otherwise).
 */
static inline bool
hvs6_nv12_load_fits(
	uint64_t unscaled_pixels,
	uint32_t dst_width,
	uint32_t dst_height,
	uint32_t refresh_millihz,
	uint32_t core_hz)
{
	uint64_t cycles;

	/* The unscaled planes, then the picture. */
	cycles = unscaled_pixels / 4U + (uint64_t)dst_width * dst_height;

	/* Succeeded: whether the clock gives that many cycles a second. */
	return cycles * refresh_millihz / 1000U <= core_hz;
}

/*
 * Encodes the polyphase step of an NV12 picture's CbCr channel: the source
 * to destination ratio in 16.16, and the starting phase a quarter of a
 * pixel in, corrected by half of the ratio's rounding error over the line,
 * in 6 fractional bits (for a source starting on an even pixel).
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_write_ppf, its second channel).
 */
static inline uint32_t
hvs6_chroma_step(
	uint32_t source,
	uint32_t destination)
{
	uint32_t ratio;
	int64_t error;
	int32_t phase;

	/* The ratio in 16.16, at full precision for this channel. */
	ratio = (uint32_t)(((uint64_t)source << 16) / destination);

	/* A quarter of a pixel in, plus half the ratio's error over the whole line. */
	error = ((int64_t)source << 16) - (int64_t)destination * ratio;
	error >>= 10;
	phase = -16 + (int32_t)(error >> 1);
	if (phase >= 64)
		phase = 63;

	/* Succeeded: automatic gain control, the ratio and the phase's low seven bits. */
	return HVS6_WORD_AUTO_GAIN | ((ratio << 8) & HVS6_WORD_RATIO_MASK) | ((uint32_t)phase & HVS6_WORD_PHASE_MASK);
}

/*
 * Encodes the polyphase step of an NV12 picture's Y channel: as the CbCr
 * channel's, except that the ratio's lowest bit is cleared and the starting
 * phase is half of a pixel in.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_write_ppf, its first channel).
 */
static inline uint32_t
hvs6_luma_step(
	uint32_t source,
	uint32_t destination)
{
	uint32_t ratio;
	int64_t error;
	int32_t phase;

	/* The ratio in 16.16 with an even lowest bit. */
	ratio = (uint32_t)(((uint64_t)source << 16) / destination) & ~1U;

	/* Half of a pixel in, plus half the ratio's error over the whole line. */
	error = ((int64_t)source << 16) - (int64_t)destination * ratio;
	error >>= 10;
	phase = -32 + (int32_t)(error >> 1);
	if (phase >= 64)
		phase = 63;

	/* Succeeded: automatic gain control, the ratio and the phase's low seven bits. */
	return HVS6_WORD_AUTO_GAIN | ((ratio << 8) & HVS6_WORD_RATIO_MASK) | ((uint32_t)phase & HVS6_WORD_PHASE_MASK);
}

/*
 * Picks how one axis goes from a source length to a destination length:
 * not scaled when they are equal, the polyphase filter down to two thirds
 * (and up), the trapezoid filter below that.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_get_scaling_mode).
 */
static inline uint32_t
hvs6_scale_mode(
	uint32_t source,
	uint32_t destination)
{
	/* The same length needs no scaler. */
	if (source == destination)
		return HVS6_SCALE_NONE;

	/* The polyphase filter keeps its quality down to two thirds. */
	if (3U * destination >= 2U * source)
		return HVS6_SCALE_PPF;

	/* Succeeded: a stronger reduction takes the trapezoid filter. */
	return HVS6_SCALE_TPZ;
}

/*
 * Encodes a channel's scaling method from how its two axes are scaled (the
 * value of a control word's method field).
 *
 * Values referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_regs.h
 * (SCALER_CTL0_SCL_*).
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_get_scl_field).
 */
static inline uint32_t
hvs6_method(
	uint32_t horizontal,
	uint32_t vertical)
{
	/* One row for each vertical mode, one column for each horizontal mode. */
	static const uint32_t methods[3][3] = {
	    {0U, 4U, 7U},
	    {5U, 0U, 1U},
	    {6U, 2U, 3U}};

	/* Succeeded: the field's value (0 when neither axis is scaled). */
	return methods[vertical][horizontal];
}

/*
 * Writes one axis's trapezoid parameters: the ratio and its reciprocal.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_write_tpz).
 */
static inline uint32_t
hvs6_trapezoid_words(
	uint32_t source,
	uint32_t destination,
	uint32_t *words)
{
	uint32_t ratio;

	/* The ratio in 16.16, then its reciprocal in 0.16. */
	ratio = (uint32_t)(((uint64_t)source << 16) / destination);
	words[0] = (ratio << 8) & HVS6_WORD_TRAPEZOID_RATIO_MASK;
	words[1] = (0xffffffffU / ratio) & HVS6_WORD_RECIPROCAL_MASK;

	/* Succeeded: two words. */
	return 2U;
}

/*
 * Writes the scaling parameters of one channel of an NV12 picture, only for
 * the axes that are scaled, and returns their word count: the horizontal
 * polyphase step, the vertical polyphase step with its context, the
 * horizontal trapezoid, the vertical trapezoid with its context.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_write_scaling_parameters).
 */
static inline uint32_t
hvs6_channel_words(
	bool chroma,
	uint32_t source_width,
	uint32_t source_height,
	uint32_t destination_width,
	uint32_t destination_height,
	uint32_t horizontal,
	uint32_t vertical,
	uint32_t *words)
{
	uint32_t count;

	/* The horizontal polyphase step, by the channel's rounding. */
	count = 0;
	if (horizontal == HVS6_SCALE_PPF) {
		if (chroma) {
			words[count] = hvs6_chroma_step(source_width, destination_width);
		} else {
			words[count] = hvs6_luma_step(source_width, destination_width);
		}
		count++;
	}

	/* The vertical polyphase step and the context the hardware keeps for it. */
	if (vertical == HVS6_SCALE_PPF) {
		if (chroma) {
			words[count] = hvs6_chroma_step(source_height, destination_height);
		} else {
			words[count] = hvs6_luma_step(source_height, destination_height);
		}
		words[count + 1U] = HVS6_WORD_CONTEXT;
		count += 2U;
	}

	/* The horizontal trapezoid. */
	if (horizontal == HVS6_SCALE_TPZ)
		count += hvs6_trapezoid_words(source_width, destination_width, &words[count]);

	/* The vertical trapezoid and its context. */
	if (vertical == HVS6_SCALE_TPZ) {
		count += hvs6_trapezoid_words(source_height, destination_height, &words[count]);
		words[count] = HVS6_WORD_CONTEXT;
		count++;
	}

	/* Succeeded: the channel's words. */
	return count;
}

/*
 * Reports the line-buffer words an NV12 picture's CbCr channel needs when
 * it is scaled vertically by the polyphase filter: half the source width
 * rounded up to four, four words a component, two components, 64 a line.
 *
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc4_lbm_channel_size, __vc6_lbm_size).
 */
static inline uint32_t
hvs6_nv12_line_buffer_words(
	uint32_t src_width)
{
	uint32_t width;
	uint32_t words;

	/* The CbCr samples of one row, rounded up to four. */
	width = (src_width / 2U + 3U) & ~3U;

	/* Four words a component, two components, in lines of 64 words. */
	words = width * 4U * 2U;

	/* Succeeded: the lines it takes. */
	return (words + 63U) / 64U;
}

/*
 * Picks the HVS's colour-conversion table for an NV12 picture: BT.709 for
 * one that names no space (BT.601 is what every picture says until its
 * producer names one, and the compositor's own composition shows it as
 * BT.709), BT.709 or BT.2020 as named, the full-range tables three on.
 *
 * The driver loads every table with BT.709 limited range, so it refuses a
 * full-range or BT.2020 picture before this is asked (the other numbers
 * are those of Linux's tables).
 *
 * Values referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc6_plane_get_csc_mode: the tables 0 to 5).
 */
static inline uint32_t
hvs6_nv12_conversion(
	uint32_t colour,
	bool full_range)
{
	uint32_t table;

	/* The limited-range table of the space. */
	table = 1U;
	if (colour == HVS6_COLOUR_BT2020)
		table = 2U;

	/* A full-range picture's table is three on. */
	if (full_range)
		table += 3U;

	/* Succeeded: the table's number. */
	return table;
}

/*
 * Encodes an unscaled RGB32 overlay plane with per-pixel premultiplied
 * alpha in eight words: control, position, alpha, size, context, pixel
 * memory with the address's top, the address, the pitch.
 */
static inline uint32_t
hvs6_rgb_overlay_words(
	const struct hvs6_overlay *overlay,
	uint32_t memory,
	uint32_t *words)
{
	uint64_t start;
	uint32_t order;

	/* The source rectangle starts that many rows and columns into the image. */
	start = overlay->physical + (uint64_t)overlay->src_y * overlay->pitch + (uint64_t)overlay->src_x * 4U;
	order = 2U;
	if (overlay->format == HVS6_FORMAT_RGBA)
		order = 3U;

	/* The eight words, at the destination and with the source's size. */
	words[0] = HVS6_WORD_VALID | (HVS6_RGB_WORDS << HVS6_WORD_NEXT_SHIFT) | HVS6_WORD_UNITY | (order << 13) | 7U;
	words[1] = (overlay->dst_y << 16) | overlay->dst_x;
	words[2] = HVS6_WORD_PREMULTIPLIED | HVS6_WORD_ALPHA_OPAQUE;
	words[3] = ((overlay->src_height - 1U) << 16) | (overlay->src_width - 1U);
	words[4] = HVS6_WORD_CONTEXT;
	words[5] = memory | (uint32_t)((start >> 32) & 0xffU);
	words[6] = (uint32_t)start;
	words[7] = overlay->pitch;

	/* Succeeded: one unscaled plane. */
	return HVS6_RGB_WORDS;
}

/*
 * Encodes an NV12 picture (the first overlay only), at its own size or
 * scaled to its destination.
 *
 * The Y half is scaled from the source size to the destination size, the
 * CbCr half from half the source size, which the polyphase filter doubles
 * even when the picture is shown at its own size.  A Y half that needs no
 * scaling makes the plane a unity one.  The words are: control (valid, the
 * length, linear rows, fixed alpha, the order Y then Cb then Cr, both
 * channels' methods, the 4:2:0 two-plane format), position, alpha with the
 * colour conversion, the destination size (only when not unity), the source
 * size, context, the Y and the CbCr halves' pixel memory, address and
 * pitch, the line buffer, the CbCr channel's and then the Y channel's
 * scaling parameters, and the filter kernel's place four times when any
 * axis uses the polyphase filter.
 *
 * Values referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_regs.h
 * (SCALER6_CTL0_*, SCALER6_CTL2_*, SCALER6_PTR0_*, SCALER_PPF_*).
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc6_plane_mode_set, vc4_write_scaling_parameters: the order of the
 * words; vc4_get_scaling_mode: the choice of each axis).
 */
static inline uint32_t
hvs6_nv12_overlay_words(
	const struct hvs6_overlay *overlay,
	const struct hvs6_plane_places *places,
	uint32_t *words)
{
	uint64_t luma;
	uint64_t chroma;
	uint32_t conversion;
	uint32_t luma_across;
	uint32_t luma_down;
	uint32_t chroma_across;
	uint32_t chroma_down;
	uint32_t control;
	uint32_t count;
	bool unity;
	bool filtered;

	/* The first Y sample and the first CbCr pair of the source rectangle (both even). */
	luma = overlay->physical + (uint64_t)overlay->src_y * overlay->pitch + overlay->src_x;
	chroma = overlay->physical + overlay->chroma_offset + (uint64_t)(overlay->src_y / 2U) * overlay->pitch + overlay->src_x;
	conversion = hvs6_nv12_conversion(overlay->colour, overlay->full_range);

	/* How the Y half scales, and whether it needs no scaling at all. */
	luma_across = hvs6_scale_mode(overlay->src_width, overlay->dst_width);
	luma_down = hvs6_scale_mode(overlay->src_height, overlay->dst_height);
	unity = false;
	if (luma_across == HVS6_SCALE_NONE && luma_down == HVS6_SCALE_NONE)
		unity = true;

	/* The CbCr half is half the size, and is filtered even at its own size. */
	chroma_across = hvs6_scale_mode(overlay->src_width / 2U, overlay->dst_width);
	if (chroma_across == HVS6_SCALE_NONE)
		chroma_across = HVS6_SCALE_PPF;
	chroma_down = hvs6_scale_mode(overlay->src_height / 2U, overlay->dst_height);
	if (chroma_down == HVS6_SCALE_NONE)
		chroma_down = HVS6_SCALE_PPF;

	/* The position and the alpha with the conversion. */
	words[1] = (overlay->dst_y << 16) | overlay->dst_x;
	words[2] = places->layout->nv12_alpha | places->layout->csc_enable | (conversion << places->layout->conversion_shift) | HVS6_WORD_ALPHA_OPAQUE;
	count = 3U;

	/* A scaled plane names its destination size before the source size. */
	if (!unity) {
		words[count] = ((overlay->dst_height - 1U) << 16) | (overlay->dst_width - 1U);
		count++;
	}

	/* The source size and the context. */
	words[count] = ((overlay->src_height - 1U) << 16) | (overlay->src_width - 1U);
	words[count + 1U] = HVS6_WORD_CONTEXT;
	count += 2U;

	/* The Y half: pixel memory with the address's top, the address, the pitch. */
	words[count] = HVS6_UPM_NV12_LUMA | (uint32_t)((luma >> 32) & 0xffU);
	words[count + 1U] = (uint32_t)luma;
	words[count + 2U] = overlay->pitch;
	count += 3U;

	/* The CbCr half, in the same form. */
	words[count] = HVS6_UPM_NV12_CHROMA | (uint32_t)((chroma >> 32) & 0xffU);
	words[count + 1U] = (uint32_t)chroma;
	words[count + 2U] = overlay->pitch;
	count += 3U;

	/* The line buffer. */
	words[count] = places->line_buffer;
	count++;

	/* The CbCr channel's parameters, then the Y channel's. */
	count += hvs6_channel_words(true, overlay->src_width / 2U, overlay->src_height / 2U,
				    overlay->dst_width, overlay->dst_height,
				    chroma_across, chroma_down, &words[count]);
	count += hvs6_channel_words(false, overlay->src_width, overlay->src_height,
				    overlay->dst_width, overlay->dst_height,
				    luma_across, luma_down, &words[count]);

	/* The filter kernel is named when any axis of either channel uses it. */
	filtered = false;
	if (chroma_across == HVS6_SCALE_PPF || chroma_down == HVS6_SCALE_PPF)
		filtered = true;
	if (luma_across == HVS6_SCALE_PPF || luma_down == HVS6_SCALE_PPF)
		filtered = true;

	/* The kernel's place, once for each of the four uses. */
	if (filtered) {
		words[count] = places->filter;
		words[count + 1U] = places->filter;
		words[count + 2U] = places->filter;
		words[count + 3U] = places->filter;
		count += 4U;
	}

	/* The control word, now that the length is known. */
	control = HVS6_WORD_VALID | (count << HVS6_WORD_NEXT_SHIFT) | places->layout->opaque_control | HVS6_WORD_YUV420_2PLANE;
	control |= hvs6_method(chroma_across, chroma_down) << HVS6_WORD_CHROMA_METHOD_SHIFT;
	control |= hvs6_method(luma_across, luma_down) << HVS6_WORD_LUMA_METHOD_SHIFT;
	if (unity)
		control |= HVS6_WORD_UNITY;
	words[0] = control;

	/* Succeeded: one plane. */
	return count;
}

/* Encodes one overlay's plane by its format, returning its word count (0 when hidden). */
static inline uint32_t
hvs6_overlay_words(
	const struct hvs6_overlay *overlay,
	uint32_t index,
	const struct hvs6_plane_places *places,
	uint32_t *words)
{
	uint32_t count;

	/* A hidden overlay adds no plane. */
	if (!overlay->shown)
		return 0;

	/* A picture of an unknown version adds no plane. */
	if (overlay->format == HVS6_FORMAT_NV12 && places->layout == NULL)
		return 0;

	/* An NV12 picture, or an RGB32 image with the overlay's own pixel memory. */
	if (overlay->format == HVS6_FORMAT_NV12) {
		count = hvs6_nv12_overlay_words(overlay, places, words);
	} else {
		count = hvs6_rgb_overlay_words(overlay, places->rgb_memory[index], words);
	}

	/* Succeeded: the plane's words. */
	return count;
}

/* Tells whether a shown overlay lies below the primary. */
static inline bool
hvs6_below_shown(
	const struct hvs6_overlay *overlays,
	uint32_t count)
{
	uint32_t index;

	/* Looks for a shown overlay stacked below. */
	for (index = 0; index < count; index++) {
		/* Only a shown one counts. */
		if (overlays[index].shown && overlays[index].below)
			return true;
	}

	/* Succeeded: none lies below. */
	return false;
}

/*
 * Writes the resident polyphase filter kernel: a Mitchell-Netravali
 * (B = C = 1/3) reconstruction kernel sampled independently, three signed
 * nine-bit samples a word, the first six words going up and the last five
 * the first five again in reverse (the kernel is symmetric).  The samples
 * are those the Pi 4's display program writes.
 */
static inline void
hvs6_filter_words(
	uint32_t *words)
{
	static const int16_t samples[18] = {
	    0, -2, -5, -8, -9, -8, -3, 7, 24,
	    50, 83, 119, 154, 186, 211, 225, 225, 0};
	uint32_t packed[6];
	uint32_t index;
	uint32_t sample;
	uint32_t value;

	/* Packs the samples three to a word. */
	for (index = 0; index < 6U; index++) {
		/* Each word holds three nine-bit samples from the lowest bits up. */
		packed[index] = 0;
		for (sample = 0; sample < 3U; sample++) {
			/* Keeps only the sample's nine bits. */
			value = (uint32_t)samples[index * 3U + sample] & 0x1ffU;
			packed[index] |= value << (sample * 9U);
		}
	}

	/* The six words going up, then the first five reversed. */
	for (index = 0; index < HVS6_FILTER_WORDS; index++) {
		/* The second half mirrors whole words. */
		sample = index;
		if (sample >= 6U)
			sample = 10U - index;
		words[index] = packed[sample];
	}
}

/*
 * Stacks a list's planes from the bottom and returns its word count: the
 * console, the overlays below the primary, the primary (its alpha made
 * per-pixel and premultiplied while an overlay lies below, so the overlay
 * shows through its transparent pixels), the overlays above it in plane
 * order, the cursor.  The terminator is the caller's.
 */
static inline uint32_t
hvs6_list_stack(
	const struct hvs6_list_parts *parts,
	uint32_t *words)
{
	uint32_t count;
	uint32_t index;
	uint32_t word;
	bool below;

	/* The console at the bottom, when it shows. */
	count = 0;
	for (word = 0; word < parts->console_words; word++)
		words[count + word] = parts->console[word];
	count += parts->console_words;

	/* The overlays below the primary, in plane order. */
	below = false;
	for (index = 0; index < HVS6_OVERLAYS; index++) {
		/* Only a shown overlay stacked below. */
		if (parts->overlay_counts[index] == 0 || !parts->overlay_below[index])
			continue;
		for (word = 0; word < parts->overlay_counts[index]; word++)
			words[count + word] = parts->overlay_words[index][word];
		count += parts->overlay_counts[index];
		below = true;
	}

	/* The primary, letting what lies below through its transparent pixels. */
	if (parts->primary != NULL) {
		for (word = 0; word < HVS6_RGB_WORDS; word++)
			words[count + word] = parts->primary[word];
		if (below) {
			/* Per-pixel alpha instead of the fixed one, premultiplied. */
			words[count] &= ~HVS6_WORD_FIXED_ALPHA;
			words[count + 2U] = HVS6_WORD_PREMULTIPLIED | HVS6_WORD_ALPHA_OPAQUE;
		}
		count += HVS6_RGB_WORDS;
	}

	/* The overlays above the primary, in plane order. */
	for (index = 0; index < HVS6_OVERLAYS; index++) {
		/* Only a shown overlay stacked above. */
		if (parts->overlay_counts[index] == 0 || parts->overlay_below[index])
			continue;
		for (word = 0; word < parts->overlay_counts[index]; word++)
			words[count + word] = parts->overlay_words[index][word];
		count += parts->overlay_counts[index];
	}

	/* The cursor on top. */
	for (word = 0; word < parts->cursor_words; word++)
		words[count + word] = parts->cursor[word];
	count += parts->cursor_words;

	/* Succeeded: the planes' words, without the terminator. */
	return count;
}

#endif
