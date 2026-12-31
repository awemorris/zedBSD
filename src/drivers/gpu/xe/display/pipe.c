/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The second pipe of display 20 (see pipe.h).
 *
 * Transcoder and pipe B's registers are pipe A's 4 KiB further, and the
 * transcoder is the pipe's own.  The timings take the active, blank and
 * sync of each direction less one; on display 13 and later the vertical
 * blank starts at line 1 and the set context latency carries the delay
 * from the end of the active lines (none here).
 *
 * The display buffer has four slices of 1024 blocks.  A plane's range is
 * counted from the start of its pipe's memory bus half (slice 0 for pipe
 * A, slice 2 for pipe B), so pipe A's ranges keep their numbers when the
 * bus is split, as long as they end within the first 2048 blocks.  A
 * moved range takes effect when the plane's surface is written again, at
 * the next vertical blank; the bus is split only after pipe A's planes
 * are in their half.
 *
 * The power demand's fields only ever rise here before pipe B lights;
 * the words the firmware or the panel left are put back after it goes
 * dark.
 */

#include "pipe.h"
#include "cursor.h"
#include "cdclk.h"
#include "cx0.h"
#include "de-regs.h"
#include "planes.h"
#include "power-well.h"
#include "../platform.h"
#include <kern/kcrt.h>

#include <kern/clock.h>
#include <kern/klog.h>
#include <kern/sched.h>

#include <uapi/errno.h>

/*
 * Transcoder B's registers and pipe B's, pipe A's 4 KiB further: the
 * timings, the source size, the vertical sync shift, the pixel
 * multiplier, the data and link M/N (the transfer unit less one in bits
 * 30:25 of data M), the set context latency, the DDI function and its
 * second word, the MSA, the DisplayPort transport control and status, the
 * transcoder's configuration (enable, state), the pipe's miscellany, the
 * memory bus credits, and the first plane's colour control.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_TRANS_HTOTAL_A,
 * _TRANS_HBLANK_A, _TRANS_HSYNC_A, _TRANS_VTOTAL_A, _TRANS_VBLANK_A,
 * _TRANS_VSYNC_A, _PIPEASRC, _TRANS_VSYNCSHIFT_A, _TRANS_MULT_A,
 * _PIPEA_DATA_M1, _PIPEA_DATA_N1, _PIPEA_LINK_M1, _PIPEA_LINK_N1,
 * TU_SIZE_MASK, _TRANS_A_SET_CONTEXT_LATENCY, _TRANS_DDI_FUNC_CTL_A,
 * _TRANS_DDI_FUNC_CTL2_A, _TRANSA_MSA_MISC, _TGL_DP_TP_CTL_A,
 * _TGL_DP_TP_STATUS_A, _TRANSACONF, TRANSCONF_ENABLE,
 * TRANSCONF_STATE_ENABLE, _PIPE_MISC_A), skl_watermark_regs.h
 * (_PIPEA_MBUS_DBOX_CTL) and skl_universal_plane_regs.h
 * (_PLANE_COLOR_CTL_1_A, PLANE_COLOR_PLANE_GAMMA_DISABLE).
 */
#define XE_PIPE_STRIDE			0x1000U
#define XE_TRANS_HTOTAL			0x60000U
#define XE_PIPE_SOURCE			0x6001cU
#define XE_TRANS_VSYNCSHIFT		0x60028U
#define XE_TRANS_MULT			0x6002cU
#define XE_TRANS_DATA_M			0x60030U
#define XE_TRANS_DATA_N			0x60034U
#define XE_TRANS_LINK_M			0x60040U
#define XE_TRANS_LINK_N			0x60044U
#define XE_TRANS_TU_SHIFT		25U
#define XE_TRANS_CONTEXT_LATENCY	0x6007cU
#define XE_TRANS_DDI			0x60400U
#define XE_TRANS_DDI2			0x60404U
#define XE_TRANS_MSA			0x60410U
#define XE_TRANS_DP_TP			0x60540U
#define XE_TRANS_DP_TP_STATUS		0x60544U
#define XE_TRANS_CONFIG			0x70008U
#define XE_TRANS_ON			0x80000000U
#define XE_TRANS_RUNNING		0x40000000U
#define XE_PIPE_MISC			0x70030U
#define XE_PIPE_DBOX			0x7003cU
#define XE_PLANE_COLOR			0x701ccU
#define XE_PLANE_GAMMA_OFF		0x00002000U

/*
 * The DDI function word: the enable, the port (bits 30:27, the DDI plus
 * one), the mode (bits 26:24: HDMI 0, DVI 1, DisplayPort SST 2), 8 bits a
 * colour (0 in bits 22:20), the sync polarities, HDMI's high TMDS
 * character rate and scrambling, the lanes less one (bits 3:1).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h
 * (TRANS_DDI_FUNC_ENABLE, TGL_TRANS_DDI_SELECT_PORT(),
 * TRANS_DDI_MODE_SELECT_HDMI, TRANS_DDI_MODE_SELECT_DVI,
 * TRANS_DDI_MODE_SELECT_DP_SST, TRANS_DDI_BPC_8, TRANS_DDI_PVSYNC,
 * TRANS_DDI_PHSYNC, TRANS_DDI_HIGH_TMDS_CHAR_RATE,
 * TRANS_DDI_HDMI_SCRAMBLING, TRANS_DDI_PORT_WIDTH()) and intel_ddi.c
 * (intel_ddi_transcoder_func_reg_val_get()).
 */
#define XE_DDI_FUNCTION_ON		0x80000000U
#define XE_DDI_PORT_SHIFT		27U
#define XE_DDI_MODE_SHIFT		24U
#define XE_DDI_V_POSITIVE		0x00020000U
#define XE_DDI_H_POSITIVE		0x00010000U
#define XE_DDI_HIGH_TMDS		0x00000010U
#define XE_DDI_SCRAMBLING		0x00000001U
#define XE_DDI_WIDTH_SHIFT		1U

/*
 * The MSA's synchronous clock and 8 bits a colour.
 *
 * Values referenced: VESA DisplayPort 1.4 (the MSA MISC0 byte), as Linux
 * v6.8.12 include/drm/display/drm_dp.h names it (DP_MSA_MISC_SYNC_CLOCK,
 * DP_MSA_MISC_8_BPC).
 */
#define XE_MSA_SYNC_CLOCK		0x01U
#define XE_MSA_8_BPC			0x20U

/*
 * The DisplayPort transport control: the enable, enhanced framing, and the
 * pattern (bits 10:8: pattern 1 0, 2 1, idle 2, normal 3, 3 4, 4 5); the
 * status's idle patterns sent.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (DP_TP_CTL_ENABLE,
 * DP_TP_CTL_MODE_SST, DP_TP_CTL_ENHANCED_FRAME_ENABLE,
 * DP_TP_CTL_LINK_TRAIN_MASK, DP_TP_CTL_LINK_TRAIN_PAT1 to PAT4,
 * DP_TP_CTL_LINK_TRAIN_IDLE, DP_TP_CTL_LINK_TRAIN_NORMAL,
 * DP_TP_STATUS_IDLE_DONE).
 */
#define XE_DP_TP_ON			0x80000000U
#define XE_DP_TP_ENHANCED		0x00040000U
#define XE_DP_TP_PATTERN_MASK		0x00000700U
#define XE_DP_TP_PATTERN_1		0x00000000U
#define XE_DP_TP_PATTERN_2		0x00000100U
#define XE_DP_TP_IDLE			0x00000200U
#define XE_DP_TP_NORMAL			0x00000300U
#define XE_DP_TP_PATTERN_3		0x00000400U
#define XE_DP_TP_PATTERN_4		0x00000500U

/*
 * The transcoder clock selection of transcoder A (a transcoder's is 4
 * bytes after the one before; the PHY plus one in bits 31:28, 0 for
 * none), and the PHYs of display 13 and later: A and B, then F to I for
 * the Type-C ports.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_TRANS_CLK_SEL_A,
 * _TRANS_CLK_SEL_B, TGL_TRANS_CLK_SEL_PORT(), TGL_TRANS_CLK_SEL_DISABLED),
 * intel_display.c (intel_port_to_phy()) and intel_ddi.c
 * (intel_ddi_enable_transcoder_clock(): the PHY on display 13 and later).
 */
#define XE_TRANS_CLOCK			0x46140U
#define XE_TRANS_CLOCK_STRIDE		4U
#define XE_TRANS_CLOCK_SHIFT		28U
#define XE_PHY_TC1			5U

/*
 * The DDI buffer control: the enable, the die-to-die link's enable and
 * state (display 20; display 14 has the same two bits in the PHY's first
 * buffer control), 10-bit data (0 in bits 19:18), the lane reversal,
 * the lanes (bits 3:1: one 0, two 1, three 4, four 3); and in the port's first
 * PHY buffer control, the PHY idle, the data width, the reversal and the
 * lanes.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_DDI_BUF_CTL_A,
 * _DDI_BUF_CTL_B, DDI_BUF_CTL_ENABLE, XE2LPD_DDI_BUF_D2D_LINK_ENABLE,
 * XE2LPD_DDI_BUF_D2D_LINK_STATE, DDI_BUF_PORT_DATA_10BIT,
 * DDI_BUF_PORT_REVERSAL, DDI_PORT_WIDTH()), intel_cx0_phy_regs.h
 * (XELPDP_PORT_BUF_PHY_IDLE, XELPDP_PORT_BUF_PORT_DATA_WIDTH_MASK,
 * XELPDP_PORT_REVERSAL, XELPDP_PORT_WIDTH()) and intel_ddi.c
 * (intel_wait_ddi_buf_active(), intel_wait_ddi_buf_idle(): 10 ms,
 * mtl_ddi_enable_d2d(): 100 us).
 */
