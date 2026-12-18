/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The second pipe of display 20 and what it shares with the first
 * (pipe.c).
 *
 * The built-in panel keeps the firmware's pipe A.  An external output is
 * lit on pipe B with its own transcoder B: the pipe's power well, the
 * transcoder's timings and DDI function, the M/N ratios of a DisplayPort
 * stream, the transcoder clock from the port, the DisplayPort training
 * patterns, the DDI buffer, and the pipe's first plane.  These are the
 * pieces; the outputs (outputs.c) run them in the order a mode set
 * needs.
 *
 * Two things are shared with pipe A.  The display buffer: with one pipe
 * the firmware may have joined the memory bus so pipe A uses all four
 * slices; a second pipe needs the bus split, pipe A in slices 0 and 1
 * and pipe B in slices 2 and 3, so pipe A's planes are moved into their
 * half first.  And the PUnit's power demand: the pipes, display buffer
 * slices, PHYs, PLLs, DDI clock and voltage the display uses are raised
 * before the second pipe lights and put back after it goes dark.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_PIPE_H
#define DRIVERS_GPU_XE_DISPLAY_PIPE_H

#include <stdint.h>

#include "dp.h"

#include "drivers/gpu/display/timing.h"

struct xe_de;

/* The pipe and transcoder an external output uses. */
#define XE_PIPE_EXTERNAL		1U

/* The signals of a transcoder's DDI function. */
#define XE_PIPE_HDMI			0U
#define XE_PIPE_DVI			1U
#define XE_PIPE_DP			2U

/*
 * The power demand the display asks of the PUnit: the fields of its two
 * request words, as the driver raises and restores them.
 */
struct xe_pmdemand {
	unsigned pipes;
	unsigned dbufs;
	unsigned phys;
	unsigned plls;
	unsigned ddiclk_mhz;
	unsigned voltage;
};

/*
 * The display buffer as the driver splits it for two pipes: pipe A's
 * first plane and cursor ranges (blocks, start in bits 11:0, end less
 * one in bits 27:16) before and after, whether the bus was joined.
 */
struct xe_dbuf_split {
	unsigned joined;
	uint32_t plane_before;
	uint32_t cursor_before;
	uint32_t plane_after;
	uint32_t cursor_after;
};

/*
 * ==== The hardware (outputs.c calls these) ====
 */

/* Turns pipe B's power well on or off.  Returns 0, or ETIMEDOUT. */
int
drv_xe_pipe_power(
	struct xe_de *de,
	int on);

/*
 * Splits the display buffer for a second pipe when the firmware joined
 * the bus: pipe A's planes moved into slices 0 and 1, the bus split,
 * slices 2 and 3 powered.  Stores what it did for drv_xe_pipe_dbuf_end().
 *
 * pipe_a_lit is nonzero while the panel's pipe A is lit (its power well
 * on).  When it is 0, nothing of pipe A is read or written (its planes'
 * and cursor's buffer ranges, watermarks and surfaces, its memory bus box
 * control, its frame counter): split's before and after stay 0 with
 * joined 1 when the bus was joined, and only the trackers' halves and the
 * bus's split are written; the panel's cold light places pipe A's planes
 * itself from the bus's join bit.
 *
 * plane_words, when not NULL, are the watermark words pipe A's first plane
 * takes in its half (XE_WM_LEVELS + 3 of them: the levels 0 to
 * XE_WM_LEVELS - 1, the transition, the SAGV level and its transition),
 * which the caller made for the part drv_xe_pipe_split_plan() plans from
 * the plane's and the cursor's ranges as the registers hold them
 * (drv_xe_native_split_words()), holding the panel's plane lock from then
 * to this call's end.  NULL turns the words the plane has off where its
 * smaller part cannot hold them for linear rows (drv_xe_wm_fit_word()).
 *
 * Returns 0, ENOSPC when pipe A's planes do not fit their half, or
 * ETIMEDOUT.
 */
