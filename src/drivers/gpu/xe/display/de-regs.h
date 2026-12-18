/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display engine registers the xe display drives.
 *
 * Every offset is absolute in the register block (the primary GT's view,
 * which moves nothing).  Only what the display's start, its power and
 * its flips read or write is named here.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_DE_REGS_H
#define DRIVERS_GPU_XE_DISPLAY_DE_REGS_H

/*
 * The power well requests: the firmware's (BIOS) and the driver's
 * control, each well a pair of bits (its state below its request) at
 * twice its index; and the indices of power wells 2 and A to D.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (HSW_PWR_WELL_CTL1,
 * HSW_PWR_WELL_CTL2, HSW_PWR_WELL_CTL_REQ, HSW_PWR_WELL_CTL_STATE,
 * ICL_PW_CTL_IDX_PW_2, XELPD_PW_CTL_IDX_PW_A to XELPD_PW_CTL_IDX_PW_D) and
 * drivers/gpu/drm/i915/display/intel_display_power_map.c
 * (xelpdp_power_wells_main, the wells of xe2lpd_power_wells).
 */
#define XE_DE_WELL_FIRMWARE		0x45400U
#define XE_DE_WELL_DRIVER		0x45404U
#define XE_DE_WELL_REQUEST(index)	(2U << ((index) * 2U))
#define XE_DE_WELL_STATE(index)		(1U << ((index) * 2U))
#define XE_DE_WELL_1			0U
#define XE_DE_WELL_2			1U
#define XE_DE_WELL_PIPE_A		5U
#define XE_DE_WELL_PIPE_D		8U

/*
 * The display C state enable: the deepest state up to DC5 or DC6 in the
 * low bits, DC9 and DC3CO; the bits a display 12 and later display
 * keeps there; and the debug word whose two masks are set once the DMC
 * is loaded.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (DC_STATE_EN,
 * DC_STATE_EN_UPTO_DC5, DC_STATE_EN_UPTO_DC6, DC_STATE_EN_DC9,
 * DC_STATE_EN_DC3CO, DC_STATE_DEBUG, DC_STATE_DEBUG_MASK_CORES,
 * DC_STATE_DEBUG_MASK_MEMORY_UP) and
 * drivers/gpu/drm/i915/display/intel_display_power_well.c (gen9_dc_mask()).
 *
 * The PHY latch bits are display 14's (Values referenced: Linux 7.2
 * drivers/gpu/drm/i915/display/intel_display_regs.h lines 3071 to 3079,
 * HOLD_PHY_PG1_LATCH and HOLD_PHY_CLKREQ_PG1_LATCH).
 */
#define XE_DE_DC_ENABLE			0x45504U
#define XE_DE_DC_UPTO_DC5		0x00000001U
#define XE_DE_DC_UPTO_DC6		0x00000002U
#define XE_DE_DC_DC9			0x00000008U
#define XE_DE_DC_DC3CO			0x40000000U
#define XE_DE_DC_MASK			(XE_DE_DC_UPTO_DC5 | XE_DE_DC_UPTO_DC6 | XE_DE_DC_DC9 | XE_DE_DC_DC3CO)
#define XE_DE_DC_HOLD_PHY		0x00100000U
#define XE_DE_DC_HOLD_PHY_CLKREQ	0x00200000U
#define XE_DE_DC_DEBUG			0x45520U
#define XE_DE_DC_DEBUG_CORES		0x00000001U
#define XE_DE_DC_DEBUG_MEMORY_UP	0x00000002U

/*
 * The DMCs' registers: the main DMC's block and the first pipe DMC's
 * (the next pipes' 1 KiB apart), and within a block the eight event
 * handlers' addresses and controls.  A control names its event in bits
 * 15:8 and its trigger in bits 17:16; a handler that never runs waits for
 * the always-false event on a rising edge.  The flip queue's selection of
 * each pipe's second window follows the main DMC's registers.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_regs.h (__DMC_REG_MMIO_BASE,
 * _ADLP_PIPEDMC_REG_MMIO_BASE_A, the 0x400 of __PIPEDMC_REG_MMIO_BASE,
 * _DMC_EVT_HTP_0, _DMC_EVT_CTL_0, DMC_EVENT_HANDLER_COUNT_GEN12,
 * DMC_EVT_CTL_TYPE_MASK, DMC_EVT_CTL_TYPE_EDGE_0_1,
 * DMC_EVT_CTL_EVENT_ID_MASK, DMC_EVENT_FALSE, DMC_FQ_W2_PTS_CFG_SEL and
 * its four fields).
 */