#define XE_DDI_BUFFER			0x64000U
#define XE_DDI_BUFFER_STRIDE		0x100U
#define XE_DDI_BUFFER_ON		0x80000000U
#define XE_DDI_D2D			0x20000000U
#define XE_DDI_D2D_STATE		0x10000000U
#define XE_DDI_REVERSAL			0x00010000U
#define XE_DDI_BUFFER_WIDTH_MASK	0x0000000eU
#define XE_PORT_BUF_IDLE		0x00000080U
#define XE_PORT_BUF_DATA_MASK		0x000c0000U
#define XE_PORT_BUF_REVERSAL		0x00010000U
#define XE_PORT_BUF_WIDTH_MASK		0x0000000eU
#define XE_DDI_BUFFER_US		10000U
#define XE_DDI_D2D_US			100U

/*
 * The display buffer: four slices of 1024 blocks (the total 4096), each
 * slice's control (power request and state, the minimum tracker state
 * service in bits 18:16), the memory bus control (join, the 1x4 hashing,
 * the joined pipe in bits 28:26, 7 for none), and the pipe's memory bus
 * credits for display 14 and later (I credit 2, back-to-back
 * transactions at most 16 with delay 1, regulated, A credit 12 joined or
 * 8 not, B credit 10).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_device.c (XE_LPDP_FEATURES:
 * dbuf.size 4096, four slices), skl_watermark_regs.h (_DBUF_CTL_S0 to
 * _DBUF_CTL_S3, DBUF_POWER_REQUEST, DBUF_POWER_STATE,
 * DBUF_MIN_TRACKER_STATE_SERVICE_MASK, MBUS_CTL, MBUS_JOIN,
 * MBUS_HASHING_MODE_MASK, MBUS_JOIN_PIPE_SELECT_MASK,
 * MBUS_JOIN_PIPE_SELECT_NONE, MBUS_DBOX_I_CREDIT(),
 * MBUS_DBOX_B2B_TRANSACTIONS_MAX(), MBUS_DBOX_B2B_TRANSACTIONS_DELAY(),
 * MBUS_DBOX_REGULATE_B2B_TRANSACTIONS_EN, MBUS_DBOX_A_CREDIT(),
 * MBUS_DBOX_B_CREDIT()) and skl_watermark.c (pipe_mbus_dbox_ctl(),
 * mbus_ctl_join_update(), intel_dbuf_mdclk_cdclk_ratio_update(): the
 * tracker's ratio doubled while joined, gen9_dbuf_slice_set(): 10 us).
 */
#define XE_DBUF_SLICE_BLOCKS		1024U
#define XE_DBUF_SLICE0			0x45008U
#define XE_DBUF_SLICE1			0x44fe8U
#define XE_DBUF_SLICE2			0x44300U
#define XE_DBUF_SLICE3			0x44304U
#define XE_DBUF_POWER_REQUEST		0x80000000U
#define XE_DBUF_POWER_STATE		0x40000000U
#define XE_DBUF_TRACKER_MASK		0x00070000U
#define XE_DBUF_TRACKER_SHIFT		16U
#define XE_DBUF_SLICE_US		10U
#define XE_MBUS_CONTROL			0x4438cU
#define XE_MBUS_JOIN			0x80000000U
#define XE_MBUS_HASH_1X4		0x40000000U
#define XE_MBUS_JOIN_PIPE_MASK		0x1c000000U
#define XE_MBUS_JOIN_PIPE_NONE		0x1c000000U
#define XE_MBUS_DBOX			((2U << 5) | (16U << 20) | (1U << 17) | 0x00010000U | (10U << 8))
#define XE_MBUS_DBOX_A_JOINED		12U
#define XE_MBUS_DBOX_A_SPLIT		8U

/* The universal planes of a pipe, numbered from 1 (the cursor is not one). */
#define XE_PIPE_UNIVERSAL_PLANES	5U

/* The fewest blocks pipe A's first plane keeps in its half. */
#define XE_DBUF_PLANE_MIN		32U

/*
 * The power demand's request words: the first with the voltage index
 * (bits 14:12), the pipes (bits 7:6), the display buffer slices (bits
 * 5:4) and the PHYs (bits 2:0); the second with the request enable, the
 * DDI clock in MHz (bits 18:8), the CD clock in MHz (bits 30:20) and the
 * PLLs (bits 2:0).  The request is done when the enable clears, within
 * 10 ms.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h
 * (XELPDP_INITIATE_PMDEMAND_REQUEST(), XELPDP_PMDEMAND_VOLTAGE_INDEX_MASK,
 * XELPDP_PMDEMAND_PIPES_MASK, XELPDP_PMDEMAND_DBUFS_MASK,
 * XELPDP_PMDEMAND_PHYS_MASK, XELPDP_PMDEMAND_REQ_ENABLE,
 * XELPDP_PMDEMAND_DDICLK_FREQ_MASK, XELPDP_PMDEMAND_CDCLK_FREQ_MASK,
 * XELPDP_PMDEMAND_PLLS_MASK) and intel_pmdemand.c
 * (intel_pmdemand_update_params(): each field the highest,
 * intel_pmdemand_poll(): 10 ms; intel_pmdemand_program_dbuf(): at most 3
 * slices counted).
 */
#define XE_PMDEMAND_WORD0		0x45230U
#define XE_PMDEMAND_WORD1		0x45234U
#define XE_PMDEMAND_VOLTAGE_SHIFT	12U
#define XE_PMDEMAND_VOLTAGE_MASK	0x00007000U
#define XE_PMDEMAND_PIPES_SHIFT		6U
#define XE_PMDEMAND_PIPES_MASK		0x000000c0U
#define XE_PMDEMAND_DBUFS_SHIFT		4U
#define XE_PMDEMAND_DBUFS_MASK		0x00000030U
#define XE_PMDEMAND_PHYS_MASK		0x00000007U
#define XE_PMDEMAND_ENABLE		0x80000000U
#define XE_PMDEMAND_DDICLK_SHIFT	8U
#define XE_PMDEMAND_DDICLK_MASK		0x0007ff00U
#define XE_PMDEMAND_CDCLK_MASK		0x7ff00000U
#define XE_PMDEMAND_PLLS_MASK		0x00000007U
#define XE_PMDEMAND_US			10000U

/*
 * The DDI clock above which the port needs voltage index 1.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (icl_ddi_min_voltage_level(),
 * intel_ddi_compute_min_voltage_level()).
 */
#define XE_DDI_VOLTAGE_KHZ		594000U

/*
 * The CD clock's registers: its PLL's ratio, lock and enable, the
 * reference the straps select, the divider in the control, and the
 * squash's window and waveform.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (CDCLK_CTL,
 * BXT_CDCLK_CD2X_DIV_SEL_MASK, CDCLK_SQUASH_CTL, CDCLK_SQUASH_ENABLE,
 * CDCLK_SQUASH_WINDOW_SIZE_MASK, CDCLK_SQUASH_WAVEFORM_MASK,
 * BXT_DE_PLL_ENABLE, BXT_DE_PLL_PLL_ENABLE, BXT_DE_PLL_LOCK,
 * ICL_CDCLK_PLL_RATIO_MASK, SKL_DSSM, ICL_DSSM_CDCLK_PLL_REFCLK_MASK).
 */
#define XE_CDCLK_CONTROL		0x46000U
#define XE_CDCLK_DIVIDER_MASK		0x00c00000U
#define XE_CDCLK_DIVIDER_SHIFT		22U
#define XE_CDCLK_SQUASH			0x46008U
#define XE_CDCLK_SQUASH_ON		0x80000000U
#define XE_CDCLK_SQUASH_WINDOW_MASK	0x0f000000U
#define XE_CDCLK_SQUASH_WINDOW_SHIFT	24U
#define XE_CDCLK_SQUASH_WAVE_MASK	0x0000ffffU
#define XE_CDCLK_PLL			0x46070U
#define XE_CDCLK_PLL_ON			0x80000000U
#define XE_CDCLK_PLL_LOCKED		0x40000000U
#define XE_CDCLK_PLL_RATIO_MASK		0x000000ffU
#define XE_DE_STRAPS			0x51004U
#define XE_DE_STRAPS_REFERENCE_MASK	0xe0000000U
#define XE_DE_STRAPS_REFERENCE_SHIFT	29U

/* How long a transcoder or a pipe's power may take, in microseconds. */
#define XE_PIPE_WELL_US			20U
#define XE_PIPE_STOP_US			100000U
#define XE_PIPE_RUN_MS			100U

static uint32_t xe_pipe_b(uint32_t offset);
static uint32_t xe_pipe_a_wm(unsigned word);
static uint32_t xe_pipe_transcoder(uint32_t offset, unsigned transcoder);
static int xe_pipe_dbuf_move_planes(struct xe_de *de, struct xe_dbuf_split *split, const uint32_t *plane_words);
static void xe_pipe_dbuf_slice(struct xe_de *de, uint32_t control, int on);
static int xe_pipe_wait_frame(struct xe_de *de, uint32_t frame_register);
static int xe_pipe_plane_wm_either(const struct xe_wm_pipe *pipe, int ipc, const struct gpu_display_timing *timing, uint32_t blocks, uint32_t *words);
static void xe_pipe_plane_wm_linear(const struct xe_wm_pipe *pipe, const struct gpu_display_timing *timing, uint32_t blocks, uint32_t *words);

/*
 * Turns pipe B's power well on or off.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_enable(), hsw_wait_for_power_well_enable(): 20 us).
 */
