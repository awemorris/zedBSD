/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decode of a sink's EDID, shared by the display controllers' drivers:
 * the identity, the size, the range limits, what the CTA-861 extensions say
 * of HDMI, and every progressive timing the sink names, in the EDID's order,
 * the detailed timings of the DisplayID sections in its extensions last.
 * A DisplayID section that cannot be read adds nothing; the rest of the
 * decode stands.
 */

#ifndef DRIVERS_GPU_DISPLAY_EDID_H
#define DRIVERS_GPU_DISPLAY_EDID_H

#include <stdint.h>

#include "drivers/gpu/display/timing.h"

/* The bytes of one EDID block, and the blocks a decode reads at most. */
#define GPU_EDID_BLOCK_BYTES		128U
#define GPU_EDID_BLOCKS_MAX		4U

/* The timings a decode keeps at most; the rest are dropped in the EDID's order. */
#define GPU_EDID_TIMINGS_MAX		64U

/* The characters of a display descriptor's text, and the room for it with its end. */
#define GPU_EDID_TEXT_BYTES		14U

/*
 * What one EDID says, decoded.
 *
 * A decode fills the whole structure; the caller owns it.  It is large (a
 * few kilobytes), so a kernel caller allocates it rather than putting it on
 * the stack.
 */
struct gpu_edid {
	/* The blocks decoded (the base block and the good extensions), and the extensions dropped for a bad checksum. */
	uint32_t blocks;
	uint32_t bad_blocks;

	/* The identity: the three vendor letters, the product code, the serial number and its text (0xff descriptor). */
	char vendor[4];
	uint32_t product;
	uint32_t serial;
	char serial_text[GPU_EDID_TEXT_BYTES];
	char name[GPU_EDID_TEXT_BYTES];

	/* The version and revision, a digital input, and the screen size in mm (0 when not given). */
	uint32_t version;
	uint32_t revision;
	uint32_t digital;
	uint32_t width_mm;
	uint32_t height_mm;

	/*
	 * The range limits descriptor (0xfd), when has_range: the vertical rate
	 * in hertz, the horizontal rate in kHz, and the highest pixel clock in
	 * kHz (0 when not given).
	 */
	uint32_t has_range;
	uint32_t v_min_hz;
	uint32_t v_max_hz;
	uint32_t h_min_khz;
	uint32_t h_max_khz;
	uint32_t range_pixel_max_khz;

	/*
	 * Whether the range is one a sink takes any timing inside of, not only
	 * timings of a formula: range_limits_only when the range descriptor's
	 * byte 10 is 0x01 ("range limits only"), continuous when the EDID is
	 * version 1.4 or later and its feature byte (24) has bit 0 set
	 * (continuous frequency).  Both are 0 without a range.
	 */
	uint32_t range_limits_only;
	uint32_t continuous;

	/*
	 * HDMI: hdmi when a CTA-861 extension has the HDMI vendor block (a sink
	 * without it is a DVI sink), the highest TMDS clock that block gives in
	 * kHz (0 when not given), and from the HDMI Forum block the highest
	 * TMDS character rate in kHz (0 when not given) and whether the sink
	 * has the status and control channel that scrambling needs.
	 */
	uint32_t cta;
	uint32_t hdmi;
	uint32_t hdmi_tmds_max_khz;
	uint32_t forum_tmds_max_khz;
	uint32_t scdc;

	/*
	 * The preferred timing, when has_preferred: the first detailed timing
	 * of the base block, unless the first DisplayID timing marked
	 * preferred has more active pixels (width times height) or the base
	 * block has none; then that DisplayID timing.
	 */
	uint32_t has_preferred;
	struct gpu_display_timing preferred;

	/* Every progressive timing the sink names, in the EDID's order, without repeats. */
	uint32_t timing_count;
	struct gpu_display_timing timings[GPU_EDID_TIMINGS_MAX];
};