#define XE_DE_DMC_MAIN_BASE		0x8f000U
#define XE_DE_DMC_PIPE_BASE		0x5f000U
#define XE_DE_DMC_PIPE_STRIDE		0x400U
#define XE_DE_DMC_HANDLER_ADDRESS	0x004U
#define XE_DE_DMC_HANDLER_CONTROL	0x034U
#define XE_DE_DMC_HANDLERS		8U
#define XE_DE_DMC_EVENT_SHIFT		8U
#define XE_DE_DMC_EVENT_MASK		0x0000ff00U
#define XE_DE_DMC_TRIGGER_SHIFT		16U
#define XE_DE_DMC_TRIGGER_RISING	3U
#define XE_DE_DMC_EVENT_NEVER		1U
#define XE_DE_DMC_W2_SELECT		0x8f240U
#define XE_DE_DMC_W2_PIPES		0x03020100U

/*
 * Where a DMC's program and the registers its header writes may lie:
 * the program bases of a version 3 header for the main DMC and pipe DMCs
 * A to D, the main DMC's register block, the pipe DMCs' block, and a
 * version 1 header's whole range (its program starting at the bottom).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_regs.h
 * (DMC_MAIN_PROGRAM_BASE_START/END, DMC_PIPEA_PROGRAM_BASE_START/END to
 * DMC_PIPED_PROGRAM_BASE_START/END, TGL_MAIN_MMIO_START/END,
 * ADLP_PIPE_MMIO_START/END, DMC_MMIO_START_RANGE, DMC_MMIO_END_RANGE,
 * DMC_V1_MMIO_START_RANGE).
 */
#define XE_DE_DMC_MAIN_PROGRAM_FIRST	0x80000U
#define XE_DE_DMC_MAIN_PROGRAM_LAST	0x86fffU
#define XE_DE_DMC_PIPE_A_PROGRAM_FIRST	0x90000U
#define XE_DE_DMC_PIPE_A_PROGRAM_LAST	0x96fffU
#define XE_DE_DMC_PIPE_B_PROGRAM_FIRST	0x98000U
#define XE_DE_DMC_PIPE_B_PROGRAM_LAST	0x9efffU
#define XE_DE_DMC_PIPE_C_PROGRAM_FIRST	0x52000U
#define XE_DE_DMC_PIPE_C_PROGRAM_LAST	0x53fffU
#define XE_DE_DMC_PIPE_D_PROGRAM_FIRST	0x59000U
#define XE_DE_DMC_PIPE_D_PROGRAM_LAST	0x5afffU
#define XE_DE_DMC_MAIN_MMIO_FIRST	0x8f000U
#define XE_DE_DMC_MAIN_MMIO_LAST	0x8ffffU
#define XE_DE_DMC_PIPE_MMIO_FIRST	0x5f000U
#define XE_DE_DMC_PIPE_MMIO_LAST	0x5ffffU
#define XE_DE_DMC_V1_FIRST		0x80000U
#define XE_DE_DMC_V1_LAST		0x8ffffU

/*
 * The DMC's wake lock: its enable, and the first of its lock controls,
 * whose request the driver sets and whose acknowledgment the DMC gives
 * once it has left the DC state.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_regs.h (DMC_WAKELOCK_CFG,
 * DMC_WAKELOCK_CFG_ENABLE, DMC_WAKELOCK1_CTL, DMC_WAKELOCK_CTL_REQ,
 * DMC_WAKELOCK_CTL_ACK).
 */
#define XE_DE_WAKE_CONFIG		0x8f1b0U
#define XE_DE_WAKE_CONFIG_ENABLE	0x80000000U
#define XE_DE_WAKE_CONTROL		0x8f140U
#define XE_DE_WAKE_REQUEST		0x80000000U
#define XE_DE_WAKE_ACK			0x00008000U