int
drv_xe_pipe_power(
	struct xe_de *de,
	int on)
{
	uint32_t request;
	uint32_t last;
	int error;

	/* The driver's request for the well of pipe B. */
	request = XE_DE_WELL_REQUEST(XE_DE_WELL_PIPE_A + XE_PIPE_EXTERNAL);
	if (!on) {
		(void)drv_xe_de_rmw(de, XE_DE_WELL_DRIVER, request, 0U);
		return 0;
	}
	(void)drv_xe_de_rmw(de, XE_DE_WELL_DRIVER, 0U, request);

	/* The well's state. */
	error = drv_xe_de_wait(de,
	    XE_DE_WELL_DRIVER,
	    XE_DE_WELL_STATE(XE_DE_WELL_PIPE_A + XE_PIPE_EXTERNAL),
	    XE_DE_WELL_STATE(XE_DE_WELL_PIPE_A + XE_PIPE_EXTERNAL),
	    XE_PIPE_WELL_US,
	    &last);
	if (error != 0) {
		kern_logf("xe: pipe: pipe B's power well did not come on (0x%08x)\n", (unsigned)last);
		(void)drv_xe_de_rmw(de, XE_DE_WELL_DRIVER, request, 0U);
		return ETIMEDOUT;
	}

	/* Succeeded: the well is on. */
	return 0;
}

/*
 * Splits the display buffer for a second pipe.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (intel_dbuf_pre_plane_update(), intel_dbuf_mbus_post_ddb_update(): the
 * planes first, then the bus, then a vertical blank;
 * skl_crtc_allocate_ddb(), mbus_ddb_offset()) and intel_display_power.c
 * (gen9_dbuf_slices_update()).
 */
int
drv_xe_pipe_dbuf_begin(
	struct xe_de *de,
	struct xe_dbuf_split *split,
	int pipe_a_lit,
	const uint32_t *plane_words)
{
	uint32_t mbus;
	uint32_t tracker;
	int error;

	/* Slices 2 and 3 for pipe B. */
	kern_memset(split, 0, sizeof(*split));
	xe_pipe_dbuf_slice(de, XE_DBUF_SLICE2, 1);
	xe_pipe_dbuf_slice(de, XE_DBUF_SLICE3, 1);

	/* A bus not joined is split already. */
	mbus = drv_xe_de_read(de, XE_MBUS_CONTROL);
	if ((mbus & XE_MBUS_JOIN) == 0U)
		return 0;
	split->joined = 1U;

	/* Pipe A's planes planned and moved into slices 0 and 1, when pipe A's power well is on. */
	if (pipe_a_lit) {
		error = xe_pipe_dbuf_move_planes(de, split, plane_words);
		if (error != 0)
			return error;
	}

	/* The bus split: pipe A's credits when it is lit, the trackers' ratio halved, the 2x2 hashing. */
	if (pipe_a_lit)
		drv_xe_de_write(de, XE_PIPE_DBOX, drv_xe_pipe_dbox_word(0U, 0U) | drv_xe_pipe_dbox_bw(drv_xe_de_traits(de), 0U, 0x1U));
	tracker = (drv_xe_de_read(de, XE_DBUF_SLICE0) & XE_DBUF_TRACKER_MASK) >> XE_DBUF_TRACKER_SHIFT;
	tracker = (tracker + 1U) / 2U;
	if (tracker != 0U)
		tracker--;
	(void)drv_xe_de_rmw(de, XE_DBUF_SLICE0, XE_DBUF_TRACKER_MASK, tracker << XE_DBUF_TRACKER_SHIFT);
	(void)drv_xe_de_rmw(de, XE_DBUF_SLICE1, XE_DBUF_TRACKER_MASK, tracker << XE_DBUF_TRACKER_SHIFT);
	(void)drv_xe_de_rmw(de, XE_DBUF_SLICE2, XE_DBUF_TRACKER_MASK, tracker << XE_DBUF_TRACKER_SHIFT);
	(void)drv_xe_de_rmw(de, XE_DBUF_SLICE3, XE_DBUF_TRACKER_MASK, tracker << XE_DBUF_TRACKER_SHIFT);
	(void)drv_xe_de_rmw(de, XE_MBUS_CONTROL, XE_MBUS_JOIN | XE_MBUS_HASH_1X4 | XE_MBUS_JOIN_PIPE_MASK, XE_MBUS_JOIN_PIPE_NONE);

	/* A vertical blank of pipe A's, after the split; a dark pipe A has none. */
	if (!pipe_a_lit) {
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: pipe: the memory bus split for a second pipe (pipe A is dark)\n");
		return 0;
	}
	(void)xe_pipe_wait_frame(de, XE_DE_FRAME_COUNT);

	/* Succeeded: pipe A in its half, pipe B's half powered. */
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: pipe: the memory bus split for a second pipe (pipe A's plane 0x%08x -> 0x%08x, cursor 0x%08x -> 0x%08x)\n",
			(unsigned)split->plane_before,
			(unsigned)split->plane_after,
			(unsigned)split->cursor_before,
			(unsigned)split->cursor_after);
	return 0;
}

/*
 * Lets slices 2 and 3 go.  The bus stays split: joining it again would
 * move pipe A's planes back, for no gain while the panel shows.
 */
void
drv_xe_pipe_dbuf_end(
	struct xe_de *de,
	const struct xe_dbuf_split *split)
{
	UNUSED_PARAMETER(split);

	/* Pipe B's half off. */
	xe_pipe_dbuf_slice(de, XE_DBUF_SLICE2, 0);
	xe_pipe_dbuf_slice(de, XE_DBUF_SLICE3, 0);
}

/*
 * Raises the power demand.
 *
 * Waits first for the PUnit to answer a power demand already in flight (the
 * CD clock's change leaves none unanswered); when it does not, nothing is
 * asked and ETIMEDOUT is returned with *saved the words as they are.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pmdemand.c
 * (intel_pmdemand_check_prev_transaction(),
 * intel_pmdemand_program_params(), intel_pmdemand_poll()).
 */