int
drv_xe_pipe_dbuf_begin(
	struct xe_de *de,
	struct xe_dbuf_split *split,
	int pipe_a_lit,
	const uint32_t *plane_words);

/* Lets slices 2 and 3 go after pipe B is dark; pipe A stays in its half. */
void
drv_xe_pipe_dbuf_end(
	struct xe_de *de,
	const struct xe_dbuf_split *split);

/*
 * Raises the power demand to at least the given one, from what the
 * request words hold, and waits for the PUnit.  Stores the words as they
 * were for drv_xe_pipe_pmdemand_restore().  Returns 0, or ETIMEDOUT.
 */
int
drv_xe_pipe_pmdemand_raise(
	struct xe_de *de,
	const struct xe_pmdemand *demand,
	uint32_t *saved);

/* Puts the power demand back as it was. */
void
drv_xe_pipe_pmdemand_restore(
	struct xe_de *de,
	const uint32_t *saved);

/*
 * ==== The same pieces for a transcoder the caller names (0 for A, 1 for
 *      B; the panel's cold power off and on use A) ====
 */

/* Selects (on nonzero) the port's clock for a transcoder, or none (on 0). */
void
drv_xe_pipe_transcoder_clock(
	struct xe_de *de,
	unsigned transcoder,
	unsigned ddi,
	int on);

/* Sets the DisplayPort pattern a transcoder sends; pattern 1 enables its DP transport as drv_xe_pipe_dp_pattern() does. */
void
drv_xe_pipe_transcoder_dp_pattern(
	struct xe_de *de,
	unsigned transcoder,
	unsigned pattern,
	unsigned enhanced_framing);

/* Writes a transcoder's DDI function word with its enable bit clear. */
void
drv_xe_pipe_transcoder_ddi_select(
	struct xe_de *de,
	unsigned transcoder,
	uint32_t ddi_function);

/* Writes a transcoder's DDI function word with its enable bit set. */
void
drv_xe_pipe_transcoder_ddi_enable(
	struct xe_de *de,
	unsigned transcoder,
	uint32_t ddi_function);

/*
 * Enables a transcoder (its configuration word as given, the enable set)
 * and waits for its state to say it runs (up to 100 ms).  Returns 0, or
 * ETIMEDOUT.
 */
int
drv_xe_pipe_transcoder_enable(
	struct xe_de *de,
	unsigned transcoder,
	uint32_t configuration);

/*
 * Disables a transcoder, waits for its state to say it stopped (a line
 * when it does not), and clears its DDI function's enable and port.
 */
void
drv_xe_pipe_transcoder_disable(
	struct xe_de *de,
	unsigned transcoder);

/*
 * Enables a port's DDI buffer from words the caller has (the panel's, as
 * the takeover read them): the die-to-die link enabled and its state
 * waited for, the PHY's buffer control's width, data width and reversal
 * fields from port_buffer, the DDI buffer control written with
 * ddi_buffer (its enable set), and the PHY's leaving idle waited for.
 * Returns 0, or ETIMEDOUT.
 */
int
drv_xe_pipe_ddi_buffer_on(
	struct xe_de *de,
	unsigned ddi,
	uint32_t port_buffer,
	uint32_t ddi_buffer);

/*
 * Disables a port's DDI buffer and its die-to-die link (each state waited
 * for, a line when it does not come) and the transcoder's DP transport.
 */
void
drv_xe_pipe_transcoder_buffer_off(
	struct xe_de *de,
	unsigned transcoder,
	unsigned ddi);

/*
 * ==== Transcoder and pipe B ====
 */

/* Selects (on nonzero) or deselects the port's clock for transcoder B. */
void
drv_xe_pipe_clock(
	struct xe_de *de,
	unsigned ddi,
	int on);

/*
 * Configures transcoder and pipe B for a mode: the timings, the pipe's
 * source size, 8 bits a colour, the M/N and the MSA of a DisplayPort
 * stream (m_n not NULL), the transcoder left disabled.
 */