/*
 * A pipe's first universal plane (the next pipe's 4 KiB further): its
 * control, stride, position, size, surface, offset and the surface it
 * scans out now.  The control's enable, its pixel format (bits 27:23;
 * 32-bit XRGB is 8 there, the value 4 of the older field at bits
 * 27:24), the RGB order (set: R in the low byte), the
 * decompression enable, the tiling (bits 12:10: linear 0, Tile4 5), the
 * asynchronous flip and the rotation (bits 1:0).  The stride counts
 * 64-byte units for a linear surface and 128-byte tiles for a tiled one;
 * a surface address keeps bits 31:12.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (_PLANE_CTL_1_A, _PLANE_CTL_1_B, _PLANE_STRIDE_1_A, _PLANE_POS_1_A,
 * _PLANE_SIZE_1_A, _PLANE_SURF_1_A, _PLANE_OFFSET_1_A,
 * _PLANE_SURFLIVE_1_A, PLANE_CTL_ENABLE, PLANE_CTL_FORMAT_MASK_ICL,
 * PLANE_CTL_FORMAT_XRGB_8888, PLANE_CTL_ORDER_RGBX,
 * PLANE_CTL_RENDER_DECOMPRESSION_ENABLE, PLANE_CTL_TILED_MASK,
 * PLANE_CTL_TILED_4, PLANE_CTL_ASYNC_FLIP, PLANE_CTL_ROTATE_MASK,
 * PLANE_STRIDE__MASK, PLANE_SURF_ADDR_MASK) and
 * drivers/gpu/drm/i915/display/intel_fb.c (intel_fb_stride_alignment()).
 */
#define XE_DE_PLANE_PIPE_STRIDE		0x1000U
#define XE_DE_PLANE_CONTROL		0x70180U
#define XE_DE_PLANE_STRIDE		0x70188U
#define XE_DE_PLANE_POSITION		0x7018cU
#define XE_DE_PLANE_SIZE		0x70190U
#define XE_DE_PLANE_SURFACE		0x7019cU
#define XE_DE_PLANE_OFFSET		0x701a4U
#define XE_DE_PLANE_LIVE		0x701acU
#define XE_DE_PLANE_ENABLE		0x80000000U
#define XE_DE_PLANE_FORMAT_MASK		0x0f800000U
#define XE_DE_PLANE_FORMAT_XRGB		0x04000000U
#define XE_DE_PLANE_RGB_ORDER		0x00100000U
#define XE_DE_PLANE_DECOMPRESS		0x00008000U
#define XE_DE_PLANE_TILING_MASK		0x00001c00U
#define XE_DE_PLANE_TILING_LINEAR	0x00000000U
#define XE_DE_PLANE_TILING_4		0x00001400U
#define XE_DE_PLANE_ASYNC		0x00000200U
#define XE_DE_PLANE_ROTATION_MASK	0x00000003U
#define XE_DE_PLANE_STRIDE_MASK		0x00000fffU
#define XE_DE_PLANE_LINEAR_UNIT		64U
#define XE_DE_PLANE_TILE_UNIT		128U
#define XE_DE_PLANE_SURFACE_MASK	0xfffff000U

/*
 * A pipe's other universal planes: plane n (1 to 5) of a pipe has the
 * first plane's registers 256 bytes per plane further (planes 1 to 5 of
 * pipe A at 0x70180, 0x70280, ... 0x70580 for the control): a first-plane
 * register here (the control to the colour conversion, the watermarks and
 * the buffer range) plus XE_DE_PLANE_AT() is that register of plane n of
 * the pipe.  The position, size
 * and offset words each hold y or the height less one in bits 31:16 and x
 * or the width less one below (the size counts from 0, the position and
 * the offset from the pipe's or the surface's origin).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h (_PLANE_CTL_1_A,
 * _PLANE_CTL_2_A and the _PLANE() selection, PLANE_POS_Y_MASK,
 * PLANE_POS_X_MASK, PLANE_HEIGHT_MASK, PLANE_WIDTH_MASK,
 * PLANE_OFFSET_Y_MASK, PLANE_OFFSET_X_MASK) and
 * drivers/gpu/drm/i915/display/intel_display_limits.h (enum plane_id:
 * the first plane numbered 0 there).
 */
#define XE_DE_PLANE_DISTANCE		0x100U
#define XE_DE_PLANE_AT(pipe, plane)	((pipe) * XE_DE_PLANE_PIPE_STRIDE + ((plane) - 1U) * XE_DE_PLANE_DISTANCE)
#define XE_DE_PLANE_Y_SHIFT		16U
#define XE_DE_PLANE_X_MASK		0x0000ffffU

/*
 * A universal plane's control for an NV12 picture: the pixel format NV12
 * (1 in bits 27:24, the older field's value, bit 23 clear), and the bit
 * that makes a plane of 4 or 5 the Y half of a picture whose CbCr half
 * another plane scans (the CbCr plane names it in its chroma upsampler's
 * control).  The rest of the control (enable, tiling, rotation) is as for
 * the first plane above.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (PLANE_CTL_FORMAT_NV12, PLANE_CTL_FORMAT_MASK_ICL,
 * PLANE_CTL_YUV420_Y_PLANE) and skl_universal_plane.c
 * (skl_plane_ctl_format(), icl_link_nv12_planes()).
 */