int
drv_xe_pipe_pmdemand_raise(
	struct xe_de *de,
	const struct xe_pmdemand *demand,
	uint32_t *saved)
{
	uint32_t word0;
	uint32_t word1;
	uint32_t last;
	int error;

	/* Waits for the PUnit to answer a demand still in flight, before the words are read. */
	error = drv_xe_cdclk_demand_idle(de);
	if (error != 0) {
		/* The words as they are, kept, so the restore writes the same ones back. */
		saved[0] = drv_xe_de_read(de, XE_PMDEMAND_WORD0);
		saved[1] = drv_xe_de_read(de, XE_PMDEMAND_WORD1) & ~XE_PMDEMAND_ENABLE;
		kern_logf("xe: pipe: a power demand is still in flight; nothing is asked\n");
		return ETIMEDOUT;
	}

	/* The words as they are, kept. */
	saved[0] = drv_xe_de_read(de, XE_PMDEMAND_WORD0);
	saved[1] = drv_xe_de_read(de, XE_PMDEMAND_WORD1) & ~XE_PMDEMAND_ENABLE;

	/* Each field raised; nothing to ask when none rose. */
	word0 = saved[0];
	word1 = saved[1];
	drv_xe_pipe_pmdemand_words(demand, &word0, &word1);
	if (word0 == saved[0] && word1 == saved[1])
		return 0;

	/* The request, and the PUnit's answer. */
	drv_xe_de_write(de, XE_PMDEMAND_WORD0, word0);
	drv_xe_de_write(de, XE_PMDEMAND_WORD1, word1 | XE_PMDEMAND_ENABLE);
	error = drv_xe_de_wait(de, XE_PMDEMAND_WORD1, XE_PMDEMAND_ENABLE, 0U, XE_PMDEMAND_US, &last);
	if (error != 0) {
		kern_logf("xe: pipe: the PUnit did not answer the power demand (0x%08x 0x%08x)\n", (unsigned)word0, (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the PUnit grants it. */
	return 0;
}

/*
 * Puts the power demand back.
 */
void
drv_xe_pipe_pmdemand_restore(
	struct xe_de *de,
	const uint32_t *saved)
{
	uint32_t last;
	int error;

	/* Leaves the demand raised when the PUnit still has one in flight: writing now would race it. */
	error = drv_xe_cdclk_demand_idle(de);
	if (error != 0) {
		kern_logf("xe: pipe: a power demand is still in flight; the power demand is left raised\n");
		return;
	}

	/* The words as they were, asked again. */
	drv_xe_de_write(de, XE_PMDEMAND_WORD0, saved[0]);
	drv_xe_de_write(de, XE_PMDEMAND_WORD1, saved[1] | XE_PMDEMAND_ENABLE);
	error = drv_xe_de_wait(de, XE_PMDEMAND_WORD1, XE_PMDEMAND_ENABLE, 0U, XE_PMDEMAND_US, &last);
	if (error != 0)
		kern_logf("xe: pipe: the PUnit did not answer the restored power demand (0x%08x)\n", (unsigned)last);
}

/*
 * Selects the port's clock for transcoder B.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c
 * (intel_ddi_enable_transcoder_clock(),
 * intel_ddi_disable_transcoder_clock()).
 */
void
drv_xe_pipe_clock(
	struct xe_de *de,
	unsigned ddi,
	int on)
{
	/* Transcoder B's selection. */
	drv_xe_pipe_transcoder_clock(de, XE_PIPE_EXTERNAL, ddi, on);
}

/*
 * Configures transcoder and pipe B.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c
 * (hsw_configure_cpu_transcoder(), intel_set_transcoder_timings(),
 * intel_set_pipe_src_size(), bdw_set_pipe_misc(),
 * intel_cpu_transcoder_set_m1_n1()) and intel_ddi.c
 * (intel_ddi_set_dp_msa()).
 */
void
drv_xe_pipe_configure(
	struct xe_de *de,
	const struct gpu_display_timing *timing,
	const struct xe_dp_m_n *m_n)
{
	uint32_t words[7];
	unsigned index;

	/* The M/N and the MSA of a DisplayPort stream. */
	if (m_n != NULL) {
		drv_xe_de_write(de, xe_pipe_b(XE_TRANS_DATA_M), ((m_n->tu - 1U) << XE_TRANS_TU_SHIFT) | m_n->data_m);
		drv_xe_de_write(de, xe_pipe_b(XE_TRANS_DATA_N), m_n->data_n);
		drv_xe_de_write(de, xe_pipe_b(XE_TRANS_LINK_M), m_n->link_m);
		drv_xe_de_write(de, xe_pipe_b(XE_TRANS_LINK_N), m_n->link_n);
		drv_xe_de_write(de, xe_pipe_b(XE_TRANS_MSA), XE_MSA_SYNC_CLOCK | XE_MSA_8_BPC);
	}

	/* The timings: no context latency, no sync shift, then each word; the pipe's source. */
	drv_xe_pipe_timing_words(timing, words);
	drv_xe_de_write(de, xe_pipe_b(XE_TRANS_CONTEXT_LATENCY), 0U);
	drv_xe_de_write(de, xe_pipe_b(XE_TRANS_VSYNCSHIFT), 0U);
	for (index = 0U; index < 6U; index++)
		drv_xe_de_write(de, xe_pipe_b(XE_TRANS_HTOTAL + index * 4U), words[index]);
	drv_xe_de_write(de, xe_pipe_b(XE_PIPE_SOURCE), words[6]);

	/* One pixel a clock, 8 bits a colour without dithering, the second DDI word clear, the transcoder off. */
	drv_xe_de_write(de, xe_pipe_b(XE_TRANS_MULT), 0U);
	drv_xe_de_write(de, xe_pipe_b(XE_PIPE_MISC), 0U);
	drv_xe_de_write(de, xe_pipe_b(XE_TRANS_DDI2), 0U);
	drv_xe_de_write(de, xe_pipe_b(XE_TRANS_CONFIG), 0U);
}

/*
 * Enables the DDI function and the transcoder.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (intel_ddi_enable(),
 * intel_ddi_enable_transcoder_func()) and intel_display.c
 * (intel_enable_transcoder()).
 */
int
drv_xe_pipe_enable(
	struct xe_de *de,
	uint32_t ddi_function)
{
	int error;

	/*
	 * The DDI function, the transcoder's chicken register, then the
	 * transcoder.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/
	 * intel_display.c lines 459 to 467 (intel_enable_transcoder()).
	 */
	drv_xe_de_write(de, xe_pipe_b(XE_TRANS_DDI), ddi_function);
	drv_xe_pipe_transcoder_chicken(de, XE_PIPE_EXTERNAL);
	drv_xe_de_write(de, xe_pipe_b(XE_TRANS_CONFIG), XE_TRANS_ON);

	/* The pipe runs once its frame counter moves. */
	error = xe_pipe_wait_frame(de, xe_pipe_b(XE_DE_FRAME_COUNT));
	if (error != 0) {
		kern_logf("xe: pipe: pipe B does not run (transcoder 0x%08x)\n", (unsigned)drv_xe_de_read(de, xe_pipe_b(XE_TRANS_CONFIG)));
		return ETIMEDOUT;
	}

	/* Succeeded: the pipe runs. */
	return 0;
}

/*
 * Points transcoder B's DDI function at its port and mode without
 * enabling it, so the transcoder's DisplayPort transport reaches the
 * port while the link trains.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c
 * (intel_ddi_config_transcoder_func(): the word without its enable bit,
 * before mtl_ddi_pre_enable_dp() trains the link).
 */
void
drv_xe_pipe_ddi_select(
	struct xe_de *de,
	uint32_t ddi_function)
{
	/* Transcoder B's word, its enable bit clear. */
	drv_xe_pipe_transcoder_ddi_select(de, XE_PIPE_EXTERNAL, ddi_function);
}

/*
 * Disables the transcoder and its DDI function.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_disable_transcoder():
 * the state waited for) and intel_ddi.c
 * (intel_ddi_disable_transcoder_func()).
 */
void
drv_xe_pipe_disable(
	struct xe_de *de)
{
	/* Transcoder B off and its DDI function cleared. */
	drv_xe_pipe_transcoder_disable(de, XE_PIPE_EXTERNAL);
}

/*
 * Sets the DisplayPort pattern.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (mtl_ddi_prepare_link_retrain():
 * the transport enabled with pattern 1, intel_ddi_set_link_train()).
 */
void
drv_xe_pipe_dp_pattern(
	struct xe_de *de,
	unsigned pattern,
	unsigned enhanced_framing)
{
	/* Transcoder B's transport. */
	drv_xe_pipe_transcoder_dp_pattern(de, XE_PIPE_EXTERNAL, pattern, enhanced_framing);
}

/*
 * Enables the port's DDI buffer.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (mtl_ddi_enable_d2d(),
 * mtl_port_buf_ctl_program(), intel_ddi_buf_enable(),
 * intel_ddi_init_dp_buf_reg(), intel_ddi_enable_hdmi()).
 */
int
drv_xe_pipe_buffer_on(
	struct xe_de *de,
	unsigned ddi,
	unsigned lanes,
	unsigned reversal)
{
	uint32_t port_buffer;
	uint32_t ddi_buffer;
	uint32_t width;

	/* The lanes: one 0, two 1, three 4, four 3. */
	width = lanes - 1U;
	if (lanes == 3U)
		width = 4U;

	/* The words of the PHY's buffer control and of the DDI buffer: the lanes and the reversal. */
	port_buffer = width << 1;
	ddi_buffer = width << 1;
	if (reversal) {
		port_buffer |= XE_PORT_BUF_REVERSAL;
		ddi_buffer |= XE_DDI_REVERSAL;
	}

	/* Succeeded or timed out: the buffer on. */
	return drv_xe_pipe_ddi_buffer_on(de, ddi, port_buffer, ddi_buffer);
}

/*
 * Disables the port's DDI buffer.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (intel_ddi_buf_disable(),
 * mtl_ddi_disable_d2d()).
 */
void
drv_xe_pipe_buffer_off(
	struct xe_de *de,
	unsigned ddi)
{
	/* The buffer, the link and transcoder B's transport off. */
	drv_xe_pipe_transcoder_buffer_off(de, XE_PIPE_EXTERNAL, ddi);
}

/*
 * Works out the watermark words of pipe B's first plane for frames of
 * either layout (linear rows or Tile4) at the mode's active size: each
 * level, the transition, the SAGV level and its transition, from
 * drv_xe_planes_wm() for a 4-byte surface in XE_PLANES_EITHER (field by
 * field the larger of both layouts'), each turned off where its smallest
 * part is more than the blocks of the plane's part.  The words are in the
 * order of the levels 0 to XE_WM_LEVELS - 1, the transition, the SAGV level
 * and its transition.  Returns 0 with the words, or ENOSPC when level 0 is
 * not held, or the SAGV level is not while the pipe has a SAGV block time,
 * or EINVAL for a mode the arithmetic refuses (the words are then left).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_compute_plane_wm(),
 * skl_check_wm_level()).
 */
static int
xe_pipe_plane_wm_either(
	const struct xe_wm_pipe *pipe,
	int ipc,
	const struct gpu_display_timing *timing,
	uint32_t blocks,
	uint32_t *words)
{
	struct xe_planes_pipe plan;
	struct xe_planes_surface surface;
	struct xe_planes_wm wm;
	const struct xe_wm_level *level[XE_WM_LEVELS + 3U];
	uint32_t made[XE_WM_LEVELS + 3U];
	unsigned index;
	int error;

	/* The pipe's facts: the watermark inputs and the mode's active size. */
	kern_memset(&plan, 0, sizeof(plan));
	plan.wm = *pipe;
	plan.width = timing->h_active;
	plan.height = timing->v_active;
	plan.ddb_end = blocks;
	plan.ipc = ipc;

	/* The desktop on the first plane, 4 bytes a pixel, in either layout. */
	kern_memset(&surface, 0, sizeof(surface));
	surface.role = XE_PLANES_DESKTOP;
	surface.plane = 1U;
	surface.src_width = timing->h_active;
	surface.src_height = timing->v_active;
	surface.dst_width = timing->h_active;
	surface.dst_height = timing->v_active;
	surface.cpp = 4U;
	surface.layout = XE_PLANES_EITHER;
	error = drv_xe_planes_wm(&plan, &surface, &wm);
	if (error != 0)
		return error;

	/* The levels, then the transition, the SAGV level and its transition. */
	for (index = 0U; index < XE_WM_LEVELS; index++)
		level[index] = &wm.level[index];
	level[XE_WM_LEVELS] = &wm.trans;
	level[XE_WM_LEVELS + 1U] = &wm.sagv;
	level[XE_WM_LEVELS + 2U] = &wm.sagv_trans;

	/* Each word, off where the plane's part cannot hold the level. */
	for (index = 0U; index < XE_WM_LEVELS + 3U; index++) {
		made[index] = 0U;
		if (level[index]->enable != 0U && level[index]->min_ddb <= blocks)
			made[index] = drv_xe_wm_word(level[index]);
	}

	/* A part that holds no level 0, or no SAGV level where the pipe has one, cannot serve the plane. */
	if (made[0] == 0U)
		return ENOSPC;
	if (pipe->sagv_block_us != 0U && made[XE_WM_LEVELS + 1U] == 0U)
		return ENOSPC;

	/* Succeeded: the words. */
	for (index = 0U; index < XE_WM_LEVELS + 3U; index++)
		words[index] = made[index];
	return 0;
}

/*
 * Works out the watermark words of pipe B's first plane for linear rows
 * alone, in the order of xe_pipe_plane_wm_either(): each level, the
 * transition and the SAGV levels off where the blocks of the plane's part
 * cannot hold them.
 */
static void
xe_pipe_plane_wm_linear(
	const struct xe_wm_pipe *pipe,
	const struct gpu_display_timing *timing,
	uint32_t blocks,
	uint32_t *words)
{
	struct xe_wm_level level[XE_WM_LEVELS];
	struct xe_wm_level other;
	unsigned index;

	/* Each level, off without a latency. */
	for (index = 0U; index < XE_WM_LEVELS; index++) {
		kern_memset(&level[index], 0, sizeof(level[index]));
		if (pipe->latency_us[index] != 0U)
			drv_xe_wm_level(pipe, timing->h_active, pipe->latency_us[index], index != 0U ? &level[index - 1U] : NULL, &level[index]);
		words[index] = drv_xe_wm_fit_word(drv_xe_wm_word(&level[index]), blocks);
	}

	/* The transition from level 0. */
	drv_xe_wm_transition(&level[0], &other);
	words[XE_WM_LEVELS] = drv_xe_wm_fit_word(drv_xe_wm_word(&other), blocks);

	/* The SAGV level, and its transition. */
	kern_memset(&other, 0, sizeof(other));
	if (pipe->sagv_block_us != 0U)
		drv_xe_wm_level(pipe, timing->h_active, pipe->sagv_block_us + pipe->latency_us[0], &level[0], &other);
	words[XE_WM_LEVELS + 1U] = drv_xe_wm_fit_word(drv_xe_wm_word(&other), blocks);
	drv_xe_wm_transition(&other, &other);
	words[XE_WM_LEVELS + 2U] = drv_xe_wm_fit_word(drv_xe_wm_word(&other), blocks);
}

/*
 * Points pipe B's first plane at a frame: its part of the display buffer
 * (all of slices 2 and 3), its watermarks for the mode, its layout, and
 * its surface last (which arms it).  The watermarks are for either layout
 * of a frame (linear rows or Tile4) when they fit the part; else for linear
 * rows alone, and the plane must not be flipped to a Tile4 frame.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_noarm(), icl_plane_update_arm()), skl_watermark.c
 * (skl_write_plane_wm(), skl_ddb_entry_write()).
 */
int
drv_xe_pipe_plane(
	struct xe_de *de,
	const struct gpu_display_timing *timing,
	uint32_t ggtt_address,
	uint32_t stride_bytes,
	int rgbx)
{
	struct xe_wm_pipe pipe;
	uint32_t words[XE_WM_LEVELS + 3U];
	uint32_t blocks;
	uint32_t control;
	unsigned index;
	int ipc;
	int either;

	/* What the watermarks are computed from. */
	kern_memset(&pipe, 0, sizeof(pipe));
	drv_xe_wm_latency(drv_xe_de_read(de, XE_DE_LATENCY_LP0_LP1),
			  drv_xe_de_read(de, XE_DE_LATENCY_LP2_LP3),
			  drv_xe_de_read(de, XE_DE_LATENCY_LP4_LP5),
			  pipe.latency_us);
	pipe.sagv_block_us = drv_xe_de_read(de, XE_DE_LATENCY_SAGV) & XE_DE_LATENCY_MASK;
	pipe.pixel_rate_khz = timing->pixel_khz;
	pipe.htotal = timing->h_active + timing->h_front + timing->h_sync + timing->h_back;

	/* Whether isochronous priority control is on, which decides whether the transition levels are computed. */
	ipc = (drv_xe_de_read(de, XE_DE_ARB_CONTROL2) & XE_DE_IPC_ENABLE) != 0U;

	/* The part: both slices of pipe B's half, counted from slice 2. */
	blocks = 2U * XE_DBUF_SLICE_BLOCKS;
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_BUFFER), (blocks - 1U) << XE_DE_BUFFER_END_SHIFT);

	/* The words for either layout when they fit the part; else those for linear rows. */
	either = 1;
	if (xe_pipe_plane_wm_either(&pipe, ipc, timing, blocks, words) != 0) {
		either = 0;
		xe_pipe_plane_wm_linear(&pipe, timing, blocks, words);
	}

	/* Each level, the transition and the SAGV levels. */
	for (index = 0U; index < XE_WM_LEVELS; index++)
		drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_WM + index * 4U), words[index]);
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_WM_TRANS), words[XE_WM_LEVELS]);
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_WM_SAGV), words[XE_WM_LEVELS + 1U]);
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_WM_SAGV_TRANS), words[XE_WM_LEVELS + 2U]);

	/* The memory bus credits of a split bus (pipe A is lit by the firmware). */
	drv_xe_de_write(de, xe_pipe_b(XE_PIPE_DBOX), XE_MBUS_DBOX | XE_MBUS_DBOX_A_SPLIT | drv_xe_pipe_dbox_bw(drv_xe_de_traits(de), XE_PIPE_EXTERNAL, 0x3U));

	/*
	 * The planes' page-table setting, on a display that keeps it: every
	 * universal plane of the pipe, not only the one used.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/
	 * intel_dpt.c lines 12 to 27 (intel_dpt_configure()).
	 */
	if ((drv_xe_de_traits(de) & XE_DISPLAY_DPT_CHICKEN) != 0U) {
		for (index = 1U; index <= XE_PIPE_UNIVERSAL_PLANES; index++)
			(void)drv_xe_de_rmw(de, XE_DE_PLANE_CHICKEN + XE_DE_PLANE_AT(XE_PIPE_EXTERNAL, index), XE_DE_PLANE_CHICKEN_NO_DPT, 0U);
	}

	/* The layout: stride in 64-byte units, at the top-left, the mode's size, no plane gamma. */
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_STRIDE), stride_bytes / XE_DE_PLANE_LINEAR_UNIT);
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_POSITION), 0U);
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_SIZE), ((timing->v_active - 1U) << 16) | (timing->h_active - 1U));
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_OFFSET), 0U);
	drv_xe_de_write(de, xe_pipe_b(XE_PLANE_COLOR), XE_PLANE_GAMMA_OFF);

	/* Enabled, linear 32-bit XRGB in the frame's order, then the surface. */
	control = XE_DE_PLANE_ENABLE | XE_DE_PLANE_FORMAT_XRGB | XE_DE_PLANE_TILING_LINEAR;
	if (rgbx)
		control |= XE_DE_PLANE_RGB_ORDER;
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_CONTROL), control);
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_SURFACE), ggtt_address & XE_DE_PLANE_SURFACE_MASK);

	/* Succeeded: whether the watermarks are for either layout. */
	return either;
}

