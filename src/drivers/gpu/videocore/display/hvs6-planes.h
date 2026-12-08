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
 * or a two-plane NV12 picture in linear rows at its own size; a list stacks
 * the console (when it shows), the overlays below the primary, the primary
 * (with per-pixel alpha while an overlay lies below it), the other
 * overlays and the cursor, in that order from the bottom, since the HVS6
 * blends a list's planes in the order they come.
 */

#ifndef KERN_DRIVERS_GPU_BCM2711_DISPLAY_HVS6_PLANES_H
#define KERN_DRIVERS_GPU_BCM2711_DISPLAY_HVS6_PLANES_H

#include <stdbool.h>
#include <stdint.h>

/* The formats a plane's image may have: RGB32 in either byte order, and two-plane NV12. */
#define HVS6_FORMAT_BGRA		0U
#define HVS6_FORMAT_RGBA		1U
#define HVS6_FORMAT_NV12		2U

/* The colour spaces of an NV12 picture, as the image descriptor names them. */
#define HVS6_COLOUR_BT601		0U
#define HVS6_COLOUR_BT709		1U
#define HVS6_COLOUR_BT2020		2U

/* An unscaled RGB32 plane is eight words, an NV12 picture at its own size nineteen. */
#define HVS6_RGB_WORDS			8U
#define HVS6_NV12_WORDS			19U

/* The most words an overlay's plane takes, and the planes a list stacks besides the console. */
#define HVS6_OVERLAY_MAX_WORDS		HVS6_NV12_WORDS
#define HVS6_OVERLAYS			2U

/* The words of the resident polyphase filter kernel. */
#define HVS6_FILTER_WORDS		11U

/* The line buffer's words each overlay owns (half of the 1024-word buffer each). */
#define HVS6_LINE_BUFFER_REGION		512U

/* The widest NV12 row an overlay's pixel memory holds, in bytes. */
#define HVS6_NV12_PITCH_MAX		8160U

/*
 * Values referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_regs.h
 * (SCALER6_CTL0_*, SCALER6_CTL2_*, SCALER6D_CTL0_ALPHA_MASK_FIXED,
 * SCALER6D_CTL2_CSC_ENABLE, SCALER6D_CTL2_BRCM_CFC_CONTROL_MASK,
 * SCALER6_PTR0_*, SCALER_PPF_*, HVS_PIXEL_FORMAT_YCBCR_YUV420_2PLANE,
 * HVS_PIXEL_ORDER_XYCBCR): the plane words' fields.
 */
#define HVS6_WORD_VALID			0x40000000U
#define HVS6_WORD_NEXT_SHIFT		24U
#define HVS6_WORD_FIXED_ALPHA		0x000c0000U
#define HVS6_WORD_UNITY			0x00008000U
#define HVS6_WORD_YUV420_2PLANE		9U
#define HVS6_WORD_CSC			0x00080000U
#define HVS6_WORD_CONVERSION_SHIFT	20U
#define HVS6_WORD_PREMULTIPLIED		0x20000000U
#define HVS6_WORD_ALPHA_OPAQUE		0x0000fff0U
#define HVS6_WORD_CONTEXT		0xc0c0c0c0U
#define HVS6_WORD_AUTO_GAIN		0x40000000U
#define HVS6_WORD_RATIO_MASK		0x01ffff00U
#define HVS6_WORD_PHASE_MASK		0x0000007fU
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
static inline uint32_t hvs6_nv12_line_buffer_words(uint32_t src_width);
static inline uint32_t hvs6_nv12_conversion(uint32_t colour, bool full_range);
static inline uint32_t hvs6_rgb_overlay_words(const struct hvs6_overlay *overlay, uint32_t memory, uint32_t *words);
static inline uint32_t hvs6_nv12_overlay_words(const struct hvs6_overlay *overlay, const struct hvs6_plane_places *places, uint32_t *words);
static inline uint32_t hvs6_overlay_words(const struct hvs6_overlay *overlay, uint32_t index, const struct hvs6_plane_places *places, uint32_t *words);
static inline bool hvs6_below_shown(const struct hvs6_overlay *overlays, uint32_t count);
static inline void hvs6_filter_words(uint32_t *words);
static inline uint32_t hvs6_list_stack(const struct hvs6_list_parts *parts, uint32_t *words);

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
 * Encodes an NV12 picture shown at its own size (the first overlay only).
 *
 * The Y half needs no scaling, so the plane is a unity one, but the CbCr
 * half is half the size and the polyphase filter doubles it on both axes:
 * control (valid, its length, linear rows, fixed alpha, unity, the order
 * Y then Cb then Cr, both channels' methods polyphase or none, the 4:2:0
 * two-plane format), position, alpha with the colour conversion, the
 * source size, context, the Y and the CbCr halves' pixel memory, address
 * and pitch, the line buffer, the CbCr channel's horizontal and vertical
 * steps with the vertical context, and the filter kernel's place four
 * times.
 *
 * Values referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_regs.h
 * (SCALER6_CTL0_*, SCALER6_CTL2_*, SCALER6_PTR0_*, SCALER_PPF_*).
 * Procedure referenced: Linux v6.19 drivers/gpu/drm/vc4/vc4_plane.c
 * (vc6_plane_mode_set, vc4_plane_setup_clipping_and_scaling,
 * vc4_write_scaling_parameters: the order of the words).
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

	/* The first Y sample and the first CbCr pair of the source rectangle (both even). */
	luma = overlay->physical + (uint64_t)overlay->src_y * overlay->pitch + overlay->src_x;
	chroma = overlay->physical + overlay->chroma_offset + (uint64_t)(overlay->src_y / 2U) * overlay->pitch + overlay->src_x;
	conversion = hvs6_nv12_conversion(overlay->colour, overlay->full_range);

	/* Control, position, alpha and conversion, size and context. */
	words[0] = HVS6_WORD_VALID | (HVS6_NV12_WORDS << HVS6_WORD_NEXT_SHIFT) | HVS6_WORD_FIXED_ALPHA | HVS6_WORD_UNITY | HVS6_WORD_YUV420_2PLANE;
	words[1] = (overlay->dst_y << 16) | overlay->dst_x;
	words[2] = HVS6_WORD_PREMULTIPLIED | HVS6_WORD_CSC | (conversion << HVS6_WORD_CONVERSION_SHIFT) | HVS6_WORD_ALPHA_OPAQUE;
	words[3] = ((overlay->src_height - 1U) << 16) | (overlay->src_width - 1U);
	words[4] = HVS6_WORD_CONTEXT;

	/* The Y half, then the CbCr half: pixel memory with the address's top, the address, the pitch. */
	words[5] = HVS6_UPM_NV12_LUMA | (uint32_t)((luma >> 32) & 0xffU);
	words[6] = (uint32_t)luma;
	words[7] = overlay->pitch;
	words[8] = HVS6_UPM_NV12_CHROMA | (uint32_t)((chroma >> 32) & 0xffU);
	words[9] = (uint32_t)chroma;
	words[10] = overlay->pitch;

	/* The line buffer, then the CbCr channel doubled across and down, with the vertical step's context. */
	words[11] = places->line_buffer;
	words[12] = hvs6_chroma_step(overlay->src_width / 2U, overlay->dst_width);
	words[13] = hvs6_chroma_step(overlay->src_height / 2U, overlay->dst_height);
	words[14] = HVS6_WORD_CONTEXT;

	/* The filter kernel, once for each of the four uses. */
	words[15] = places->filter;
	words[16] = places->filter;
	words[17] = places->filter;
	words[18] = places->filter;

	/* Succeeded: one plane. */
	return HVS6_NV12_WORDS;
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