#define XE_DE_PLANE_FORMAT_NV12		0x01000000U
#define XE_DE_PLANE_Y_HALF		0x00080000U

/*
 * The colour key of a universal plane: its value, its mask (the per-plane
 * alpha enable in bit 31) and its maximum (the plane's constant alpha in
 * bits 31:24).  A plane without a key has 0 in the value and the mask and
 * an opaque 0xff alpha in the maximum.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (_PLANE_KEYVAL_1_A, _PLANE_KEYMSK_1_A, _PLANE_KEYMAX_1_A,
 * PLANE_KEYMSK_ALPHA_ENABLE, PLANE_KEYMAX_ALPHA_MASK) and
 * skl_universal_plane.c (skl_plane_keyval(), skl_plane_keymsk(),
 * skl_plane_keymax() for a plane of full alpha and no key).
 */
#define XE_DE_PLANE_KEY_VALUE		0x70194U
#define XE_DE_PLANE_KEY_MASK		0x70198U
#define XE_DE_PLANE_KEY_MAX		0x701a0U
#define XE_DE_PLANE_KEY_ALPHA_ENABLE	0x80000000U
#define XE_DE_PLANE_KEY_OPAQUE		0xff000000U

/*
 * The chroma upsampler of planes 1 to 3, which widens the CbCr half of an
 * NV12 picture the plane scans: its enable, the Y half's plane (clear:
 * plane 4, set: plane 5), and the chroma siting of MPEG-2 (horizontal
 * phase 0, vertical phase -0.25: the sign in bit 15, a quarter as 1 in
 * bits 13:12).  0 turns it off.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (_PLANE_CUS_CTL_1_A, PLANE_CUS_ENABLE, PLANE_CUS_Y_PLANE_MASK,
 * PLANE_CUS_Y_PLANE_4_RKL, PLANE_CUS_Y_PLANE_5_RKL, PLANE_CUS_HPHASE_0,
 * PLANE_CUS_VPHASE_SIGN_NEGATIVE, PLANE_CUS_VPHASE_0_25) and
 * skl_universal_plane.c (skl_plane_check(): the siting of a semi-planar
 * picture on a plane with the upsampler; icl_link_nv12_planes()).
 */
#define XE_DE_PLANE_CHROMA		0x701c8U
#define XE_DE_CHROMA_ENABLE		0x80000000U
#define XE_DE_CHROMA_Y_PLANE_5		0x40000000U
#define XE_DE_CHROMA_VPHASE_NEGATIVE	0x00008000U
#define XE_DE_CHROMA_VPHASE_QUARTER	0x00001000U

/*
 * A universal plane's colour control: the YUV range correction off (set
 * for a full-range picture), the input colour space conversion of planes
 * 1 to 3 (which an NV12 picture's planes use, its matrix below), the
 * plane's gamma off, and the alpha blending (bits 5:4: 0 none, 2 the
 * pixels' alpha premultiplied by the source).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (_PLANE_COLOR_CTL_1_A, PLANE_COLOR_YUV_RANGE_CORRECTION_DISABLE,
 * PLANE_COLOR_INPUT_CSC_ENABLE, PLANE_COLOR_PLANE_GAMMA_DISABLE,
 * PLANE_COLOR_ALPHA_MASK, PLANE_COLOR_ALPHA_DISABLE,
 * PLANE_COLOR_ALPHA_SW_PREMULTIPLY) and skl_universal_plane.c
 * (glk_plane_color_ctl(): a YUV picture on a plane of 1 to 3 takes the
 * input conversion; glk_plane_color_ctl_alpha()).
 */
#define XE_DE_PLANE_COLOR		0x701ccU
#define XE_DE_COLOR_FULL_RANGE		0x10000000U
#define XE_DE_COLOR_INPUT_CSC		0x00100000U
#define XE_DE_COLOR_GAMMA_OFF		0x00002000U
#define XE_DE_COLOR_ALPHA_MASK		0x00000030U
#define XE_DE_COLOR_ALPHA_NONE		0x00000000U
#define XE_DE_COLOR_ALPHA_PREMULTIPLIED	0x00000020U

/*
 * The input colour space conversion of planes 1 to 3: six coefficient
 * words (4 bytes apart; the even ones hold two coefficients, the first in
 * bits 31:16 and the second in bits 15:0, the odd ones one in bits
 * 31:16), then three pre-offset words and three post-offset words, each 4
 * bytes apart.  A word of a coefficient pair keeps 16 bits each.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (_PLANE_INPUT_CSC_RY_GY_1_A, _PLANE_INPUT_CSC_PREOFF_HI_1_A,
 * _PLANE_INPUT_CSC_POSTOFF_HI_1_A) and skl_universal_plane.c
 * (icl_program_input_csc(): the six words and the ROFF, GOFF and BOFF
 * fields).
 */