void
drv_xe_pipe_configure(
	struct xe_de *de,
	const struct gpu_display_timing *timing,
	const struct xe_dp_m_n *m_n);

/*
 * Enables the transcoder's DDI function and the transcoder, and waits for
 * the pipe to run.  Returns 0, or ETIMEDOUT when its frame counter does
 * not move.
 */
int
drv_xe_pipe_enable(
	struct xe_de *de,
	uint32_t ddi_function);

/*
 * Writes the transcoder's DDI function word with its enable bit clear, so
 * the transcoder's DisplayPort transport reaches the port for the
 * training before the transcoder runs.
 */
void
drv_xe_pipe_ddi_select(
	struct xe_de *de,
	uint32_t ddi_function);

/* Disables the transcoder, waits for it to stop, and clears its DDI function. */
void
drv_xe_pipe_disable(
	struct xe_de *de);

/*
 * Sets the DisplayPort pattern transcoder B sends (dp.h's XE_DP_PATTERN_*):
 * the first enables the port's DP transport with pattern 1.
 */
void
drv_xe_pipe_dp_pattern(
	struct xe_de *de,
	unsigned pattern,
	unsigned enhanced_framing);

/*
 * Enables the port's DDI buffer: the die-to-die link, the buffer with the
 * lanes, the lane reversal and 10-bit data, and waits for the PHY to
 * leave idle.  Returns 0, or ETIMEDOUT.
 */
int
drv_xe_pipe_buffer_on(
	struct xe_de *de,
	unsigned ddi,
	unsigned lanes,
	unsigned reversal);

/* Disables the port's DDI buffer, its die-to-die link and the DP transport. */
void
drv_xe_pipe_buffer_off(
	struct xe_de *de,
	unsigned ddi);

/*
 * Points pipe B's first plane at a linear 32-bit frame in the GGTT, with
 * the display buffer slices 2 and 3 and watermarks for the mode, and
 * enables it.  rgbx says R in the low byte.  The watermarks are those for
 * either layout of a frame (linear rows or Tile4, drv_xe_planes_wm() in
 * XE_PLANES_EITHER) when they fit the plane's part; else those for linear
 * rows alone.  Returns nonzero for the first, 0 for the second (a Tile4
 * frame must then not be flipped to).
 */
int
drv_xe_pipe_plane(
	struct xe_de *de,
	const struct gpu_display_timing *timing,
	uint32_t ggtt_address,
	uint32_t stride_bytes,
	int rgbx);

/* Flips pipe B's first plane to another frame of the same layout (latched at the next vertical blank). */
void
drv_xe_pipe_flip(
	struct xe_de *de,
	uint32_t ggtt_address,
	int rgbx);

/*
 * Flips pipe B's first plane to a frame of its own layout: a stride field
 * (64-byte units, or tiles for Tile4), the byte order and the tiling,
 * latched at the next vertical blank.
 */
void
drv_xe_pipe_flip_surface(
	struct xe_de *de,
	uint32_t ggtt_address,
	uint32_t stride_field,
	int rgbx,
	int tile4);

/* Reports the address pipe B's first plane scans out now. */
uint32_t
drv_xe_pipe_live(
	struct xe_de *de);

/* Reports pipe B's frame counter. */
uint32_t
drv_xe_pipe_frame(
	struct xe_de *de);

/* Disables pipe B's first plane. */
void
drv_xe_pipe_plane_off(
	struct xe_de *de);

/* Reports the display's present CD clock in kHz. */
uint32_t
drv_xe_pipe_cdclk_khz(
	struct xe_de *de);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Works out the transcoder's timing words: the horizontal total, blank
 * and sync, the vertical total, blank and sync (each the end less one in
 * bits 31:16 and the start or active less one below), and the pipe's
 * source size.
 */
void
drv_xe_pipe_timing_words(
	const struct gpu_display_timing *timing,
	uint32_t *words);