int gpu_edid_decode(const uint8_t *bytes, uint32_t length, struct gpu_edid *edid);

/*
 * Adds the detailed timings of the DisplayID sections in an EDID's
 * extension blocks (Type I, tag 0x03, of DisplayID 1.3, and Type VII, tag
 * 0x22, of DisplayID 2.0, each read in a section of either version) to a
 * decode of the same bytes, each with the source
 * GPU_DISPLAY_TIMING_DISPLAYID, in the EDID's order and without repeats.
 * gpu_edid_decode() makes this call itself as its last step; called again
 * on its decode it adds nothing (every timing is a repeat).  The first
 * timing marked preferred that passes the checks below, whether it was
 * added, was a repeat of one kept, or was dropped from a full list,
 * becomes edid->preferred (has_preferred set) when the base block gave
 * no preferred timing or gave one of fewer active pixels (width times
 * height): a sink past the base block's sizes names its own size there
 * and keeps a smaller one in the base block.
 *
 * The extensions read are blocks 1 to the least of the base block's count
 * (byte 126), the whole blocks length holds less one, and
 * GPU_EDID_BLOCKS_MAX less one.  A block is a DisplayID extension when its
 * checksum is good and its byte 0 is 0x70; its section starts at byte 1:
 * the version in the high nibble of byte 1, the payload bytes in byte 2,
 * the section's checksum byte at 5 plus the payload, and its data blocks
 * from byte 5 (a tag, a revision and a payload length, then the payload).
 * A section of version 1 or 2 is read; in it a data block of tag 0x03
 * (Type I) gives the clock in 10 kHz units, one of tag 0x22 (Type VII) in
 * kHz; each timing is 20 bytes, its 16-bit fields little-endian: bytes 0 to 2
 * the clock less one; byte 3 the options (bit 7 preferred, bit 4
 * interlaced); then the horizontal active, blank, front porch (bit 15 the
 * sync's positive polarity) and sync width at 4, 6, 8 and 10, and the
 * vertical ones at 12, 14, 16 and 18, each less one.  The back porch is
 * the blank less the front porch and the sync.  A timing that is
 * interlaced, has a front porch and sync at least its blank, a horizontal
 * or vertical active of fewer than 16, or no refresh
 * (gpu_display_timing_refresh()) is not added.  The flags are the two
 * polarities.
 *
 * A section whose checksum or header is bad (a version other than 1 or 2, the
 * checksum byte past 126, the bytes from 1 to the checksum byte not
 * summing to 0 modulo 256) adds nothing; in a good one, the data blocks
 * before one that runs past the section are read, and a timing block whose
 * length is not a multiple of 20 bytes adds nothing.  Timings past
 * GPU_EDID_TIMINGS_MAX are dropped, as gpu_edid_decode() drops them.
 *
 * The bytes are untrusted: nothing outside the length given and the
 * blocks counted is read, and the walk ends at each section's end.
 *
 * Returns 0 with *added the timings added (0 or more), or EINVAL when
 * bytes, edid or added is NULL, length is shorter than a block, or edid
 * holds no decode (edid->blocks == 0); on EINVAL edid is unchanged and
 * *added, when added is not NULL, is 0.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/drm_displayid_internal.h (struct displayid_header,
 * struct displayid_block, struct displayid_detailed_timings_1); the VESA
 * DisplayID Standard Versions 1.3 and 2.0 were not available to check
 * against, and Linux does not read the interlace bit: its place is the
 * one the zedBSD loader reads (bootloader/uefi/video.c).
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/drm_edid.c
 * (drm_mode_displayid_detailed(), add_displayid_detailed_1_modes(),
 * add_displayid_detailed_modes(): the two tags in a section of any
 * version) and drivers/gpu/drm/drm_displayid.c (validate_displayid(),
 * displayid_iter_block()).
 */
int gpu_edid_displayid(const uint8_t *bytes, uint32_t length, struct gpu_edid *edid, uint32_t *added);

#endif