#define XE_DE_PLANE_CSC_COEFFICIENT	0x701e0U
#define XE_DE_PLANE_CSC_COEFFICIENTS	6U
#define XE_DE_PLANE_CSC_PREOFFSET	0x701f8U
#define XE_DE_PLANE_CSC_POSTOFFSET	0x70204U
#define XE_DE_PLANE_CSC_OFFSETS		3U
#define XE_DE_CSC_HIGH_SHIFT		16U
#define XE_DE_CSC_FIELD_MASK		0x0000ffffU

/*
 * A pipe's source size (width less one in bits 31:16, height less one
 * below), its transcoder's enable and DDI function control, the frame
 * counter, and the transcoder's horizontal and vertical totals (each the
 * total less one in bits 31:16 and the active less one below); the
 * transcoders sit 4 KiB apart like the pipes, and the pipe's transcoder
 * is its own on display 12 and later.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_PIPEASRC,
 * _TRANSACONF, TRANSCONF_ENABLE, _PIPEA_FRMCOUNT_G4X, _TRANS_HTOTAL_A,
 * _TRANS_VTOTAL_A, _TRANS_DDI_FUNC_CTL_A, TRANS_DDI_FUNC_ENABLE).
 */
#define XE_DE_PIPE_SOURCE		0x6001cU
#define XE_DE_TRANSCODER_CONFIG		0x70008U
#define XE_DE_TRANSCODER_ENABLE		0x80000000U
#define XE_DE_DDI_FUNCTION		0x60400U
#define XE_DE_DDI_FUNCTION_ENABLE	0x80000000U
#define XE_DE_FRAME_COUNT		0x70040U
#define XE_DE_HORIZONTAL_TOTAL		0x60000U
#define XE_DE_VERTICAL_TOTAL		0x6000cU

/*
 * The transcoder's vertical blank (its start less one in bits 15:0), its
 * set context latency (the lines the delayed vertical blank, where the
 * double-buffered registers latch, follows the active area by on display
 * 13 and later), and the pipe's scanline counter (bits 19:0, which reads
 * one less than the line being scanned: vtotal less one on the first
 * active line).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_TRANS_VBLANK_A,
 * _TRANS_A_SET_CONTEXT_LATENCY, TRANS_SET_CONTEXT_LATENCY_MASK,
 * _PIPEADSL, PIPEDSL_LINE_MASK), intel_display.c
 * (intel_get_transcoder_timings(): the vertical blank start of display 13
 * and later) and intel_vblank.c (intel_crtc_scanline_offset(): 1 on
 * display 20).
 */
#define XE_DE_VERTICAL_BLANK		0x60010U
#define XE_DE_CONTEXT_LATENCY		0x6007cU
#define XE_DE_CONTEXT_LATENCY_MASK	0x0000ffffU
#define XE_DE_SCANLINE			0x70000U
#define XE_DE_SCANLINE_MASK		0x000fffffU

/*
 * The transcoder's horizontal and vertical sync (each the sync's end less
 * one in bits 31:16 and its start less one below, counted from the first
 * active pixel or line), and its variable refresh control (the enable in
 * bit 31).  Like the totals they sit 4 KiB apart, one per transcoder.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_TRANS_HSYNC_A,
 * _TRANS_VSYNC_A) and intel_vrr_regs.h (_TRANS_VRR_CTL_A,
 * VRR_CTL_VRR_ENABLE).
 */
#define XE_DE_HORIZONTAL_SYNC		0x60008U
#define XE_DE_VERTICAL_SYNC		0x60014U
#define XE_DE_VRR_CONTROL		0x60420U
#define XE_DE_VRR_ENABLE		0x80000000U

/*
 * The rest of the transcoder's variable refresh timing generator: its
 * control's flip line enable and CMRR enable, the minimum vertical total
 * (less one, bits 15:0), the maximum vertical total and the flip line
 * (each less one, bits 19:0), the status with its live enable, and the
 * push control with its enable.  One per transcoder, 4 KiB apart.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr_regs.h (VRR_CTL_FLIP_LINE_EN,
 * VRR_CTL_CMRR_ENABLE, _TRANS_VRR_VMAX_A, VRR_VMAX_MASK,
 * _TRANS_VRR_VMIN_A, VRR_VMIN_MASK, _TRANS_VRR_FLIPLINE_A,
 * VRR_FLIPLINE_MASK, _TRANS_VRR_STATUS_A, VRR_STATUS_VRR_EN_LIVE,
 * _TRANS_PUSH_A, TRANS_PUSH_EN).
 */