/* Flips pipe B's first plane: the order, then the surface (which arms it). */
void
drv_xe_pipe_flip(
	struct xe_de *de,
	uint32_t ggtt_address,
	int rgbx)
{
	/* The frame's order, then its surface. */
	if (rgbx) {
		(void)drv_xe_de_rmw(de, xe_pipe_b(XE_DE_PLANE_CONTROL), 0U, XE_DE_PLANE_RGB_ORDER);
	} else {
		(void)drv_xe_de_rmw(de, xe_pipe_b(XE_DE_PLANE_CONTROL), XE_DE_PLANE_RGB_ORDER, 0U);
	}
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_SURFACE), ggtt_address & XE_DE_PLANE_SURFACE_MASK);
}

/*
 * Flips pipe B's first plane to a frame of its own layout: the stride
 * field (64-byte units for linear rows, tiles for Tile4) and the control
 * (the frame's byte order and tiling), then the surface, which arms them
 * for the next vertical blank.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_noarm(), icl_plane_update_arm(): PLANE_SURF written
 * last).
 */
void
drv_xe_pipe_flip_surface(
	struct xe_de *de,
	uint32_t ggtt_address,
	uint32_t stride_field,
	int rgbx,
	int tile4)
{
	uint32_t clear;
	uint32_t set;

	/* The frame's tiling and order. */
	clear = XE_DE_PLANE_RGB_ORDER | XE_DE_PLANE_TILING_MASK;
	set = XE_DE_PLANE_TILING_LINEAR;
	if (tile4)
		set = XE_DE_PLANE_TILING_4;
	if (rgbx)
		set |= XE_DE_PLANE_RGB_ORDER;

	/* The stride and the control, then the surface that arms them. */
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_STRIDE), stride_field);
	(void)drv_xe_de_rmw(de, xe_pipe_b(XE_DE_PLANE_CONTROL), clear, set);
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_SURFACE), ggtt_address & XE_DE_PLANE_SURFACE_MASK);
}

/* Reports the surface pipe B's first plane scans out now. */
uint32_t
drv_xe_pipe_live(
	struct xe_de *de)
{
	/* Succeeded: the live surface. */
	return drv_xe_de_read(de, xe_pipe_b(XE_DE_PLANE_LIVE)) & XE_DE_PLANE_SURFACE_MASK;
}

/* Reports pipe B's frame counter. */
uint32_t
drv_xe_pipe_frame(
	struct xe_de *de)
{
	/* Succeeded: the counter. */
	return drv_xe_de_read(de, xe_pipe_b(XE_DE_FRAME_COUNT));
}

/* Disables pipe B's first plane, armed by its surface. */
void
drv_xe_pipe_plane_off(
	struct xe_de *de)
{
	/* Off, armed. */
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_CONTROL), 0U);
	drv_xe_de_write(de, xe_pipe_b(XE_DE_PLANE_SURFACE), 0U);
}

/*
 * Reports the present CD clock: the registers' words, worked out.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c (bxt_get_cdclk()).
 */
uint32_t
drv_xe_pipe_cdclk_khz(
	struct xe_de *de)
{
	uint32_t straps;
	uint32_t pll;
	uint32_t control;
	uint32_t squash;

	/* The four registers. */
	straps = drv_xe_de_read(de, XE_DE_STRAPS);
	pll = drv_xe_de_read(de, XE_CDCLK_PLL);
	control = drv_xe_de_read(de, XE_CDCLK_CONTROL);
	squash = drv_xe_de_read(de, XE_CDCLK_SQUASH);

	/* Succeeded: the clock. */
	return drv_xe_pipe_cdclk_from(straps, pll, control, squash);
}

/*
 * Works out the CD clock in kHz: the PLL's frequency (the ratio times
 * the reference) over the divider, thinned by the squash's waveform when
 * on, or half the reference when the PLL is not locked.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c (bxt_get_cdclk(),
 * bxt_de_pll_readout(), icl_readout_refclk()).
 */