/* Works out the transcoder's DDI function word for a port, signal, lanes and the sync polarities. */
uint32_t
drv_xe_pipe_ddi_function(
	unsigned ddi,
	unsigned signal,
	unsigned lanes,
	unsigned timing_flags,
	int scrambling);

/*
 * Works out the CD clock in kHz from the straps (the reference), the CD
 * clock PLL's word, the CD clock control and the squash.
 */
uint32_t
drv_xe_pipe_cdclk_from(
	uint32_t straps,
	uint32_t pll,
	uint32_t control,
	uint32_t squash);

/*
 * Plans pipe A's planes in slices 0 and 1 of a joined bus: the first
 * plane keeps its start and ends where the cursor's part (same size)
 * begins at the half's end.  Returns 0, or ENOSPC when the first plane
 * would keep fewer than 32 blocks.
 */
int
drv_xe_pipe_split_plan(
	struct xe_dbuf_split *split,
	uint32_t half_blocks);

/* Raises the request words' fields to at least the demand's, in place. */
void
drv_xe_pipe_pmdemand_words(
	const struct xe_pmdemand *demand,
	uint32_t *word0,
	uint32_t *word1);

/*
 * Reports the memory bus box control word of pipe A: the firmware's word
 * while the bus is joined (joined nonzero), else the word a split bus
 * gives pipe A (the one drv_xe_pipe_dbuf_begin() writes, with the
 * credits of drv_xe_pipe_dbox_bw() added on a display that has them).
 */
uint32_t
drv_xe_pipe_dbox_word(
	unsigned joined,
	uint32_t firmware);

/*
 * Reports the bandwidth credits a pipe's memory bus box control carries
 * on a display of the given traits: on one with XE_DISPLAY_DBOX_BW, eight
 * credits for the only active pipe of its display buffer bank (pipes A
 * and D share one, B and C the other) and four otherwise; 0 on another
 * display.  active holds a bit for each active pipe (bit 0 pipe A).
 */
uint32_t
drv_xe_pipe_dbox_bw(
	uint32_t traits,
	unsigned pipe,
	unsigned active);

/*
 * Prepares a transcoder's chicken register for its enable on a display of
 * the given traits: on display 14 the stream's end-of-line workaround is
 * cleared and the FEC jitter workaround set; on another display nothing
 * is written.
 */
void
drv_xe_pipe_transcoder_chicken(
	struct xe_de *de,
	unsigned transcoder);

/*
 * Copies the power demand's fields the display's pipes set from the two
 * words in from (from[0] the first request word, from[1] the second)
 * into *word0 and *word1: every bit but the voltage (word 0 bits 14:12),
 * the CD clock's MHz (word 1 bits 30:20), the display buffer slices (word
 * 0 bits 5:4) and the request bit (word 1 bit 31), which keep what *word0
 * and *word1 hold.  Pure; any value is taken.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (XELPDP_PMDEMAND_*).
 */
void
drv_xe_pipe_pmdemand_display_words(
	const uint32_t *from,
	uint32_t *word0,
	uint32_t *word1);

/*
 * Sets the power demand's fields to those of a display with no pipe lit,
 * in place: the pipes (word 0 bits 7:6), the PHYs (word 0 bits 2:0) and
 * the DDI clock (word 1 bits 18:8) 0, the PLLs (word 1 bits 2:0) 1 (the
 * CD clock's); every other field kept.  Pure; any value is taken.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (XELPDP_PMDEMAND_*)
 * and intel_pmdemand.c (intel_pmdemand_atomic_check()).
 */
void
drv_xe_pipe_pmdemand_idle_words(
	uint32_t *word0,
	uint32_t *word1);

/* Reports the voltage index a DDI clock in kHz needs: 1 above 594 MHz, else 0. */
unsigned
drv_xe_pipe_ddi_voltage(
	uint32_t port_clock_khz);

#endif /* DRIVERS_GPU_XE_DISPLAY_PIPE_H */