#define XE_DE_VRR_FLIP_LINE_ENABLE	0x20000000U
#define XE_DE_VRR_CMRR_ENABLE		0x08000000U
#define XE_DE_VRR_VMAX			0x60424U
#define XE_DE_VRR_VMIN			0x60434U
#define XE_DE_VRR_FLIPLINE		0x60438U
#define XE_DE_VRR_VMIN_MASK		0x0000ffffU
#define XE_DE_VRR_LINE_MASK		0x000fffffU
#define XE_DE_VRR_STATUS		0x6042cU
#define XE_DE_VRR_LIVE			0x08000000U
#define XE_DE_VRR_PUSH			0x60a70U
#define XE_DE_VRR_PUSH_ENABLE		0x80000000U

/*
 * A pipe's two scalers (the second 256 bytes after the first, the next
 * pipe's 2 KiB further): the control (the enable, and the binding in bits
 * 27:25: 0 for the pipe itself, a plane's number plus one otherwise), the
 * window's position and its size (x or width in bits 31:16, y or height
 * below).  Writing the size arms the scaler's double-buffered registers.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_PS_1A_CTRL,
 * _PS_2A_CTRL, _PS_1B_CTRL, _PS_WIN_POS_1A, _PS_WIN_SZ_1A, PS_SCALER_EN,
 * PS_BINDING_MASK, PS_BINDING_PIPE) and skl_scaler.c
 * (skl_detach_scaler(): the control, the position and the size written 0).
 */
#define XE_DE_SCALER_CONTROL		0x68180U
#define XE_DE_SCALER_POSITION		0x68170U
#define XE_DE_SCALER_SIZE		0x68174U
#define XE_DE_SCALER_STRIDE		0x100U
#define XE_DE_SCALER_PIPE_STRIDE	0x800U
#define XE_DE_SCALER_ENABLE		0x80000000U
#define XE_DE_SCALER_BINDING_MASK	0x0e000000U

/*
 * A scaler's vertical and horizontal initial phases, at the same strides,
 * and the control's filter (bits 24:23, 1 for coefficients the driver
 * programmed) and programmed scale factor (bit 19).  A switch that turns
 * the scaler off puts the phases back with the rest.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_PS_VPHASE_1A,
 * _PS_HPHASE_1A, PS_FILTER_MASK, PS_FILTER_PROGRAMMED,
 * PS_PROG_SCALE_FACTOR) and skl_scaler.c (skl_pfit_enable()).
 */
#define XE_DE_SCALER_VPHASE		0x68188U
#define XE_DE_SCALER_HPHASE		0x68194U
#define XE_DE_SCALER_FILTER_MASK	0x01800000U
#define XE_DE_SCALER_FILTER_PROGRAMMED	0x00800000U
#define XE_DE_SCALER_PROGRAM_FACTOR	0x00080000U

/*
 * A scaler bound to a universal plane rather than the pipe: the binding
 * field holds the plane's number (1 to 5; 0 is the pipe), with the normal
 * mode and the medium filter (both 0) on a plane that has a chroma
 * upsampler.  Each phase word holds the Y phase in bits 31:16 and the
 * phase of the CbCr or RGB samples in bits 15:0; a phase is u2.13 in bits
 * 15:1 with the trip bit 0 set for a phase of 0 or more.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (PS_BINDING_PLANE()
 * with enum plane_id from 0 for the first plane, PS_SCALER_MODE_NORMAL,
 * PS_FILTER_MEDIUM, PS_Y_PHASE_MASK, PS_UV_RGB_PHASE_MASK, PS_PHASE_MASK,
 * PS_PHASE_TRIP) and skl_scaler.c (skl_program_plane_scaler(),
 * skl_scaler_calc_phase()).
 */
#define XE_DE_SCALER_BINDING_SHIFT	25U
#define XE_DE_SCALER_Y_PHASE_SHIFT	16U
#define XE_DE_SCALER_PHASE_MASK		0x0000fffeU
#define XE_DE_SCALER_PHASE_TRIP		0x00000001U

/*
 * The first frame buffer compressor's control and its enable.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_fbc_regs.h (ILK_DPFC_CONTROL(),
 * DPFC_CTL_EN).
 */
#define XE_DE_FBC_CONTROL		0x43208U
#define XE_DE_FBC_ENABLE		0x80000000U

/*
 * The display's second arbitration control and its isochronous priority
 * control enable.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (DISP_ARB_CTL2,
 * DISP_IPC_ENABLE).
 */