uint32_t
drv_xe_pipe_cdclk_from(
	uint32_t straps,
	uint32_t pll,
	uint32_t control,
	uint32_t squash)
{
	static const uint32_t dividers[4] = { 2U, 3U, 4U, 8U };
	uint32_t reference;
	uint32_t vco;
	uint32_t divider;
	uint32_t size;
	uint32_t wave;

	/* The reference: 19.2 or 38.4 MHz, or else 24 MHz. */
	switch ((straps & XE_DE_STRAPS_REFERENCE_MASK) >> XE_DE_STRAPS_REFERENCE_SHIFT) {
	case 1U:
		reference = 19200U;
		break;
	case 2U:
		reference = 38400U;
		break;
	default:
		reference = 24000U;
		break;
	}

	/* The PLL off or not locked: the bypass, half the reference. */
	if ((pll & (XE_CDCLK_PLL_ON | XE_CDCLK_PLL_LOCKED)) != (XE_CDCLK_PLL_ON | XE_CDCLK_PLL_LOCKED))
		return reference / 2U;

	/* The PLL's frequency and the divider. */
	vco = (pll & XE_CDCLK_PLL_RATIO_MASK) * reference;
	divider = dividers[(control & XE_CDCLK_DIVIDER_MASK) >> XE_CDCLK_DIVIDER_SHIFT];

	/* No squash: the division, rounded. */
	if ((squash & XE_CDCLK_SQUASH_ON) == 0U)
		return (vco + divider / 2U) / divider;

	/* The squash: the waveform's set bits of the window, rounded. */
	size = ((squash & XE_CDCLK_SQUASH_WINDOW_MASK) >> XE_CDCLK_SQUASH_WINDOW_SHIFT) + 1U;
	wave = (squash & XE_CDCLK_SQUASH_WAVE_MASK) >> (16U - size);

	/* Succeeded: the clock. */
	return ((uint32_t)__builtin_popcount(wave) * vco + size * divider / 2U) / (size * divider);
}

/*
 * Works out the timing words: the blank of display 13 and later starts at
 * the first line after the active ones (the start field 0), as the set
 * context latency is 0.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c
 * (intel_set_transcoder_timings(), intel_set_pipe_src_size()).
 */
void
drv_xe_pipe_timing_words(
	const struct gpu_display_timing *timing,
	uint32_t *words)
{
	uint32_t h_total;
	uint32_t v_total;

	/* The totals. */
	h_total = timing->h_active + timing->h_front + timing->h_sync + timing->h_back;
	v_total = timing->v_active + timing->v_front + timing->v_sync + timing->v_back;

	/* Horizontal: total, blank (from the active end to the total), sync. */
	words[0] = ((h_total - 1U) << 16) | (timing->h_active - 1U);
	words[1] = ((h_total - 1U) << 16) | (timing->h_active - 1U);
	words[2] = ((timing->h_active + timing->h_front + timing->h_sync - 1U) << 16) | (timing->h_active + timing->h_front - 1U);

	/* Vertical: total, blank (start 1 less one), sync. */
	words[3] = ((v_total - 1U) << 16) | (timing->v_active - 1U);
	words[4] = (v_total - 1U) << 16;
	words[5] = ((timing->v_active + timing->v_front + timing->v_sync - 1U) << 16) | (timing->v_active + timing->v_front - 1U);

	/* The pipe's source size. */
	words[6] = ((timing->h_active - 1U) << 16) | (timing->v_active - 1U);
}

/* Works out the DDI function word. */
uint32_t
drv_xe_pipe_ddi_function(
	unsigned ddi,
	unsigned signal,
	unsigned lanes,
	unsigned timing_flags,
	int scrambling)
{
	uint32_t word;

	/* Enabled, the port, the mode, 8 bits a colour. */
	word = XE_DDI_FUNCTION_ON | ((ddi + 1U) << XE_DDI_PORT_SHIFT) | (signal << XE_DDI_MODE_SHIFT);

	/* The sync polarities. */
	if ((timing_flags & GPU_DISPLAY_TIMING_V_POSITIVE) != 0U)
		word |= XE_DDI_V_POSITIVE;
	if ((timing_flags & GPU_DISPLAY_TIMING_H_POSITIVE) != 0U)
		word |= XE_DDI_H_POSITIVE;

	/* HDMI's scrambling and high TMDS rate together. */
	if (signal == XE_PIPE_HDMI && scrambling)
		word |= XE_DDI_SCRAMBLING | XE_DDI_HIGH_TMDS;

	/* Succeeded: the lanes less one. */
	return word | (((lanes - 1U) << XE_DDI_WIDTH_SHIFT) & XE_DDI_BUFFER_WIDTH_MASK);
}

/*
 * Plans pipe A's planes in their half: the cursor's part, its size kept,
 * at the half's end; the first plane from its start to the cursor's.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_crtc_allocate_ddb(),
 * skl_crtc_allocate_plane_ddb(): the cursor's part at the end of the
 * pipe's).
 */