#define XE_DE_ARB_CONTROL2		0x45004U
#define XE_DE_IPC_ENABLE		0x00000008U

/*
 * A pipe's interrupt mask, identity and enable (the next pipe's 16 bytes
 * further) and its FIFO underrun bit.  The identity latches the underrun
 * only while the mask lets it through, and keeps it until a 1 is written
 * to it; the enable decides whether it is raised as an interrupt.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (GEN8_DE_PIPE_IMR(),
 * GEN8_DE_PIPE_IIR(), GEN8_DE_PIPE_IER(), GEN8_PIPE_FIFO_UNDERRUN) and
 * intel_fifo_underrun.c (bdw_set_fifo_underrun_reporting()) and
 * intel_display_irq.c (bdw_update_pipe_irq(): the mask alone turns the
 * reporting on).
 */
#define XE_DE_PIPE_MASK			0x44404U
#define XE_DE_PIPE_ENABLE		0x4440cU
#define XE_DE_PIPE_IDENTITY		0x44408U
#define XE_DE_PIPE_IDENTITY_STRIDE	0x10U
#define XE_DE_PIPE_UNDERRUN		0x80000000U

/*
 * The transcoder's panel self refresh controls: PSR1's and PSR2's
 * enable, and Panel Replay's enable in the DP 2 control.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_psr_regs.h (_SRD_CTL_A,
 * EDP_PSR_ENABLE, _PSR2_CTL_A, EDP_PSR2_ENABLE) and
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_TRANS_DP2_CTL_A,
 * TRANS_DP2_PANEL_REPLAY_ENABLE).
 */
#define XE_DE_PSR1_CONTROL		0x60800U
#define XE_DE_PSR1_ENABLE		0x80000000U
#define XE_DE_PSR2_CONTROL		0x60900U
#define XE_DE_PSR2_ENABLE		0x80000000U
#define XE_DE_DP2_CONTROL		0x600a0U
#define XE_DE_PANEL_REPLAY_ENABLE	0x40000000U

/*
 * A pipe's cursor plane (the next pipe's 4 KiB further, like the planes):
 * its control (the 64x64 ARGB mode in bits 5:0), base, position (each
 * coordinate's magnitude in 15 bits with its sign above), compression
 * control and the base it shows now.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cursor_regs.h (_CURACNTR,
 * _CURABASE, _CURAPOS, _CUR_FBC_CTL_A, _CURASURFLIVE,
 * MCURSOR_MODE_64_ARGB_AX, CURSOR_POS_X_SIGN, CURSOR_POS_X_MASK,
 * CURSOR_POS_Y_SIGN, CURSOR_POS_Y_MASK).
 */
#define XE_DE_CURSOR_CONTROL		0x70080U
#define XE_DE_CURSOR_BASE		0x70084U
#define XE_DE_CURSOR_POSITION		0x70088U
#define XE_DE_CURSOR_COMPRESSION	0x700a0U
#define XE_DE_CURSOR_LIVE		0x700acU
#define XE_DE_CURSOR_MODE_64_ARGB	0x00000027U
#define XE_DE_CURSOR_X_SIGN		0x00008000U
#define XE_DE_CURSOR_Y_SIGN		0x80000000U
#define XE_DE_CURSOR_MAGNITUDE		0x00007fffU
#define XE_DE_CURSOR_Y_SHIFT		16U

/*
 * The display buffer and the watermarks of a pipe's first plane and its
 * cursor: each level's word (enable, lines in bits 26:14, blocks in
 * bits 11:0), the SAGV level and its transition, the transition, and the
 * buffer range (first block in bits 11:0, last block in bits 27:16).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane_regs.h
 * (_PLANE_WM_1_A_0, _PLANE_WM_SAGV_1_A, _PLANE_WM_SAGV_TRANS_1_A,
 * _PLANE_WM_TRANS_1_A, _PLANE_BUF_CFG_1_A, PLANE_WM_EN,
 * PLANE_WM_LINES_MASK, PLANE_WM_BLOCKS_MASK, PLANE_BUF_START_MASK,
 * PLANE_BUF_END_MASK) and intel_cursor_regs.h (_CUR_WM_A_0,
 * _CUR_WM_SAGV_A, _CUR_WM_SAGV_TRANS_A, _CUR_WM_TRANS_A,
 * _CUR_BUF_CFG_A).
 */
#define XE_DE_PLANE_WM			0x70240U
#define XE_DE_PLANE_WM_SAGV		0x70258U
#define XE_DE_PLANE_WM_SAGV_TRANS	0x7025cU
#define XE_DE_PLANE_WM_TRANS		0x70268U
#define XE_DE_PLANE_BUFFER		0x7027cU
#define XE_DE_CURSOR_WM			0x70140U
#define XE_DE_CURSOR_WM_SAGV		0x70158U
#define XE_DE_CURSOR_WM_SAGV_TRANS	0x7015cU
#define XE_DE_CURSOR_WM_TRANS		0x70168U
#define XE_DE_CURSOR_BUFFER		0x7017cU
#define XE_DE_WM_ENABLE			0x80000000U
#define XE_DE_WM_LINES_SHIFT		14U
#define XE_DE_WM_LINES_MASK		0x07ffc000U
#define XE_DE_WM_BLOCKS_MASK		0x00000fffU
#define XE_DE_BUFFER_START_MASK		0x00000fffU
#define XE_DE_BUFFER_END_SHIFT		16U
#define XE_DE_BUFFER_END_MASK		0x0fff0000U

/*
 * The memory latencies of the watermark levels, two levels a register
 * (even ones in bits 12:0, odd ones in bits 28:16, in microseconds), and
 * the SAGV block time in bits 12:0.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark_regs.h (MTL_LATENCY_LP0_LP1,
 * MTL_LATENCY_LP2_LP3, MTL_LATENCY_LP4_LP5, MTL_LATENCY_LEVEL_EVEN_MASK,
 * MTL_LATENCY_LEVEL_ODD_MASK, MTL_LATENCY_SAGV, MTL_LATENCY_QCLK_SAGV).
 */
#define XE_DE_LATENCY_LP0_LP1		0x45780U
#define XE_DE_LATENCY_LP2_LP3		0x45784U
#define XE_DE_LATENCY_LP4_LP5		0x45788U
#define XE_DE_LATENCY_SAGV		0x4578cU
#define XE_DE_LATENCY_MASK		0x00001fffU
#define XE_DE_LATENCY_ODD_SHIFT		16U

/*
 * A transcoder's chicken register on display 14 and later (a transcoder's
 * block is 0x1000 apart): the workaround bits the transcoder's enable
 * clears (the stream's end of line) and sets (the FEC jitter, display 14).
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_display_regs.h lines 1689 to 1709 (_MTL_CHICKEN_TRANS_A,
 * _MTL_CHICKEN_TRANS_B, DP_FEC_BS_JITTER_WA, DP_DSC_INSERT_SF_AT_EOL_WA).
 */
#define XE_DE_CHICKEN_TRANS(trans)	(0x604e0U + (trans) * 0x1000U)
#define XE_DE_CHICKEN_TRANS_FEC_JITTER	0x00008000U
#define XE_DE_CHICKEN_TRANS_SF_EOL	0x00000010U

/*
 * The bandwidth credits field of a pipe's memory bus box control (bits
 * 15:14), display 14: eight credits for the only pipe of its display
 * buffer bank, four otherwise.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * skl_watermark_regs.h lines 20 to 23 (MBUS_DBOX_BW_CREDIT_MASK,
 * MBUS_DBOX_BW_4CREDITS_MTL, MBUS_DBOX_BW_8CREDITS_MTL).
 */
#define XE_DE_DBOX_BW_MASK		0x0000c000U
#define XE_DE_DBOX_BW_8			0x0000c000U
#define XE_DE_DBOX_BW_4			0x00008000U

/*
 * A universal plane's chicken register (planes 0x100 apart, pipes 0x1000
 * apart, as XE_DE_PLANE_AT()) and its bit that turns the DPT off.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * skl_universal_plane_regs.h lines 466 to 475 (_PLANE_CHICKEN_1_A,
 * PLANE_CHICKEN_DISABLE_DPT).
 */
#define XE_DE_PLANE_CHICKEN		0x7026cU
#define XE_DE_PLANE_CHICKEN_NO_DPT	0x00080000U

/*
 * The south display's clock gating: the GMBUS unit's and the DPLS unit's
 * gating disables.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_display_regs.h lines 3135 to 3138 (SOUTH_DSPCLK_GATE_D,
 * PCH_GMBUSUNIT_CLOCK_GATE_DISABLE, PCH_DPLSUNIT_CLOCK_GATE_DISABLE).
 */
#define XE_DE_SOUTH_CLOCK_GATE		0xc2020U
#define XE_DE_SOUTH_GMBUS_GATE		0x80000000U
#define XE_DE_SOUTH_DPLS_GATE		0x20000000U

#endif /* DRIVERS_GPU_XE_DISPLAY_DE_REGS_H */