int
drv_xe_pipe_split_plan(
	struct xe_dbuf_split *split,
	uint32_t half_blocks)
{
	uint32_t plane_start;
	uint32_t cursor_start;
	uint32_t cursor_end;
	uint32_t cursor_blocks;

	/* The cursor's part as it is (none when its end is not past its start). */
	cursor_start = split->cursor_before & XE_DE_BUFFER_START_MASK;
	cursor_end = ((split->cursor_before & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT) + 1U;
	cursor_blocks = 0U;
	if (split->cursor_before != 0U && cursor_end > cursor_start)
		cursor_blocks = cursor_end - cursor_start;

	/* The first plane up to the cursor's part at the half's end. */
	plane_start = split->plane_before & XE_DE_BUFFER_START_MASK;
	if (half_blocks < cursor_blocks + plane_start + XE_DBUF_PLANE_MIN)
		return ENOSPC;
	split->plane_after = plane_start | ((half_blocks - cursor_blocks - 1U) << XE_DE_BUFFER_END_SHIFT);
	split->cursor_after = 0U;
	if (cursor_blocks != 0U)
		split->cursor_after = (half_blocks - cursor_blocks) | ((half_blocks - 1U) << XE_DE_BUFFER_END_SHIFT);

	/* Succeeded: both parts within the half. */
	return 0;
}

/* Raises each field of the request words to at least the demand's. */
void
drv_xe_pipe_pmdemand_words(
	const struct xe_pmdemand *demand,
	uint32_t *word0,
	uint32_t *word1)
{
	unsigned value;

	/* The voltage index. */
	value = (*word0 & XE_PMDEMAND_VOLTAGE_MASK) >> XE_PMDEMAND_VOLTAGE_SHIFT;
	if (demand->voltage > value)
		*word0 = (*word0 & ~XE_PMDEMAND_VOLTAGE_MASK) | ((demand->voltage << XE_PMDEMAND_VOLTAGE_SHIFT) & XE_PMDEMAND_VOLTAGE_MASK);

	/* The pipes. */
	value = (*word0 & XE_PMDEMAND_PIPES_MASK) >> XE_PMDEMAND_PIPES_SHIFT;
	if (demand->pipes > value)
		*word0 = (*word0 & ~XE_PMDEMAND_PIPES_MASK) | ((demand->pipes << XE_PMDEMAND_PIPES_SHIFT) & XE_PMDEMAND_PIPES_MASK);

	/* The display buffer slices, at most three counted. */
	value = (*word0 & XE_PMDEMAND_DBUFS_MASK) >> XE_PMDEMAND_DBUFS_SHIFT;
	if (demand->dbufs > value) {
		value = demand->dbufs;
		if (value > 3U)
			value = 3U;
		*word0 = (*word0 & ~XE_PMDEMAND_DBUFS_MASK) | (value << XE_PMDEMAND_DBUFS_SHIFT);
	}

	/* The PHYs. */
	value = *word0 & XE_PMDEMAND_PHYS_MASK;
	if (demand->phys > value)
		*word0 = (*word0 & ~XE_PMDEMAND_PHYS_MASK) | (demand->phys & XE_PMDEMAND_PHYS_MASK);

	/* The DDI clock. */
	value = (*word1 & XE_PMDEMAND_DDICLK_MASK) >> XE_PMDEMAND_DDICLK_SHIFT;
	if (demand->ddiclk_mhz > value)
		*word1 = (*word1 & ~XE_PMDEMAND_DDICLK_MASK) | ((demand->ddiclk_mhz << XE_PMDEMAND_DDICLK_SHIFT) & XE_PMDEMAND_DDICLK_MASK);

	/* The PLLs. */
	value = *word1 & XE_PMDEMAND_PLLS_MASK;
	if (demand->plls > value)
		*word1 = (*word1 & ~XE_PMDEMAND_PLLS_MASK) | (demand->plls & XE_PMDEMAND_PLLS_MASK);
}

/* Reports the voltage index a DDI clock needs. */
unsigned
drv_xe_pipe_ddi_voltage(
	uint32_t port_clock_khz)
{
	/* Above 594 MHz. */
	if (port_clock_khz > XE_DDI_VOLTAGE_KHZ)
		return 1U;

	/* At or below. */
	return 0U;
}

/* Reports a register of pipe or transcoder B from pipe A's. */
static uint32_t
xe_pipe_b(
	uint32_t offset)
{
	/* Succeeded: 4 KiB further. */
	return offset + XE_PIPE_EXTERNAL * XE_PIPE_STRIDE;
}

/*
 * Reports the register of pipe A's first plane's watermark word in the
 * order of drv_xe_pipe_dbuf_begin()'s words: the levels, the transition,
 * the SAGV level and its transition.
 */
static uint32_t
xe_pipe_a_wm(
	unsigned word)
{
	/* The transition and the SAGV levels have registers of their own. */
	if (word == XE_WM_LEVELS)
		return XE_DE_PLANE_WM_TRANS;
	if (word == XE_WM_LEVELS + 1U)
		return XE_DE_PLANE_WM_SAGV;
	if (word == XE_WM_LEVELS + 2U)
		return XE_DE_PLANE_WM_SAGV_TRANS;

	/* Succeeded: a level's, a word each. */
	return XE_DE_PLANE_WM + word * 4U;
}

/* Reports a register of a transcoder or its pipe from pipe A's. */
static uint32_t
xe_pipe_transcoder(
	uint32_t offset,
	unsigned transcoder)
{
	/* Succeeded: 4 KiB further for each. */
	return offset + transcoder * XE_PIPE_STRIDE;
}

/*
 * Powers a display buffer slice on or off and waits for its state.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (gen9_dbuf_slice_set()).
 */
static void
xe_pipe_dbuf_slice(
	struct xe_de *de,
	uint32_t control,
	int on)
{
	uint32_t last;
	int error;

	/* The request, and its state. */
	if (on) {
		(void)drv_xe_de_rmw(de, control, 0U, XE_DBUF_POWER_REQUEST);
	} else {
		(void)drv_xe_de_rmw(de, control, XE_DBUF_POWER_REQUEST, 0U);
	}
	error = drv_xe_de_wait(de, control, XE_DBUF_POWER_STATE, on ? XE_DBUF_POWER_STATE : 0U, XE_DBUF_SLICE_US, &last);
	if (error != 0)
		kern_logf("xe: pipe: display buffer slice at 0x%05x did not turn %s (0x%08x)\n", (unsigned)control, on ? "on" : "off", (unsigned)last);
}

/* Waits for a frame counter to move.  Returns 0, or ETIMEDOUT after XE_PIPE_RUN_MS. */
static int
xe_pipe_wait_frame(
	struct xe_de *de,
	uint32_t frame_register)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t first;
	uint32_t count;

	/* The counter now, and polls a millisecond apart until it moves. */
	first = drv_xe_de_read(de, frame_register);
	deadline = clock_ticks() + kern_ms_to_ticks(XE_PIPE_RUN_MS);
	for (;;) {
		/* Moved: a frame went by. */
		count = drv_xe_de_read(de, frame_register);
		if (count != first)
			return 0;

		/* The time ran out. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(1U));
	}
}

/*
 * Moves pipe A's planes into slices 0 and 1 of a joined bus: the ranges
 * planned, the first plane's words the caller made for its smaller part
 * written (without them, its levels the part cannot hold for linear rows
 * turned off), both ranges written and armed by their surfaces, two
 * vertical blanks waited for.  Returns 0, ENOSPC when the planes do not
 * fit.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (intel_dbuf_pre_plane_update(), skl_crtc_allocate_ddb()).
 */
static int
xe_pipe_dbuf_move_planes(
	struct xe_de *de,
	struct xe_dbuf_split *split,
	const uint32_t *plane_words)
{
	uint32_t surface;
	uint32_t base;
	uint32_t word;
	uint32_t blocks;
	unsigned level;
	int error;

	/* Pipe A's planes planned into slices 0 and 1. */
	split->plane_before = drv_xe_de_read(de, XE_DE_PLANE_BUFFER);
	split->cursor_before = drv_xe_de_read(de, XE_DE_CURSOR_BUFFER);
	error = drv_xe_pipe_split_plan(split, 2U * XE_DBUF_SLICE_BLOCKS);
	if (error != 0) {
		kern_logf("xe: pipe: pipe A's planes do not fit half the display buffer (plane 0x%08x, cursor 0x%08x)\n",
		    (unsigned)split->plane_before,
		    (unsigned)split->cursor_before);
		return error;
	}

	/* The first plane's words for its smaller part: the caller's, else its levels that the part cannot hold for linear rows turned off. */
	blocks = ((split->plane_after & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT) + 1U - (split->plane_after & XE_DE_BUFFER_START_MASK);
	for (level = 0U; level < XE_WM_LEVELS + 3U; level++) {
		if (plane_words != NULL) {
			word = plane_words[level];
		} else {
			word = drv_xe_de_read(de, xe_pipe_a_wm(level));
			word = drv_xe_wm_fit_word(word, blocks);
		}
		drv_xe_de_write(de, xe_pipe_a_wm(level), word);
	}

	/* Both ranges, armed by their surfaces. */
	drv_xe_de_write(de, XE_DE_PLANE_BUFFER, split->plane_after);
	drv_xe_de_write(de, XE_DE_CURSOR_BUFFER, split->cursor_after);
	base = drv_xe_de_read(de, XE_DE_CURSOR_BASE);
	drv_xe_de_write(de, XE_DE_CURSOR_BASE, base);
	surface = drv_xe_de_read(de, XE_DE_PLANE_SURFACE);
	drv_xe_de_write(de, XE_DE_PLANE_SURFACE, surface);
	(void)xe_pipe_wait_frame(de, XE_DE_FRAME_COUNT);
	(void)xe_pipe_wait_frame(de, XE_DE_FRAME_COUNT);

	/* Succeeded: pipe A's planes are in their half. */
	return 0;
}

/*
 * ==== The pieces for a named transcoder and the power demand's words (pipe.h) ====
 */

/*
 * Selects the port's clock for a transcoder.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c
 * (intel_ddi_enable_transcoder_clock(),
 * intel_ddi_disable_transcoder_clock()).
 */
void
drv_xe_pipe_transcoder_clock(
	struct xe_de *de,
	unsigned transcoder,
	unsigned ddi,
	int on)
{
	uint32_t select;
	unsigned phy;

	/* The transcoder's selection register: a word each. */
	select = XE_TRANS_CLOCK + transcoder * XE_TRANS_CLOCK_STRIDE;

	/* Off. */
	if (!on) {
		drv_xe_de_write(de, select, 0U);
		return;
	}

	/* The PHY: A and B, then the Type-C ports from F. */
	phy = ddi;
	if (ddi >= 3U)
		phy = XE_PHY_TC1 + (ddi - 3U);
	drv_xe_de_write(de, select, (phy + 1U) << XE_TRANS_CLOCK_SHIFT);
}

/*
 * Sets the DisplayPort pattern a transcoder sends.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (mtl_ddi_prepare_link_retrain():
 * the transport enabled with pattern 1, intel_ddi_set_link_train()).
 */
void
drv_xe_pipe_transcoder_dp_pattern(
	struct xe_de *de,
	unsigned transcoder,
	unsigned pattern,
	unsigned enhanced_framing)
{
	uint32_t control;
	uint32_t select;

	/* The pattern's code. */
	switch (pattern) {
	case XE_DP_PATTERN_2:
		select = XE_DP_TP_PATTERN_2;
		break;
	case XE_DP_PATTERN_3:
		select = XE_DP_TP_PATTERN_3;
		break;
	case XE_DP_PATTERN_4:
		select = XE_DP_TP_PATTERN_4;
		break;
	case XE_DP_PATTERN_IDLE:
		select = XE_DP_TP_IDLE;
		break;
	case XE_DP_PATTERN_NORMAL:
		select = XE_DP_TP_NORMAL;
		break;
	default:
		select = XE_DP_TP_PATTERN_1;
		break;
	}

	/* Pattern 1 enables the transport, single stream; the others change the pattern only. */
	if (pattern == XE_DP_PATTERN_1) {
		control = XE_DP_TP_ON | select;
		if (enhanced_framing)
			control |= XE_DP_TP_ENHANCED;
		drv_xe_de_write(de, xe_pipe_transcoder(XE_TRANS_DP_TP, transcoder), control);
		return;
	}
	(void)drv_xe_de_rmw(de, xe_pipe_transcoder(XE_TRANS_DP_TP, transcoder), XE_DP_TP_PATTERN_MASK, select);
}

/*
 * Points a transcoder's DDI function at its port and mode without
 * enabling it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c
 * (intel_ddi_config_transcoder_func(): the word without its enable bit,
 * before mtl_ddi_pre_enable_dp() trains the link).
 */
void
drv_xe_pipe_transcoder_ddi_select(
	struct xe_de *de,
	unsigned transcoder,
	uint32_t ddi_function)
{
	/* The word, its enable bit clear. */
	drv_xe_de_write(de, xe_pipe_transcoder(XE_TRANS_DDI, transcoder), ddi_function & ~XE_DDI_FUNCTION_ON);
}

/*
 * Writes a transcoder's DDI function with its enable.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (intel_ddi_enable(),
 * intel_ddi_enable_transcoder_func()).
 */
void
drv_xe_pipe_transcoder_ddi_enable(
	struct xe_de *de,
	unsigned transcoder,
	uint32_t ddi_function)
{
	/* The word, its enable bit set. */
	drv_xe_de_write(de, xe_pipe_transcoder(XE_TRANS_DDI, transcoder), ddi_function | XE_DDI_FUNCTION_ON);
}

/*
 * Enables a transcoder and waits for its state to say it runs.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_enable_transcoder()).
 */
int
drv_xe_pipe_transcoder_enable(
	struct xe_de *de,
	unsigned transcoder,
	uint32_t configuration)
{
	uint32_t config;
	uint32_t last;
	int error;

	/*
	 * The chicken register, the configuration as given with the enable
	 * set; the state runs once the transcoder does.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/
	 * intel_display.c lines 459 to 467 (intel_enable_transcoder()).
	 */
	drv_xe_pipe_transcoder_chicken(de, transcoder);
	config = xe_pipe_transcoder(XE_TRANS_CONFIG, transcoder);
	drv_xe_de_write(de, config, configuration | XE_TRANS_ON);
	error = drv_xe_de_wait(de, config, XE_TRANS_RUNNING, XE_TRANS_RUNNING, XE_PIPE_RUN_MS * 1000U, &last);
	if (error != 0) {
		kern_logf("xe: pipe: transcoder %c does not run (0x%08x)\n", (int)('A' + transcoder), (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the transcoder runs. */
	return 0;
}

/*
 * Disables a transcoder and its DDI function.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_disable_transcoder():
 * the state waited for) and intel_ddi.c
 * (intel_ddi_disable_transcoder_func()).
 */
void
drv_xe_pipe_transcoder_disable(
	struct xe_de *de,
	unsigned transcoder)
{
	uint32_t config;
	uint32_t last;
	int error;

	/* The transcoder off, until its state says it stopped. */
	config = xe_pipe_transcoder(XE_TRANS_CONFIG, transcoder);
	(void)drv_xe_de_rmw(de, config, XE_TRANS_ON, 0U);
	error = drv_xe_de_wait(de, config, XE_TRANS_RUNNING, 0U, XE_PIPE_STOP_US, &last);
	if (error != 0)
		kern_logf("xe: pipe: transcoder %c did not stop (0x%08x)\n", (int)('A' + transcoder), (unsigned)last);

	/* The DDI function cleared: its enable, its port and the rest. */
	drv_xe_de_write(de, xe_pipe_transcoder(XE_TRANS_DDI, transcoder), 0U);
}

/*
 * Enables a port's DDI buffer from the caller's words.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (mtl_ddi_enable_d2d(),
 * mtl_port_buf_ctl_program(), intel_ddi_buf_enable(),
 * intel_ddi_init_dp_buf_reg(), intel_ddi_enable_hdmi()).
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_ddi.c
 * lines 2558 to 2585 and 3055 to 3082 (mtl_ddi_enable_d2d(),
 * mtl_ddi_disable_d2d()).
 */
int
drv_xe_pipe_ddi_buffer_on(
	struct xe_de *de,
	unsigned ddi,
	uint32_t port_buffer,
	uint32_t ddi_buffer)
{
	uint32_t buffer;
	uint32_t port;
	uint32_t d2d;
	uint32_t kept;
	uint32_t last;
	int error;

	/* The die-to-die link first: in the DDI buffer, or in the PHY's on display 14. */
	buffer = XE_DDI_BUFFER + ddi * XE_DDI_BUFFER_STRIDE;
	port = drv_xe_cx0_register(drv_xe_de_traits(de), ddi, XE_CX0_REGISTER_BUF_CTL1);
	d2d = buffer;
	kept = XE_DDI_D2D;
	if ((drv_xe_de_traits(de) & XE_DISPLAY_D2D_PORT) != 0U) {
		d2d = port;
		kept = 0U;
	}
	(void)drv_xe_de_rmw(de, d2d, 0U, XE_DDI_D2D);
	error = drv_xe_de_wait(de, d2d, XE_DDI_D2D_STATE, XE_DDI_D2D_STATE, XE_DDI_D2D_US, &last);
	if (error != 0)
		kern_logf("xe: pipe: DDI %u: the die-to-die link did not come up (0x%08x)\n", ddi, (unsigned)last);

	/* The PHY's buffer control: the lanes, 10-bit data, the reversal. */
	(void)drv_xe_de_rmw(de,
	    port,
	    XE_PORT_BUF_WIDTH_MASK | XE_PORT_BUF_DATA_MASK | XE_PORT_BUF_REVERSAL,
	    port_buffer & (XE_PORT_BUF_WIDTH_MASK | XE_PORT_BUF_DATA_MASK | XE_PORT_BUF_REVERSAL));

	/* The DDI buffer on with the link kept enabled (where it is the DDI buffer's), until the PHY leaves idle. */
	drv_xe_de_write(de, buffer, ddi_buffer | XE_DDI_BUFFER_ON | kept);
	error = drv_xe_de_wait(de, port, XE_PORT_BUF_IDLE, 0U, XE_DDI_BUFFER_US, &last);
	if (error != 0) {
		kern_logf("xe: pipe: DDI %u: the buffer did not leave idle (0x%08x)\n", ddi, (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the buffer drives the lanes. */
	return 0;
}

/*
 * Disables a port's DDI buffer and a transcoder's DP transport.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (intel_ddi_buf_disable(),
 * mtl_ddi_disable_d2d()).
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_ddi.c
 * lines 2558 to 2585 and 3055 to 3082 (mtl_ddi_enable_d2d(),
 * mtl_ddi_disable_d2d()).
 */
void
drv_xe_pipe_transcoder_buffer_off(
	struct xe_de *de,
	unsigned transcoder,
	unsigned ddi)
{
	uint32_t buffer;
	uint32_t d2d;
	uint32_t last;
	int error;

	/* The buffer off, until the PHY is idle. */
	buffer = XE_DDI_BUFFER + ddi * XE_DDI_BUFFER_STRIDE;
	(void)drv_xe_de_rmw(de, buffer, XE_DDI_BUFFER_ON, 0U);
	error = drv_xe_de_wait(de, drv_xe_cx0_register(drv_xe_de_traits(de), ddi, XE_CX0_REGISTER_BUF_CTL1), XE_PORT_BUF_IDLE, XE_PORT_BUF_IDLE, XE_DDI_BUFFER_US, &last);
	if (error != 0)
		kern_logf("xe: pipe: DDI %u: the buffer did not go idle (0x%08x)\n", ddi, (unsigned)last);

	/* The die-to-die link, until its state clears: in the DDI buffer, or in the PHY's on display 14. */
	d2d = buffer;
	if ((drv_xe_de_traits(de) & XE_DISPLAY_D2D_PORT) != 0U)
		d2d = drv_xe_cx0_register(drv_xe_de_traits(de), ddi, XE_CX0_REGISTER_BUF_CTL1);
	(void)drv_xe_de_rmw(de, d2d, XE_DDI_D2D, 0U);
	error = drv_xe_de_wait(de, d2d, XE_DDI_D2D_STATE, 0U, XE_DDI_D2D_US, &last);
	if (error != 0)
		kern_logf("xe: pipe: DDI %u: the die-to-die link did not go down (0x%08x)\n", ddi, (unsigned)last);

	/* The transcoder's DisplayPort transport. */
	(void)drv_xe_de_rmw(de, xe_pipe_transcoder(XE_TRANS_DP_TP, transcoder), XE_DP_TP_ON, 0U);
}

/*
 * Reports pipe A's memory bus box control word.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (pipe_mbus_dbox_ctl(),
 * mbus_ctl_join_update()).
 */
uint32_t
drv_xe_pipe_dbox_word(
	unsigned joined,
	uint32_t firmware)
{
	/* A joined bus keeps the firmware's word. */
	if (joined)
		return firmware;

	/* Succeeded: a split bus gives pipe A the smaller credit. */
	return XE_MBUS_DBOX | XE_MBUS_DBOX_A_SPLIT;
}

/*
 * Reports the bandwidth credits of a pipe's memory bus box control.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * skl_watermark.c lines 3375 to 3437 (xelpdp_is_only_pipe_per_dbuf_bank(),
 * pipe_mbus_dbox_ctl()) and skl_watermark_regs.h lines 20 to 23.
 */
uint32_t
drv_xe_pipe_dbox_bw(
	uint32_t traits,
	unsigned pipe,
	unsigned active)
{
	unsigned bank;

	/* A display without the credits field has none. */
	if ((traits & XE_DISPLAY_DBOX_BW) == 0U)
		return 0U;

	/* The pipes of the display buffer bank: A and D, B and C. */
	if (pipe == 0U || pipe == 3U)
		bank = 0x9U;
	else if (pipe == 1U || pipe == 2U)
		bank = 0x6U;
	else
		return 0U;

	/* Succeeded: eight credits for the only active pipe of its bank, else four. */
	if ((active & bank) == (1U << pipe))
		return XE_DE_DBOX_BW_8;
	return XE_DE_DBOX_BW_4;
}

/*
 * Prepares a transcoder's chicken register for its enable: the end of
 * line workaround bit is cleared on every display, and the FEC jitter
 * workaround bit is set on a display with it.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_display.c lines 459 to 467 (intel_enable_transcoder()).
 */
void
drv_xe_pipe_transcoder_chicken(
	struct xe_de *de,
	unsigned transcoder)
{
	uint32_t set;

	/* The jitter workaround set only on a display with it. */
	set = 0U;
	if ((drv_xe_de_traits(de) & XE_DISPLAY_FEC_JITTER) != 0U)
		set = XE_DE_CHICKEN_TRANS_FEC_JITTER;

	/* The end of line workaround cleared. */
	(void)drv_xe_de_rmw(de, XE_DE_CHICKEN_TRANS(transcoder), XE_DE_CHICKEN_TRANS_SF_EOL, set);
}

/*
 * Copies the power demand's display fields: every bit but the voltage,
 * the CD clock's MHz, the display buffer slices and the request bit.
 */
void
drv_xe_pipe_pmdemand_display_words(
	const uint32_t *from,
	uint32_t *word0,
	uint32_t *word1)
{
	uint32_t keep0;
	uint32_t keep1;

	/* The fields other users of the request words own. */
	keep0 = XE_PMDEMAND_VOLTAGE_MASK | XE_PMDEMAND_DBUFS_MASK;
	keep1 = XE_PMDEMAND_CDCLK_MASK | XE_PMDEMAND_ENABLE;

	/* The words' own fields kept, the others taken from the demand. */
	*word0 = (*word0 & keep0) | (from[0] & ~keep0);
	*word1 = (*word1 & keep1) | (from[1] & ~keep1);
}

/*
 * Sets the power demand's fields of a display with no pipe lit.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pmdemand.c
 * (intel_pmdemand_atomic_check(): no pipe, no PHY, no DDI clock, the PLL
 * of the CD clock).
 */
void
drv_xe_pipe_pmdemand_idle_words(
	uint32_t *word0,
	uint32_t *word1)
{
	/* No pipe and no PHY. */
	*word0 &= ~(XE_PMDEMAND_PIPES_MASK | XE_PMDEMAND_PHYS_MASK);

	/* No DDI clock; the one PLL that makes the CD clock. */
	*word1 = (*word1 & ~(XE_PMDEMAND_DDICLK_MASK | XE_PMDEMAND_PLLS_MASK)) | 1U;
}
