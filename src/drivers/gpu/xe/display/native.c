/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The native display of an xe node (see native.h).
 *
 * The driver keeps the mode the firmware set: nothing here enables a
 * pipe, a port, a clock or a PLL.  At the binding of the boot framebuffer
 * display the firmware's display registers are read before any is
 * written.  The panel's pipe is the lit one on port A, or the only lit one
 * when no port can be read.  When its transcoder runs, and its first
 * plane scans the loader's framebuffer out in linear 32-bit XRGB with no
 * rotation, offset, asynchronous flip or panel self refresh in the way,
 * the display engine's power is taken over (power-well.c), the DMC is
 * loaded (dmc.c), the other pipes the firmware lit are stopped
 * (firmware-pipes.c) so their ports are free for the external outputs, the
 * pipe's refresh is measured from its frame counter, and two buffers of
 * the plane's extent are made in system memory and bound into the GGTT
 * with the uncached page attribute the display reads through.
 *
 * A presentation then waits until the flip before it has latched (the
 * plane's live surface is that flip's surface), and shows the frame one of
 * two ways:
 *
 *   direct  a shared frame the plane can read where it lies is bound,
 *           with a hold on its pages, and the plane is pointed at it: a
 *           linear one (at least the plane's extent, rows of whole 64-byte
 *           units the plane takes, starting on a page) straight into the
 *           GGTT; a Tile4 one (at least the plane's extent, rows of whole
 *           tiles the plane takes, starting on a tile) through a display
 *           page table, since the display reads every tiled surface
 *           through one: a table of GGTT-format entries, one per page of
 *           the frame, itself bound into the GGTT on a boundary of 512
 *           pages, the surface address naming the table.  The
 *           presentation waits for that flip to latch, so the frame shown
 *           before is no longer read when the session draws into it
 *           again.  Up to XE_DIRECT_SLOTS frames stay bound; the one used
 *           longest ago that the plane does not show gives its place up.
 *   copied  any other frame: the CPU copies its rows (gathered from the
 *           tiles of a Tile4 frame) into the buffer the plane does not
 *           show, writes the lines back (the display does not snoop the
 *           CPU's caches), and the plane is pointed at that buffer.  The
 *           presentation returns once the flip is armed.
 *
 * Either way the plane's byte order follows the frame's (no swap), and the
 * write of the plane's surface arms its double-buffered registers, which
 * take effect at the next vertical blank: a frame is never shown while
 * it is drawn, and every frame is shown for at least one refresh.  The
 * latch is seen by reading the live surface every millisecond.
 *
 * Frames the GPU drew must have completed when presented, and the GPU's
 * writes reach memory with its cached coherent page attribute, so a
 * direct frame needs no flush.  The end of a lease points the plane back
 * at the firmware's framebuffer, which the kernel's text console draws on
 * (once the GPU core returns it), and gives every direct frame back.  A flip that does not latch
 * within XE_NATIVE_LATCH_MS, or buffers that cannot be made, fail the
 * native display for the rest of the boot: the plane goes back to the
 * firmware's framebuffer and the boot framebuffer display copies again.
 *
 * The pipe's cursor plane (cursor.c) shows the lease holder's cursor;
 * the end of a lease hides it.
 *
 * The firmware may light the panel at its own timing and show a smaller
 * source through a pipe scaler.  When every enabled scaler of the pipe is
 * its own, uses a built-in filter, and the source is smaller than the
 * panel's active extent, the two buffers are made at the panel's extent
 * and a lease switches the pipe to it: the pipe's source, the plane's
 * watermarks and size, then the scalers off, written in one window just
 * before the delayed vertical blank.  The timing, the link and the
 * clocks are not touched.  The end of a lease and a failure put the plane
 * back first, then the pipe's source and scalers.  The pipe's source and
 * the scalers have no live copy: a write that is read back is the value
 * written, and the plane's live surface shows they latched.
 *
 * The first plane's watermarks a lease gives it are for either layout of a
 * frame (drv_xe_planes_wm() with XE_PLANES_EITHER: field by field the larger
 * of linear rows' and Tile4's, which fetches in other bursts and may need
 * more), made for the extent frames are shown at, when they fit the plane's
 * part of the display buffer as the firmware left it (less the cursor's
 * part at its end).  The panel's switch writes them with the pipe's source
 * and a lease on the firmware's own extent (the same source) writes them
 * where it begins.  Words that do not fit leave the plane on words for
 * linear rows alone (the switch's own, or the firmware's), and a Tile4
 * frame is then copied instead of scanned out where it lies
 * (drv_xe_native_tile4_scanout()); an underrun shows as a torn or
 * flickering picture.  The firmware's source with a pipe scaler, or a
 * scaled plane, keeps the firmware's words.
 */

#include "native.h"
#include "dp-aux.h"
#include "backlight.h"
#include "bootfb.h"
#include "cdclk.h"
#include "cursor.h"
#include "cx0.h"
#include "de-regs.h"
#include "dmc.h"
#include "dp.h"
#include "firmware-pipes.h"
#include "outputs.h"
#include "overlay.h"
#include "pipe.h"
#include "ports.h"
#include "power-well.h"
#include "../image-layout.h"
#include "../session.h"
#include <kern/kcrt.h>

#include <drivers/gpu/display/edid.h>
#include <drivers/gpu/display/modes.h>
#include <drivers/gpu/display/timing.h>
#include <drivers/gpu/gpu-display.h>
#include <kern/boot.h>
#include <kern/clock.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/platform.h>
#include <kern/sched.h>

#include <uapi/errno.h>
#include <uapi/gpu-display.h>
#include <stddef.h>

/* How long a flip may take to latch, and how often the live surface is read, in milliseconds. */
#define XE_NATIVE_LATCH_MS		1000U
#define XE_NATIVE_POLL_MS		1U

/* How long the frame counter is watched to measure the refresh, in milliseconds. */
#define XE_NATIVE_MEASURE_MS		100U

/*
 * The largest row the driver flips to, in bytes (a 64-byte unit count the
 * stride field holds with room to spare), and the GGTT alignment of a
 * linear surface on display 12 and later.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (tgl_plane_min_alignment(): 4 KiB for a linear surface).
 */
#define XE_NATIVE_MAX_STRIDE		32768U
#define XE_NATIVE_PAGE_BYTES		4096U

/*
 * The display page table: an entry of 8 bytes per 4 KiB page, and the GGTT
 * alignment of the table, 512 times a tiled surface's (the surface
 * address the plane is given is the frame's address in the table's space
 * shifted down by 9, so a frame at the table's start is named by the
 * table's own GGTT address).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/display/xe_fb_pin.c (__xe_pin_fb_vma_dpt(): one
 * entry of 8 bytes per page, the uncached attribute) and
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (tgl_plane_min_alignment(): 512 times 4 KiB for a Tile4 surface read
 * through the table; skl_surf_address(): the offset shifted by 9).
 */
#define XE_NATIVE_DPT_ENTRY_BYTES	8U
#define XE_NATIVE_DPT_ALIGNMENT		(512ULL * XE_NATIVE_PAGE_BYTES)

/* The bytes of one pixel. */
#define XE_NATIVE_PIXEL_BYTES		4U

/*
 * The token of the boot command line that keeps the panel's list of
 * refreshes unmade.
 *
 * It is a development switch, temporary: it goes without notice.
 */
#define XE_NATIVE_SAFE_TOKEN		"xe.safe=1"

/*
 * The families of the display's entries a hold names (native.h), and what
 * the wake puts back of the display core's state: the power demand's two
 * words and the request bit with its time (microseconds), and the memory
 * bus control's join, hash and pipe select.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (XELPDP_PMDEMAND_*,
 * MBUS_CTL, MBUS_JOIN, MBUS_HASHING_MODE_1x4, MBUS_JOIN_PIPE_SELECT_MASK).
 */
#define XE_HOLD_ALL			(XE_HOLD_PANEL | XE_HOLD_CURSOR | XE_HOLD_COUNT | XE_HOLD_LIGHT | XE_HOLD_OUTPUTS)
#define XE_NATIVE_PMDEMAND0		0x45230U
#define XE_NATIVE_PMDEMAND1		0x45234U
#define XE_NATIVE_PMDEMAND_ENABLE	0x80000000U
#define XE_NATIVE_PMDEMAND_US		10000U
#define XE_NATIVE_MBUS_RESTORED		0xdc000000U

/* The bit of the sink's DPCD byte 0x007 that says it can ignore the stream's timing parameters. */
#define XE_NATIVE_MSA_IGNORED		0x40U

/* The bit of a watermark word that enables it. */
#define XE_NATIVE_WM_ENABLE		0x80000000U

/* How many of the plane's and the cursor's level words there are (levels 0 to 5). */
#define XE_NATIVE_WM_LEVELS		6U

/*
 * The registers of the first plane that a plane update's first change
 * saves, so the end of a lease and a failure put them back: the eight of
 * the table below (the first XE_NATIVE_ALONE_WM_FIRST words) and the nine
 * watermark words after them.  The plane's buffer range is not among them:
 * it is made from the registers when it is put back.
 */
#define XE_NATIVE_ALONE_WORDS		17U
#define XE_NATIVE_ALONE_WM_FIRST	8U

/* How many times a plane update looks for a window before it writes without one. */
#define XE_NATIVE_UPDATE_TRIES		3U

/* How many universal planes a pipe has: the overlay's updates write the planes 1 to 5. */
#define XE_NATIVE_UNIVERSAL_PLANES	5U

/*
 * The registers a cold light writes back, read at the start (the first
 * group: the pipe's and transcoder's own, 0x1000 apart per pipe except
 * where said; the second: the panel's power sequencers, the PHY, the DDI
 * and the sink).  Transcoder A's and pipe A's offsets; the strides are
 * those of the first four pipes.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/
 * intel_display_regs.h (_PIPE_MISC_A, _PIPE_MISC2_A, _PIPEA_CHICKEN,
 * _TRANS_HBLANK_A, _TRANS_MULT_A, _TRANS_DDI_FUNC_CTL2_A,
 * DDI_BUF_CTL, DISP_ARB_CTL2, BW_BUDDY_CTL, BW_BUDDY_PAGE_MASK),
 * intel_color_regs.h (_GAMMA_MODE_A, _CSC_MODE_A), intel_cx0_phy_regs.h
 * (XELPDP_PORT_BUF_CTL1, XELPDP_PORT_CLOCK_CTL, XELPDP_PORT_REVERSAL,
 * XELPDP_SSC_ENABLE_PLLB, DDI_CLK_VALFREQ), intel_pps_regs.h (PCH_PPS_BASE,
 * PP_STATUS, PP_CONTROL, PP_ON_DELAYS, PP_OFF_DELAYS, PANEL_POWER_ON, the
 * force VDD bit), intel_psr_regs.h (_ALPM_CTL_A), skl_watermark_regs.h (_DBUF_CTL_S0
 * to _DBUF_CTL_S3, DBUF_POWER_STATE) and intel_display_regs.h
 * (HSW_PWR_WELL_CTL3 and CTL4: the KVMR's and the debug requests); and
 * Linux 7.2 drivers/gpu/drm/i915/display/intel_display_regs.h lines 1689
 * to 1693 (_MTL_CHICKEN_TRANS_A, which XE_DE_CHICKEN_TRANS() names) and
 * intel_dmc_regs.h lines 287 to 288 (MTL_PIPEDMC_CONTROL and
 * PIPEDMC_ENABLE_MTL(): one control word with four bits for each pipe).
 */
#define XE_NATIVE_DBOX			0x7003cU
#define XE_NATIVE_CLOCK_SELECT		0x46140U
#define XE_NATIVE_CLOCK_SELECT_STRIDE	4U
#define XE_NATIVE_DP_TP			0x60540U
#define XE_NATIVE_DDI_FUNCTION2		0x60404U
#define XE_NATIVE_MSA			0x60410U
#define XE_NATIVE_DATA_M		0x60030U
#define XE_NATIVE_DATA_N		0x60034U
#define XE_NATIVE_LINK_M		0x60040U
#define XE_NATIVE_LINK_N		0x60044U
#define XE_NATIVE_HBLANK		0x60004U
#define XE_NATIVE_MULT			0x6002cU
#define XE_NATIVE_PIPE_MISC		0x70030U
#define XE_NATIVE_PIPE_MISC2		0x7002cU
#define XE_NATIVE_PIPE_CHICKEN		0x70038U
#define XE_NATIVE_BOTTOM_COLOR		0x70034U
#define XE_NATIVE_GAMMA_MODE		0x4a480U
#define XE_NATIVE_GAMMA_MODE_STRIDE	0x800U
#define XE_NATIVE_CSC_MODE		0x49028U
#define XE_NATIVE_CSC_MODE_STRIDE	0x100U
#define XE_NATIVE_LINETIME		0x45270U
#define XE_NATIVE_LINETIME_STRIDE	4U
#define XE_NATIVE_VRR_VSYNC		0x60078U
#define XE_NATIVE_EMP_SDP		0x60204U
#define XE_NATIVE_PIPEDMC_CONTROL	0x45250U
#define XE_NATIVE_PIPEDMC_FIELD_BITS	4U
#define XE_NATIVE_ALPM			0x60950U
#define XE_NATIVE_PPS_BASE		0xc7200U
#define XE_NATIVE_PPS_STRIDE		0x100U
#define XE_NATIVE_PPS_CONTROL		0x4U
#define XE_NATIVE_PPS_ON_DELAYS		0x8U
#define XE_NATIVE_PPS_OFF_DELAYS	0xcU
#define XE_NATIVE_PPS_COUNT		2U
#define XE_NATIVE_PPS_POWER_ON		0x00000001U
#define XE_NATIVE_PPS_FORCE_VDD		0x00000008U
#define XE_NATIVE_PORT_BUFS		3U
#define XE_NATIVE_PORT_REVERSAL		0x00010000U
#define XE_NATIVE_PORT_WIDTH_SHIFT	1U
#define XE_NATIVE_PORT_WIDTH_THREE	4U
#define XE_NATIVE_PORT_SSC_PLLB		0x00000001U
#define XE_NATIVE_DDI_BUF		0x64000U
#define XE_NATIVE_DDI_VALFREQ		0x64030U
#define XE_NATIVE_WELL_KVMR		0x45408U
#define XE_NATIVE_WELL_DEBUG		0x4540cU
#define XE_NATIVE_DBUF_SLICES		4U
#define XE_NATIVE_DBUF_POWER_STATE	0x40000000U
#define XE_NATIVE_BUDDY			0x45130U
#define XE_NATIVE_BUDDY_MASK		0x45134U
#define XE_NATIVE_BUDDY_STRIDE		0x10U

/*
 * The panel's cold power off: the power sequencer's status bits and waits,
 * the delays the sequencer's words hold (100 microsecond units in the
 * low 13 bits) and the standard's defaults for a delay that is 0, the
 * words the transcoder's DDI function loses and the DPCD byte that puts
 * the sink to sleep.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/
 * intel_pps_regs.h (PP_ON, PP_SEQUENCE_MASK, PANEL_POWER_RESET,
 * EDP_BLC_ENABLE, PANEL_LIGHT_ON_DELAY_MASK, PANEL_LIGHT_OFF_DELAY_MASK,
 * BXT_POWER_CYCLE_DELAY_MASK), intel_pps.c (the eDP standard's limits:
 * T8 and T9 50 ms, T11 and T12 510 ms; the five second status wait),
 * intel_display_regs.h (TRANS_DDI_FUNC_ENABLE, TGL_TRANS_DDI_PORT_MASK,
 * TRANS_DDI_MODE_SELECT_MASK, TRANS_CONF_STATE), intel_vrr_regs.h
 * (XELPD_VRR_CTL_VRR_GUARDBAND_MASK) and intel_dmc_regs.h
 * (PIPEDMC_ENABLE_MTL), drm_dp_helper.h (DP_SET_POWER_D3).
 */
#define XE_NATIVE_PPS_RESET		0x00000002U
#define XE_NATIVE_PPS_BLC		0x00000004U
#define XE_NATIVE_PPS_STATUS_ON		0x80000000U
#define XE_NATIVE_PPS_STATUS_SEQUENCE	0x30000000U
#define XE_NATIVE_PPS_STATUS_WAIT_US	5000000U
#define XE_NATIVE_PPS_DELAY_MASK	0x00001fffU
#define XE_NATIVE_PPS_UNITS_PER_MS	10U
#define XE_NATIVE_PPS_T8_MS		50U
#define XE_NATIVE_PPS_T9_MS		50U
#define XE_NATIVE_PPS_T12_MS		510U
#define XE_NATIVE_TRANS_RUNNING		0x40000000U
#define XE_NATIVE_TRANS_STOP_US		100000U
#define XE_NATIVE_VRR_GUARDBAND_MASK	0x0000ffffU
#define XE_NATIVE_DDI_FUNCTION_KEEP	0x00ffffffU
#define XE_NATIVE_DPCD_POWER		0x600U
#define XE_NATIVE_DPCD_POWER_D3		0x02U
#define XE_NATIVE_PIPEDMC_ENABLE	0x00000001U
#define XE_NATIVE_OUI_WAIT_MS		30U

/*
 * The panel's cold light, first half: the memory bus control the
 * display buffer's join is read from, the pipe DMC's registers of pipe A
 * that are put back to their reset words before it is enabled, the
 * power sequencer's status bits and fields the panel's power is brought
 * up with, the standard's defaults for a delay that is 0 (in 100
 * microsecond units) and the link's width.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/
 * intel_dmc_regs.h (_PIPEDMC_FQ_CTRL_A, _PIPEDMC_SCANLINECMPLOWER_A,
 * _PIPEDMC_SCANLINECMPUPPER_A, _PIPEDMC_FPQ1_HP_A to _PIPEDMC_FPQ5_HP_A,
 * the clock head pointers 8 above, _PIPEDMC_FPQ_ATOMIC_TP_A,
 * _PIPEDMC_INTERRUPT_A, _PIPEDMC_INTERRUPT_MASK_A, PIPEDMC_FLIPQ_PROG_DONE,
 * PIPEDMC_GTT_FAULT, PIPEDMC_ATS_FAULT), intel_flipq.c
 * (intel_flipq_reset()), intel_pps_regs.h (PP_CYCLE_DELAY_ACTIVE,
 * PP_SEQUENCE_STATE_MASK, PP_SEQUENCE_STATE_ON_IDLE,
 * PANEL_POWER_UP_DELAY_MASK, BXT_POWER_CYCLE_DELAY_MASK),
 * intel_pps.c (pps_init_delays_spec(), pps_init_registers(),
 * IDLE_ON_MASK, IDLE_CYCLE_MASK) and intel_display_regs.h (MBUS_CTL,
 * MBUS_JOIN).
 */
#define XE_NATIVE_MBUS_CONTROL		0x4438cU
#define XE_NATIVE_MBUS_JOIN		0x80000000U
#define XE_NATIVE_PIPEDMC_FQ_CONTROL	0x5f078U
#define XE_NATIVE_PIPEDMC_SCAN_LOWER	0x5f120U
#define XE_NATIVE_PIPEDMC_SCAN_UPPER	0x5f124U
#define XE_NATIVE_PIPEDMC_FPQ_CHP	8U
#define XE_NATIVE_PIPEDMC_FPQ_ATOMIC	0x5f0a0U
#define XE_NATIVE_PIPEDMC_INTERRUPT	0x5f190U
#define XE_NATIVE_PIPEDMC_INT_MASK	0x5f194U
#define XE_NATIVE_PIPEDMC_INT_BITS	0x0000000bU
#define XE_NATIVE_PPS_CYCLE_MASK	0x000001f0U
#define XE_NATIVE_PPS_CYCLE_SHIFT	4U
#define XE_NATIVE_PPS_UP_MASK		0x1fff0000U
#define XE_NATIVE_PPS_UP_SHIFT		16U
#define XE_NATIVE_PPS_STATUS_CYCLE	0x08000000U
#define XE_NATIVE_PPS_STATUS_STATE	0x0000000fU
#define XE_NATIVE_PPS_STATE_ON_IDLE	0x00000008U
#define XE_NATIVE_PPS_UNITS_CYCLE	1000U
#define XE_NATIVE_PPS_CYCLE_STEP_MS	100U
#define XE_NATIVE_PPS_T1_T3_MS		210U
#define XE_NATIVE_PPS_T10_MS		500U
#define XE_NATIVE_LINK_LANES		4U
#define XE_NATIVE_FALLBACK_CLOCK_KHZ	540000U
#define XE_NATIVE_DPCD_RATE_COUNT	8U
#define XE_NATIVE_DPCD_RATE_KHZ		20U

/*
 * The panel's cold light, second half: the lanes' count in the sink's lane
 * setting, the bit of the transcoder A's ALPM control that enables it,
 * the blocks of half the display buffer (the pipe's half of a split
 * memory bus: two slices), the wait for the transcoder to run and a
 * millisecond in microseconds.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/
 * intel_psr_regs.h (ALPM_CTL_ALPM_ENABLE), drm_dp_helper.h
 * (DP_LANE_COUNT_MASK, DP_ENHANCED_FRAME_CAP), skl_watermark.c (the slices' 1024 blocks each) and
 * intel_display.c (intel_enable_transcoder()).
 */
#define XE_NATIVE_DPCD_LANE_MASK	0x1fU
#define XE_NATIVE_DPCD_ENHANCED		0x80U
#define XE_NATIVE_ALPM_ENABLE		0x80000000U
#define XE_NATIVE_HALF_BLOCKS		2048U
#define XE_NATIVE_TRANS_START_US	100000U
#define XE_NATIVE_US_PER_MS		1000U
#define XE_NATIVE_SINK_WAKE_MS		300U

/* The bit of an AUX channel's control that asks for its power, and the DPCD the panel's sink is read at. */
#define XE_NATIVE_AUX_POWER_REQUEST	0x00080000U
#define XE_NATIVE_DPCD_CAPS		0x000U
#define XE_NATIVE_DPCD_RATES		0x010U
#define XE_NATIVE_DPCD_LANES		0x101U
#define XE_NATIVE_DPCD_SPREAD		0x107U
#define XE_NATIVE_DPCD_CODING		0x108U
#define XE_NATIVE_DPCD_RATE_SELECT	0x115U
#define XE_NATIVE_DPCD_ALPM		0x116U

/*
 * The native display of one device.
 *
 * Made by drv_xe_native_init() and kept until the device stops.  The
 * flip fields change only under the boot framebuffer display's lease
 * mutex (every presentation, wait and lease change takes it); the frame
 * count only under the count lock.
 */
struct xe_native {
	struct xe_device *device;

	/* The display engine's registers and power, and the DMC's programs with their storage. */
	struct xe_de de;
	struct xe_dmc dmc;
	struct xe_dmc_store store;

	/* The firmware's pipe and plane as read, which the end of a lease restores, and the plane's register offset. */
	struct xe_native_firmware firmware;
	uint32_t plane_offset;

	/* The panel's AUX channel, made at the start for the sink's DPCD, and the display buffer and watermarks the start left (read at its end). */
	struct xe_aux aux;
	struct xe_native_rest rest;

	/* The plane's extent (the panel's when the switch is planned) and the measured refresh. */
	uint32_t width;
	uint32_t height;
	uint32_t refresh_millihz;

	/*
	 * The panel's switch: what the firmware's pipe needs (its decision
	 * and the extent), the window the writes are made in, whether the
	 * pipe is switched now, the first plane's watermark words from
	 * before the switch, the pipe's watermark inputs, and the words of
	 * the switch.  The plane lock keeps the first plane's watermarks,
	 * size and surface to one writer at a time (the switch, its way
	 * back, and the display buffer's split for a second pipe); the
	 * window lock is held, with interrupts off, from the scanline read to
	 * the end of the writes.
	 */
	struct xe_native_panel panel;
	struct xe_native_evade evade;
	struct xe_wm_pipe wm_pipe;

	/*
	 * The window the overlay's plane updates are written in: planned at
	 * the start whatever the panel's decision is, from the same timings.
	 * A vertical total of 0 is no plan (the timings leave no window), so
	 * the overlay plane is not offered (drv_xe_native_planes_pipe()
	 * answers ENODEV).
	 */
	struct xe_native_evade planes_evade;
	unsigned panel_mode;
	uint32_t fw_wm[XE_NATIVE_WM_WORDS];
	uint32_t panel_wm[XE_NATIVE_WM_WORDS];

	/*
	 * Whether the first plane's words a lease gives it are for either
	 * layout (the latest computation of them fit the plane's part; 0:
	 * linear rows alone).  Written under the lease mutex and read without a
	 * lock by drv_xe_native_tile4_scanout().
	 */
	unsigned tile4_wm;
	struct mutex plane_lock;
	struct mutex cursor_lock;
	struct spinlock window_lock;
	unsigned long window_flags;
	uint32_t window_before;
	unsigned crossed_logged;

	/* The pipe's interrupt mask as the firmware left it while the underrun is watched, whether it is watched, and whether the log said it is not. */
	uint32_t fw_mask;
	unsigned observing;
	unsigned irq_logged;

	/* The two buffers, their stride, and the one the plane does not show. */
	struct xe_object buffers[2];
	uint32_t buffer_stride;
	unsigned back;

	/* The surface last armed, whether its latch was seen, and the tick it was seen at. */
	uint32_t armed_surface;
	unsigned armed_latched;
	uint64_t latched_tick;

	/*
	 * The universal plane presentations flip (1 to 5; the first plane
	 * unless the overlay moved the desktop), the plane whose live surface
	 * tells the armed surface latched, and the surface the desktop's plane
	 * shows or is about to show, which a direct frame's slot is kept for
	 * (the armed surface can be another plane's).
	 */
	unsigned desktop_plane;
	unsigned latch_plane;
	uint32_t shown_surface;

	/*
	 * What the overlay's plane updates changed: the planes they turned on
	 * (bit p is plane p; the first plane is always set), the scalers they
	 * turned on (bit i is scaler i), whether any update was made in this
	 * lease, and the first plane's registers from before the first update
	 * (the table's order), which the end of a lease and a failure write
	 * back.
	 */
	unsigned planes_on;
	unsigned scalers_used;
	unsigned planes_changed;
	uint32_t alone[XE_NATIVE_ALONE_WORDS];

	/*
	 * Whether the pipe is still watched for an underrun after a plane
	 * update, and the frame count it began at; the watch ends at the next
	 * operation two frames later, or before another watch begins.
	 */
	unsigned underrun_pending;
	uint32_t underrun_frame;

	/*
	 * What the watch that is pending follows: 0 after a plane update, else
	 * the CD clock (kHz) a change went to, so the log names the cause.
	 */
	uint32_t underrun_cdclk_khz;

	/*
	 * The CD clock's state from the start (cdclk.h): what the firmware
	 * left, whether changes are allowed, and what the registers hold.  It
	 * changes only under the display gate, by the overlay's raise and
	 * settle and the stop's settle.  The floor is decided once at the start:
	 * the base when changes are allowed, else the clock read then.
	 */
	struct xe_cdclk cdclk;
	uint32_t cdclk_floor_khz;

	/*
	 * How many plane updates were written without a window (no line
	 * outside the window was seen in any try), and how many had their
	 * writes cross a vertical blank.  Each is logged at its first.
	 */
	uint64_t planes_unwindowed;
	uint64_t planes_crossed;

	/* The frames scanned out where they lie. */
	struct xe_direct direct;

	/*
	 * The pipe's cursor plane, and whether it is offered.  The cursor
	 * lock serializes every use of the cursor plane: the cursor
	 * operations, the end of a lease and a failure (the flips' failed
	 * flag is set under it, so a cursor operation after the failure
	 * finds the plane gone).  The lease mutex is taken before it; the
	 * plane lock, the window lock and the lease mutex are never taken
	 * under it, and it is never held while a latch is waited for.
	 */
	struct xe_cursor cursor;
	int cursor_ready;

	/* Nonzero once the flips failed for the boot. */
	unsigned failed;

	/*
	 * The panel's refreshes (made once, read-only after), the one the
	 * panel runs now, the refresh of it, whether a change failed (the
	 * list then holds the firmware's alone), whether the firmware runs
	 * the variable refresh timing generator at one fixed refresh, and
	 * whether a change stopped that generator and the end of the lease
	 * has yet to start it again.  All but the list change only under the
	 * boot framebuffer display's lease mutex.
	 */
	struct xe_native_refreshes refreshes;
	unsigned refresh_index;
	uint32_t refresh_now;
	unsigned refresh_dropped;
	int vrr_fixed;
	unsigned vrr_off;

	/*
	 * The panel's power.  lit is nonzero while the pipe, the port and
	 * the panel's power are on (the firmware left them on); a cold
	 * power off clears it.  Written under the lease mutex and the
	 * outputs' mutex; the callers that read it hold one of them.
	 *
	 * pps_on_tick is when the panel's power last came on (the start of
	 * the wait before the light), pps_off_tick when it last went off
	 * (the start of the wait before it may come on again; 0 is long
	 * ago).  oui_written is nonzero while the sink holds the source OUI
	 * the panel's last power on wrote, at oui_tick (the start of the wait
	 * before the light's TCON is written).  All are ticks of
	 * clock_ticks().
	 */
	unsigned lit;
	uint64_t pps_on_tick;
	uint64_t pps_off_tick;
	unsigned oui_written;
	uint64_t oui_tick;

	/*
	 * The panel's power off and sleep.  dark is the set of families
	 * (XE_HOLD_*) a power off or a failed cold light holds, read and
	 * written atomically, each bit written only under its family's lock.
	 * power_on is the power the display power request wants (1 at the
	 * start).  core_cold is set when the display core came up and its
	 * state is to be put back by the wake; core_failed after the core
	 * could not come up.  core_down_ran is set by the core's power down
	 * once it began (and cleared by the power up that follows it), so a
	 * power up after a power down that refused before writing does
	 * nothing.  core_cold and core_down_ran are the core's wraps' and
	 * are written under the display gate; core_failed is written under
	 * the cursor lock.
	 */
	unsigned dark;
	unsigned power_on;
	unsigned core_cold;
	unsigned core_failed;
	unsigned core_down_ran;

	/*
	 * Whether a lease is on (the lease mutex's holder writes it), and the
	 * record a sleep or a power off keeps of the lease while the panel is
	 * held: whether there is a lease, whether the pipe is at the panel's
	 * extent, the refresh, and the frame the plane shows (the surface,
	 * its stride in bytes and format, whether it is Tile4, and which of
	 * the two buffers it is, 2 for none), and the tick the last frame
	 * recorded while held was shown at.
	 */
	unsigned lease;
	unsigned held_lease;
	unsigned held_panel_mode;
	uint32_t held_refresh_millihz;
	unsigned held_frame_valid;
	uint32_t held_surface;
	uint32_t held_stride;
	uint32_t held_format;
	unsigned held_tile4;
	unsigned held_buffer;
	unsigned held_tick_valid;
	uint64_t held_tick;

	/* What the last flip armed on the desktop's plane (arm), for the record. */
	unsigned armed_valid;
	uint32_t armed_stride;
	uint32_t armed_format;
	unsigned armed_tile4;
	unsigned armed_buffer;

	/* The frame count extended to 64 bits, under its lock, and the counter as it was last read. */
	struct spinlock count_lock;
	uint64_t frame_count;
	uint32_t counter_last;

	/* Frames shown each way, and whether the log said which way the last went (1 direct, 2 copied). */
	uint64_t direct_frames;
	uint64_t copied_frames;
	unsigned last_way;
};

/*
 * The first plane's registers a plane update's first change saves and the
 * end of a lease puts back, ahead of the watermark words: its position,
 * size, offset, the three color key words, the chroma upsampler's control
 * and the color control.  Each is added to the first plane's offset.  Read
 * only; the order is the order of struct xe_native's saved words.
 */
static const uint32_t xe_native_alone_registers[XE_NATIVE_ALONE_WM_FIRST] = {
	XE_DE_PLANE_POSITION,
	XE_DE_PLANE_SIZE,
	XE_DE_PLANE_OFFSET,
	XE_DE_PLANE_KEY_VALUE,
	XE_DE_PLANE_KEY_MASK,
	XE_DE_PLANE_KEY_MAX,
	XE_DE_PLANE_CHROMA,
	XE_DE_PLANE_COLOR
};

/*
 * The head pointer registers of pipe A's five flip queues in the pipe DMC (the three plane queues, the general queue
 * and the fast queue), whose clock head pointers lie XE_NATIVE_PIPEDMC_FPQ_CHP above each.
 *
 * It is constant data of the hardware, used by the cold light only.
 */
static const uint32_t xe_native_fpq_head[] = {
	0x5f128U,
	0x5f138U,
	0x5f168U,
	0x5f174U,
	0x5f180U
};

/*
 * The source's side of the panel's link, for one cold light.
 *
 * It lives on the stack of the light's caller for as long as the light
 * lasts: the PHY and the PLL the light made (the training's swing is set
 * through them) and the native display the sink's DPCD is reached by.
 * The training's operations get it as their context.
 */
struct xe_native_link {
	struct xe_native *native;
	struct xe_cx0 phy;
	struct xe_cx0_pll pll;
	unsigned enhanced;
};

static void xe_native_read(struct xe_de *de, unsigned pipe, struct xe_native_firmware *firmware);
static void xe_native_read_more(struct xe_native *native);
static void xe_native_read_rest(struct xe_native *native);
static int xe_native_read_dpcd(struct xe_native *native);
static uint32_t xe_native_dbuf_slice_register(unsigned slice);
static uint32_t xe_native_cursor_wm_register(unsigned word);
static int xe_native_choose(struct xe_device *device, struct xe_de *probe, const struct xe_bootfb_layout *layout, struct xe_firmware_pipe *pipes);
static void xe_native_stop_others(struct xe_native *native, const struct xe_firmware_pipe *pipes);
static int xe_native_core_start(struct xe_native *native);
static int xe_native_measure(struct xe_native *native);
static int xe_native_buffers(struct xe_native *native);
static void xe_native_arm(struct xe_native *native, uint32_t surface, uint32_t stride_bytes, uint32_t format, int tile4);
static int xe_native_wait_latch(struct xe_native *native, uint64_t timeout_ms);
static int xe_native_direct(struct xe_native *native, struct xe_user_object *frame, const struct xe_frame_layout *layout, uint32_t *surface);
static int xe_direct_bind(struct xe_direct *direct, const struct xe_user_object *owner, const struct xe_frame_layout *layout, uint32_t plane_height, struct xe_direct_slot *slot);
static void xe_native_copy(struct xe_native *native, const struct xe_user_object *frame, const struct xe_frame_layout *layout);
static void xe_direct_slot_free(struct xe_direct *direct, struct xe_direct_slot *slot);
static void xe_native_restore(struct xe_native *native);
static void xe_native_restore_plane(struct xe_native *native);
static void xe_native_restore_panel(struct xe_native *native);
static void xe_native_enter_panel(struct xe_native *native);
static int xe_native_either_wm(struct xe_native *native, uint32_t blocks, uint32_t *words);
static int xe_native_lease_wm(struct xe_native *native, uint32_t blocks, uint32_t *words);
static void xe_native_same_wm(struct xe_native *native);
static int xe_native_at_extent(const struct xe_native *native);
static int xe_native_part_either(struct xe_native *native, uint32_t blocks, int at_extent, uint32_t *words);
static int xe_native_untile_shown(struct xe_native *native);
static void xe_native_panel_writes(struct xe_native *native);
static int xe_native_window_enter(struct xe_native *native, const struct xe_native_evade *evade, int active_only);
static int xe_native_window_exit(struct xe_native *native, int say);
static uint32_t xe_native_measure_for(struct xe_native *native, unsigned milliseconds);
static void xe_native_timing_write(struct xe_native *native, const struct xe_native_refresh *entry);
static void xe_native_timing_restore(struct xe_native *native, const struct xe_native_refresh *running);
static int xe_native_vrr_stop(struct xe_native *native);
static void xe_native_vrr_start(struct xe_native *native);
static void xe_native_restore_refresh(struct xe_native *native);
static int xe_native_refresh_find(struct xe_native *native, uint32_t refresh_millihz, unsigned *found);
static int xe_native_refresh_to(struct xe_native *native, unsigned found);
static void xe_native_refresh_fail(struct xe_native *native, const struct xe_native_refresh *target, const struct xe_native_refresh *running, int written, const char *why, uint32_t measured);
static void xe_native_underrun_begin(struct xe_native *native);
static void xe_native_underrun_check(struct xe_native *native, int force);
static int xe_native_cdclk_lowerable(const struct xe_native *native);
static int xe_native_cdclk_change(struct xe_native *native, uint32_t target_khz);
static void xe_native_cdclk_settle(struct xe_native *native);
static void xe_native_planes_back(struct xe_native *native);
static void xe_native_update_write(struct xe_native *native, const struct xe_native_write *writes, unsigned count);
static void xe_native_update_record(struct xe_native *native, const struct xe_native_plane_update *update);
static uint32_t xe_native_plane_at(const struct xe_native *native, unsigned plane);
static void xe_native_underrun_end(struct xe_native *native, const char *what, uint32_t width, uint32_t height, uint32_t level0, uint32_t sagv, uint32_t blocks);
static void xe_native_wait_frames(struct xe_native *native, unsigned frames);
static uint32_t xe_native_plane_blocks(struct xe_native *native);
static uint32_t xe_native_wm_register(unsigned word);
static uint32_t xe_native_scaler_at(const struct xe_native *native, unsigned index);
static void xe_native_keep_source(struct xe_native *native, int decision);
static void xe_native_free_buffers(struct xe_native *native);
static void xe_native_wm_inputs(struct xe_native *native);
static void xe_native_wm_latencies(struct xe_native *native, struct xe_wm_pipe *pipe);
static void xe_native_refresh_levels(struct xe_native *native, unsigned *highest_level, int *sagv_enabled, int *scalers_on);
static void xe_native_log_refreshes(const struct xe_native *native, const struct xe_panel_sink *sink, const struct xe_native_refresh_input *input, const char *dropped);
static const char *xe_native_refresh_why(int why);
static void xe_native_log_panel(const struct xe_native *native);
static const char *xe_native_panel_reason(int decision);
static void xe_native_fail(struct xe_native *native, const char *why);
static void xe_native_way(struct xe_native *native, unsigned way, const char *why);
static uint64_t xe_native_count(struct xe_native *native, int *held);
static uint32_t xe_native_refresh_firmware_millihz(const struct xe_native *native);
static void xe_native_record(struct xe_native *native);
static int xe_native_present_held(struct xe_native *native, struct xe_user_object *frame, const struct xe_frame_layout *layout);
static void xe_native_dark_enter(struct xe_native *native);
static void xe_native_replay(struct xe_native *native);
static void xe_native_power_off(struct xe_native *native);
static int xe_native_power_on(struct xe_native *native);
static void xe_native_demand_lower_locked(struct xe_native *native);
static int xe_native_demand_restore_locked(struct xe_native *native);
static int xe_native_core_restore(struct xe_native *native);
static const char *xe_native_reason(int reason);
static void xe_native_wait_since(uint64_t since, unsigned milliseconds);
static unsigned xe_native_pps_delay_ms(uint32_t word, unsigned fallback_ms);
static uint32_t xe_native_pps_at(const struct xe_native *native);
static void xe_native_pps_choose(struct xe_native *native);
static void xe_native_off_note(int *first_error, int error);
static int xe_native_off_vrr_stop(struct xe_native *native, int *stopped);
static void xe_native_off_vrr_end(struct xe_native *native, int *first_error);
static void xe_native_off_planes(struct xe_native *native);
static int xe_native_off_transcoder(struct xe_native *native);
static void xe_native_off_ddi_function(struct xe_native *native);
static void xe_native_off_scalers(struct xe_native *native);
static int xe_native_off_sink(struct xe_native *native);
static int xe_native_off_pps(struct xe_native *native);
static void xe_native_off_pll(struct xe_native *native);
static void xe_native_off_well(struct xe_native *native);
static void xe_native_off_phy(struct xe_native *native);
static void xe_native_on_dbox(struct xe_native *native);
static void xe_native_on_pipe_dmc(struct xe_native *native);
static uint32_t xe_native_pipedmc_enable(unsigned pipe);
static uint32_t xe_native_pipedmc_bit(const struct xe_native *native);
static unsigned xe_native_pps_cycle_ms(uint32_t control);
static uint32_t xe_native_pps_units(uint32_t units, unsigned fallback_ms);
static int xe_native_on_pps(struct xe_native *native);
static uint32_t xe_native_sink_clock(const struct xe_native *native);
static int xe_native_on_pll(struct xe_native *native, struct xe_native_link *link);
static void xe_native_on_undo(struct xe_native *native, int pll_tried);
static void xe_native_on_sink(struct xe_native *native, struct xe_native_link *link);
static uint32_t xe_native_port_buffer(const struct xe_native *native, unsigned lanes);
static void xe_native_sink_wake(struct xe_native_link *link);
static int xe_native_on_link(struct xe_native *native, struct xe_native_link *link);
static void xe_native_on_timing(struct xe_native *native);
static void xe_native_on_scalers(struct xe_native *native);
static void xe_native_on_color(struct xe_native *native);
static void xe_native_on_buffers(struct xe_native *native);
static void xe_native_on_vrr(struct xe_native *native);
static int xe_native_on_transcoder(struct xe_native *native);
static void xe_native_on_plane(struct xe_native *native);
static void xe_native_dpt_on(struct xe_native *native);
static void xe_native_on_state(struct xe_native *native);
static void xe_native_on_undo_link(struct xe_native *native, unsigned running);
static void xe_native_refresh_firmware(struct xe_native *native);
static int xe_native_link_dpcd(void *context, int write, uint32_t address, uint8_t *data, unsigned count);
static int xe_native_link_pattern(void *context, unsigned pattern);
static int xe_native_link_levels(void *context, const uint8_t *lane_set, unsigned lanes);
static void xe_native_link_delay(void *context, unsigned microseconds);
static uint64_t xe_native_usec_lines(const struct xe_wm_pipe *pipe, uint64_t microseconds);
static int xe_native_timing_matches(const struct gpu_display_timing *timing, uint64_t h_active, uint64_t h_sync_start, uint64_t h_sync_end, uint64_t h_total, uint64_t v_active, uint64_t v_sync_start, uint64_t v_sync_end, uint64_t v_total);
static uint64_t xe_native_vertical_total(const struct gpu_display_timing *timing);
static uint32_t xe_native_blank_lines(uint64_t v_total, uint64_t v_active, uint32_t context_latency);
static int xe_native_refresh_in_range(const struct gpu_edid *edid, uint32_t refresh_millihz);
static int xe_native_refresh_window(const struct xe_native_firmware *firmware, uint32_t vertical, uint32_t pixel_khz, struct xe_native_evade *evade);
static int xe_native_same_timing(const struct gpu_display_timing *first, const struct gpu_display_timing *second);

/*
 * The source's side of the panel's link, for the sink's OUI, its power and
 * the training: the DPCD over the panel's AUX channel, the patterns of
 * transcoder A, the swing of port A's PHY, and sleeps.  The context is a
 * struct xe_native_link.  The table never changes.
 */
static const struct xe_dp_train_ops xe_native_link_ops = {
	xe_native_link_dpcd,
	xe_native_link_pattern,
	xe_native_link_levels,
	xe_native_link_delay
};

/*
 * Reports whether the device's display is to be driven natively: its
 * display version is one the driver flips the plane of, and xe.native=off
 * did not keep the copies.
 */
int
drv_xe_native_wanted(
	const struct xe_device *device)
{
	/* A display version the driver does not drive keeps the copies. */
	if (device->display == NULL || device->display->native == 0U)
		return 0;

	/* xe.native=off keeps the copies on every device. */
	if (device->native_off != 0U)
		return 0;

	/* Succeeded: the display is driven natively. */
	return 1;
}

/*
 * Takes the firmware's display over when the display version is driven
 * natively.
 *
 * The firmware's registers are read and checked first; only then is
 * anything written: the DC states are held off, the lit power wells taken
 * over, the DMC loaded, the refresh measured and the buffers made; the DC
 * states the version allows are let in at the end.  Returns 0 with the
 * native display ready, ENOTSUP for a display version driven by copies or
 * under xe.native=off, ENOENT when no lit pipe is known to be the panel's,
 * EBUSY for a firmware's display that cannot be taken over, EIO when the
 * power, the refresh or the buffers fail, or ENOMEM.
 */
int
drv_xe_native_init(
	struct xe_device *device,
	const struct xe_bootfb_layout *layout)
{
	struct xe_native_firmware firmware;
	struct xe_firmware_pipe pipes[XE_FIRMWARE_PLANES_MAX];
	struct xe_native *native;
	struct xe_memory *memory;
	struct xe_de probe;
	uint32_t unused[XE_NATIVE_WM_WORDS];
	uint32_t pixel_rate;
	int reason;
	int window;
	int error;

	memory = &device->memory;

	/* A native display made already is the answer. */
	if (device->native != NULL)
		return 0;

	/* A display version the driver does not drive, or xe.native=off, keeps the copies. */
	if (!drv_xe_native_wanted(device)) {
		if (device->native_off != 0U)
			kern_logf("xe: display: xe.native=off: the firmware's framebuffer is copied to, not flipped\n");
		return ENOTSUP;
	}

	/*
	 * Reads the firmware's pipe and plane, writing nothing.  The probe
	 * reads registers only; it still needs the version's layout.
	 */
	drv_xe_de_init(&probe, &device->gts[XE_GT_PRIMARY].mmio, NULL);
	drv_xe_de_traits_set(&probe, device->de_power.traits);

	/* Finds the panel's pipe among those the firmware lit, and puts its plane first. */
	error = xe_native_choose(device, &probe, layout, pipes);
	if (error != 0)
		return error;

	xe_native_read(&probe, memory->planes[0].pipe, &firmware);

	/* Decides whether they can be taken over. */
	reason = drv_xe_native_check(&firmware, layout->width, layout->height, memory->planes[0].ggtt_address);
	if (reason != XE_NATIVE_TAKEN) {
		kern_logf("xe: display: the firmware's pipe %c cannot be taken over (%s: control 0x%08x stride 0x%x size 0x%08x source 0x%08x offset 0x%08x psr 0x%08x/0x%08x/0x%08x); the copies stay\n",
		    'A' + (int)firmware.pipe,
		    xe_native_reason(reason),
		    (unsigned)firmware.control,
		    (unsigned)firmware.stride,
		    (unsigned)firmware.size,
		    (unsigned)firmware.source,
		    (unsigned)firmware.offset,
		    (unsigned)firmware.psr1,
		    (unsigned)firmware.psr2,
		    (unsigned)firmware.dp2);
		return EBUSY;
	}

	/* Allocates the native display. */
	native = kern_calloc(1U, sizeof(*native));
	if (native == NULL)
		return ENOMEM;

	/* The firmware's plane, its extent, and the counts. */
	native->device = device;
	native->direct.device = device;
	native->firmware = firmware;
	native->plane_offset = firmware.pipe * XE_DE_PLANE_PIPE_STRIDE;
	native->width = layout->width;
	native->height = layout->height;
	native->armed_surface = firmware.surface & XE_DE_PLANE_SURFACE_MASK;
	native->armed_latched = 1U;
	native->desktop_plane = 1U;
	native->latch_plane = 1U;
	native->shown_surface = firmware.surface & XE_DE_PLANE_SURFACE_MASK;
	native->planes_on = 1U << 1;
	native->lit = 1U;
	native->power_on = 1U;
	native->pps_on_tick = clock_ticks();
	spin_init(&native->count_lock, LOCK_RANK_DEVICE, "xe native frame count");
	(void)mutex_init(&native->plane_lock, LOCK_RANK_DEVICE, "xe native plane");
	(void)mutex_init(&native->cursor_lock, LOCK_RANK_DEVICE, "xe native cursor");
	spin_init(&native->window_lock, LOCK_RANK_DEVICE, "xe native window");

	/* How the firmware's pipe shows frames of the panel's extent. */
	(void)drv_xe_native_panel_plan(&firmware, &native->panel);

	/* The display engine's power and the DMC. */
	error = xe_native_core_start(native);
	if (error != 0) {
		kern_free(native->store.bytes);
		kern_free(native);
		return EIO;
	}

	/* The planes use the display page table from the first write the driver makes to them. */
	xe_native_dpt_on(native);

	/*
	 * The CD clock's state, read while the DC states are held off: the
	 * display gate is named so a clock change and the AUX and GMBUS
	 * transfers of the device never run together.  A state the table does
	 * not describe leaves changes off, and the display goes on without them.
	 */
	drv_xe_de_gate_set(&native->de, &device->display_gate);
	(void)drv_xe_cdclk_init(&native->de, device->display_version.version_x100, &native->cdclk);

	/* The clock the external outputs' modes are limited by, decided once: the base when changes are allowed, else the clock read now. */
	native->cdclk_floor_khz = native->cdclk.cdclk_khz;
	if (native->cdclk.legal != 0U)
		native->cdclk_floor_khz = native->cdclk.base_khz;

	/* Stops the other pipes the firmware lit, before the panel's state is recorded. */
	xe_native_stop_others(native, pipes);

	/* What a cold light writes back, read while the DC states are held off: the wells' and the PHY's, the panel's power sequencers' and the sink's. */
	xe_native_read_more(native);

	/* The refresh from the pipe's frame counter. */
	error = xe_native_measure(native);

	/* The pixel rate the windows are placed from. */
	pixel_rate = 0U;
	if (error == 0)
		pixel_rate = drv_xe_wm_pixel_rate(native->refresh_millihz, (firmware.horizontal >> 16) + 1U, (firmware.vertical >> 16) + 1U);

	/* The window the overlay's plane updates are written in; timings that leave none leave the overlay plane unoffered, since a plane written without one tears and arms in parts. */
	if (error == 0) {
		window = drv_xe_native_evade_plan(&firmware, pixel_rate, &native->planes_evade);
		if (window != 0) {
			native->planes_evade.vtotal = 0U;
			kern_logf("xe: display: no window for plane updates; the overlay plane is not offered\n");
		}
	}

	/* The window the switch writes in, placed from the pixel rate; timings that leave none keep the firmware's source. */
	if (error == 0 && native->panel.decision == XE_PANEL_SWITCH) {
		window = drv_xe_native_evade_plan(&firmware, pixel_rate, &native->evade);
		if (window != 0)
			xe_native_keep_source(native, XE_PANEL_NO_WINDOW);
	}

	/* The extent frames are shown at, and the two buffers of it; without memory for them the firmware's source stays. */
	if (error == 0) {
		if (native->panel.decision == XE_PANEL_SWITCH) {
			native->width = native->panel.width;
			native->height = native->panel.height;
		}
		error = xe_native_buffers(native);
		if (error != 0 && native->panel.decision == XE_PANEL_SWITCH) {
			xe_native_free_buffers(native);
			xe_native_keep_source(native, XE_PANEL_NO_MEMORY);
			error = xe_native_buffers(native);
		}
	}
	if (error != 0) {
		/* Nobody is left to tell the DMC what the display needs, as after a stop: the DC states stay off. */
		drv_xe_de_dc_off_get(&native->de, XE_DC_GONE);
		drv_xe_de_dc_off_put(&native->de, XE_DC_START);
		drv_xe_object_destroy(device, &native->buffers[0]);
		drv_xe_object_destroy(device, &native->buffers[1]);
		kern_free(native->store.bytes);
		kern_free(native);
		return EIO;
	}

	/* The cursor plane, when the display buffer has a part for it; without it the cursor is drawn into the frames. */
	error = drv_xe_cursor_init(&native->cursor, device, &native->de, native->plane_offset, native->width, native->height, native->refresh_millihz, firmware.horizontal, firmware.vertical);
	if (error == 0)
		native->cursor_ready = 1;

	/* What the first plane's watermarks are computed from: the panel's switch and the overlay's planes (drv_xe_native_planes_pipe()) both need it. */
	xe_native_wm_inputs(native);

	/* The switch needs the first plane's part (less the cursor's) to hold the panel's watermarks (for either layout when they fit, else for linear rows); if not, the firmware's source stays. */
	if (native->panel.decision == XE_PANEL_SWITCH) {
		error = xe_native_lease_wm(native, xe_native_plane_blocks(native), native->panel_wm);
		if (error != 0) {
			xe_native_free_buffers(native);
			xe_native_keep_source(native, XE_PANEL_NO_ROOM);
			error = xe_native_buffers(native);
			native->cursor.pipe_width = native->width;
			native->cursor.pipe_height = native->height;
			if (error != 0) {
				if (native->cursor_ready)
					drv_xe_cursor_fini(&native->cursor);
				drv_xe_de_dc_off_get(&native->de, XE_DC_GONE);
				drv_xe_de_dc_off_put(&native->de, XE_DC_START);
				drv_xe_object_destroy(device, &native->buffers[0]);
				drv_xe_object_destroy(device, &native->buffers[1]);
				kern_free(native->store.bytes);
				kern_free(native);
				return EIO;
			}
		}
	}

	/* The firmware's own source keeps its words until a lease; what the lease will give is worked out now, for the answer drv_xe_native_tile4_scanout() gives before one. */
	if (native->panel.decision == XE_PANEL_SAME)
		(void)xe_native_either_wm(native, xe_native_plane_blocks(native), unused);

	/* The display buffer and the watermarks as the start leaves them, after the cursor's part was planned: what the cold light writes back. */
	xe_native_read_rest(native);

	/* The DC states the version allows may come in now. */
	drv_xe_de_dc_off_put(&native->de, XE_DC_START);

	/* The device has the native display from here on. */
	device->native = native;

	kern_logf("xe: display: pipe %c taken over natively: %ux%u at %u mHz, DMC %s (version 0x%08x), power wells 0x%x, DC 0x%x; presentations are flipped\n",
	    'A' + (int)firmware.pipe,
	    native->width,
	    native->height,
	    native->refresh_millihz,
	    (native->dmc.loaded != 0) ? "loaded" : "not loaded",
	    (unsigned)native->dmc.version,
	    (unsigned)native->de.power->wells_taken,
	    (unsigned)native->de.power->dc_enabled);
	xe_native_log_panel(native);

	/* Succeeded: presentations flip from here on. */
	return 0;
}

/*
 * Reports nonzero while the native display flips the presentations.
 */
int
drv_xe_native_ready(
	const struct xe_device *device)
{
	/* Without the native display, or after its flips failed, no. */
	if (device->native == NULL || device->native->failed != 0U)
		return 0;

	/* Succeeded: the flips go on. */
	return 1;
}

/*
 * Reports whether the panel's first plane scans a Tile4 frame out where it
 * lies on watermarks made for it: the native display flips, and the words
 * the lease gives the plane were last made for either layout and fit its
 * part (native.h).
 */
bool
drv_xe_native_tile4_scanout(
	struct xe_device *device)
{
	/* Without the native display, or after its flips failed, no. */
	if (!drv_xe_native_ready(device))
		return false;

	/* The latest computation's answer. */
	return __atomic_load_n(&device->native->tile4_wm, __ATOMIC_RELAXED) != 0U;
}

/*
 * Reports the display engine the native display took over, which the
 * external outputs drive too (its DC states and wake lock are counted
 * for both), or NULL without the native display.
 */
struct xe_de *
drv_xe_native_de(
	struct xe_device *device)
{
	/* Without the native display, no display engine is driven. */
	if (device->native == NULL)
		return NULL;

	/* Succeeded: the native display's engine. */
	return &device->native->de;
}

/*
 * Reports the extent the panel shows the lease holder's frames at: the
 * panel's own when the switch is planned, else the firmware's.
 */
void
drv_xe_native_extent(
	const struct xe_device *device,
	uint32_t *width,
	uint32_t *height)
{
	/* Without the native display, or after its flips failed, none. */
	if (device->native == NULL || device->native->failed != 0U) {
		*width = 0U;
		*height = 0U;
		return;
	}

	/* Succeeded: the plane's extent. */
	*width = device->native->width;
	*height = device->native->height;
}

/*
 * Holds the first plane of the panel's pipe: its watermarks, size and
 * surface are written by the holder alone.
 */
void
drv_xe_native_plane_hold(
	struct xe_device *device)
{
	/* Without the native display nothing is written by the driver. */
	if (device->native == NULL)
		return;

	/* One holder at a time. */
	mutex_lock(&device->native->plane_lock);
}

/*
 * Lets the first plane of the panel's pipe go.
 */
void
drv_xe_native_plane_release(
	struct xe_device *device)
{
	/* Without the native display nothing was held. */
	if (device->native == NULL)
		return;

	/* The next holder may write. */
	mutex_unlock(&device->native->plane_lock);
}

/*
 * Readies the first plane for the display buffer's split (native.h).  The
 * part is planned as drv_xe_pipe_dbuf_begin() plans it, from the same
 * registers, which nothing writes until the split: the caller holds the
 * lease mutex, so no lease start, presentation or plane update runs, and
 * the cold light and the external outputs' split take the outputs' mutex.
 */
int
drv_xe_native_split_words(
	struct xe_device *device,
	uint32_t *words)
{
	struct xe_native *native;
	struct xe_dbuf_split split;
	uint32_t blocks;

	/* Without flips, or with the panel held or dark, the split fits the words the plane has. */
	native = device->native;
	if (native == NULL || native->failed != 0U || native->core_failed != 0U)
		return 0;
	if (native->lit == 0U || drv_xe_display_held(device, XE_HOLD_PANEL))
		return 0;

	/* The split moves pipe A's planes alone, and only when the bus is joined. */
	if (native->firmware.pipe != 0U)
		return 0;
	if ((drv_xe_de_read(&native->de, XE_NATIVE_MBUS_CONTROL) & XE_NATIVE_MBUS_JOIN) == 0U)
		return 0;

	/* The part the split plans for the first plane; planes that do not fit are the split's refusal. */
	kern_memset(&split, 0, sizeof(split));
	split.plane_before = drv_xe_de_read(&native->de, XE_DE_PLANE_BUFFER);
	split.cursor_before = drv_xe_de_read(&native->de, XE_DE_CURSOR_BUFFER);
	if (drv_xe_pipe_split_plan(&split, XE_NATIVE_HALF_BLOCKS) != 0)
		return 0;
	blocks = ((split.plane_after & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT) + 1U - (split.plane_after & XE_DE_BUFFER_START_MASK);

	/* The words for either layout, when they fit the half and the plane shows frames at their extent. */
	if (xe_native_part_either(native, blocks, xe_native_at_extent(native), words))
		return 1;

	/* The split writes words for linear rows: a Tile4 frame the plane shows goes to a copy first, on the words it has (a copy that does not latch fails the flips). */
	(void)xe_native_untile_shown(native);

	/* Succeeded: the split fits the plane's words. */
	return 0;
}

/*
 * Reports the refresh the panel runs at: the listed refresh it was last
 * changed to when the panel has a list, else the one measured at the
 * start.
 */
uint32_t
drv_xe_native_refresh_millihz(
	const struct xe_device *device)
{
	/* With a list, the refresh the panel runs now. */
	if (device->native->refreshes.count >= 1U)
		return device->native->refresh_now;

	/* Succeeded: the measured refresh. */
	return device->native->refresh_millihz;
}

/*
 * Makes the panel's list of refreshes from its sink and the firmware's
 * registers.
 *
 * With the token of the boot command line no list is made and the sink is
 * not looked at.  Otherwise the sink's EDID is decoded, the watermark
 * inputs are read, and the list is decided and logged; a list whose
 * firmware refresh is far from the measured one is dropped.
 */
void
drv_xe_native_refresh_init(
	struct xe_device *device,
	const struct xe_panel_sink *sink)
{
	struct xe_native_refresh_input input;
	struct xe_native_refreshes *list;
	struct xe_native *native;
	struct gpu_edid *edid;
	const char *line;
	const char *dropped;
	uint32_t difference;
	uint32_t listed;
	int token;
	int error;

	native = device->native;

	/* Without the native display, or after its flips failed, there is no panel to list. */
	if (native == NULL || native->failed != 0U)
		return;

	/* Starts with no list, the firmware's refresh the one the panel runs. */
	list = &native->refreshes;
	kern_memset(list, 0, sizeof(*list));
	native->refresh_index = 0U;
	native->refresh_now = 0U;
	native->refresh_dropped = 0U;
	native->vrr_fixed = 0;
	native->vrr_off = 0U;

	/* The boot command line may keep the list unmade. */
	line = kern_boot_handoff("boot.command-line");
	token = 0;
	if (line != NULL)
		token = kern_boot_parameters_token_present(line, XE_NATIVE_SAFE_TOKEN);
	if (token) {
		list->why = XE_REFRESH_SAFE;
		kern_logf("xe: display: xe.safe=1 (a temporary development switch): the panel's refresh stays the firmware's (%u mHz)\n",
		    (unsigned)native->refresh_millihz);
		return;
	}

	/* The sink's EDID with its DisplayID timings; one that cannot be read or decoded is none. */
	edid = NULL;
	if (sink != NULL && sink->edid_length >= 128U) {
		edid = kern_malloc(sizeof(*edid));
		if (edid != NULL) {
			error = gpu_edid_decode(sink->edid, sink->edid_length, edid);
			if (error != 0) {
				kern_free(edid);
				edid = NULL;
			}
		}
	}

	/* What the list is decided from. */
	kern_memset(&input, 0, sizeof(input));
	input.firmware = &native->firmware;
	input.edid = edid;
	input.msa_ignored = 0;
	if (sink != NULL && sink->dpcd_error == 0 && (sink->port_count & XE_NATIVE_MSA_IGNORED) != 0U)
		input.msa_ignored = 1;
	xe_native_wm_latencies(native, &input.wm);
	input.plane_width = native->width;
	xe_native_refresh_levels(native, &input.highest_level, &input.sagv_enabled, &input.scalers_on);

	/* Decides the list. */
	(void)drv_xe_native_refresh_list(&input, list);
	native->refresh_index = list->firmware;
	native->vrr_fixed = drv_xe_native_vrr_fixed(&native->firmware);

	/* With the firmware's timing found, the refresh it runs; a measure far from it drops the list. */
	dropped = NULL;
	if (list->count >= 1U) {
		listed = list->modes[list->firmware].refresh_millihz;
		native->refresh_now = listed;
		if (native->refresh_millihz > listed)
			difference = native->refresh_millihz - listed;
		else
			difference = listed - native->refresh_millihz;
		if (difference > listed / 4U) {
			list->count = 0U;
			native->refresh_now = 0U;
			dropped = "the measured refresh differs";
		}
	}

	/* Says what was decided, and from what. */
	xe_native_log_refreshes(native, sink, &input, dropped);

	/* The EDID is not kept. */
	if (edid != NULL)
		kern_free(edid);
}

/*
 * Reports how many refreshes the panel's display lists.
 */
unsigned
drv_xe_native_refresh_count(
	const struct xe_device *device)
{
	/* Without the native display, no list. */
	if (device->native == NULL)
		return 0U;

	/* A change that failed left the firmware's refresh alone. */
	if (device->native->refresh_dropped != 0U)
		return 1U;

	/* Succeeded: the list's count. */
	return device->native->refreshes.count;
}

/*
 * Reports one refresh of the panel's list.
 */
uint32_t
drv_xe_native_refresh_at(
	const struct xe_device *device,
	unsigned index)
{
	const struct xe_native *native;

	native = device->native;

	/* Without the native display, or past the list, none. */
	if (index >= drv_xe_native_refresh_count(device))
		return 0U;

	/* After a failed change the firmware's refresh alone is listed. */
	if (native->refresh_dropped != 0U)
		return native->refreshes.modes[native->refreshes.firmware].refresh_millihz;

	/* Succeeded: the listed refresh. */
	return native->refreshes.modes[index].refresh_millihz;
}

/*
 * Changes the panel to a listed refresh before a frame is shown.
 *
 * A variable refresh timing generator the firmware runs at one fixed
 * refresh is stopped first (once in a lease), then the transcoder's
 * vertical sync, blank and total are written in an active line before the
 * undelayed vertical blank, two frames are waited for, and the refresh is
 * measured.  A change that does not take puts the firmware's timing back
 * and leaves its refresh the only one listed until the next boot.
 */
int
drv_xe_native_refresh_set(
	struct xe_device *device,
	uint32_t refresh_millihz)
{
	struct xe_native *native;
	unsigned found;
	int held;
	int error;

	native = device->native;

	/* After the display core failed nothing can be written. */
	if (native != NULL && native->core_failed != 0U)
		return EIO;

	/* Without the native display, or after its flips failed, there is nothing to change. */
	if (native == NULL || native->failed != 0U)
		return ENODEV;

	/* A watch after a plane update ends before this change's watch begins; a held panel has none to end. */
	held = drv_xe_display_held(device, XE_HOLD_PANEL);
	if (!held)
		xe_native_underrun_check(native, 1);

	/* Fewer than two refreshes listed, or a change that failed earlier, or no such refresh, leave nothing to change to. */
	error = xe_native_refresh_find(native, refresh_millihz, &found);
	if (error != 0)
		return error;

	/* A held panel keeps the refresh to be put back and writes nothing. */
	if (held) {
		native->held_refresh_millihz = native->refreshes.modes[found].refresh_millihz;
		return 0;
	}

	/* Succeeded or not, the change is made. */
	return xe_native_refresh_to(native, found);
}

/*
 * Finds the listed refresh that is the rate asked for.  Returns 0 with its
 * index, or EINVAL when fewer than two are listed, a change failed
 * earlier, or none is that rate.
 */
static int
xe_native_refresh_find(
	struct xe_native *native,
	uint32_t refresh_millihz,
	unsigned *found)
{
	unsigned count;
	unsigned index;

	/* Fewer than two refreshes listed, or a change that failed earlier, leave nothing to change to. */
	count = native->refreshes.count;
	if (count < 2U || native->refresh_dropped != 0U)
		return EINVAL;

	/* The listed refresh that is the rate asked for. */
	for (index = 0U; index < count; index++) {
		if (gpu_display_timing_same_rate(native->refreshes.modes[index].refresh_millihz, refresh_millihz)) {
			*found = index;
			return 0;
		}
	}

	/* None is. */
	return EINVAL;
}

/*
 * Changes the panel to a listed refresh (the index of the list), with the
 * panel's registers written.  Returns 0, or ESTALE for a change that did
 * not take (the firmware's timing is back and its refresh the only one
 * listed).
 */
static int
xe_native_refresh_to(
	struct xe_native *native,
	unsigned found)
{
	const struct xe_native_refresh *target;
	const struct xe_native_refresh *running;
	char what[48];
	uint32_t measured;
	uint32_t difference;
	int crossed;
	int error;

	/* The refresh the panel runs already needs nothing written. */
	if (found == native->refresh_index)
		return 0;

	/* What the panel runs now and what it is changed to; the change is watched for an underrun. */
	target = &native->refreshes.modes[found];
	running = &native->refreshes.modes[native->refresh_index];
	xe_native_underrun_begin(native);

	/* A variable refresh timing generator at one fixed refresh is stopped before the first change, outside any window. */
	if (native->vrr_fixed != 0 && native->vrr_off == 0U) {
		error = xe_native_vrr_stop(native);
		if (error != 0) {
			xe_native_refresh_fail(native, target, running, 0, "the variable refresh timing generator did not stop", 0U);
			return ESTALE;
		}
	}

	/* The writes are made in an active line before the undelayed vertical blank; without one nothing is written. */
	error = xe_native_window_enter(native, &running->timing_evade, 1);
	if (error != 0) {
		xe_native_refresh_fail(native, target, running, 0, "no window", 0U);
		return ESTALE;
	}
	xe_native_timing_write(native, target);
	crossed = xe_native_window_exit(native, 0);
	if (crossed != 0)
		kern_logf("xe: display: the refresh change to %u mHz crossed a vertical blank\n", (unsigned)target->refresh_millihz);

	/* The total takes effect at the end of the frame it was written in; two frames are waited for, and the refresh measured. */
	xe_native_wait_frames(native, 2U);
	measured = xe_native_measure_for(native, XE_NATIVE_REFRESH_MEASURE_MS);

	/* A measure off by more than an eighth of the refresh is a change that did not take. */
	if (measured > target->refresh_millihz)
		difference = measured - target->refresh_millihz;
	else
		difference = target->refresh_millihz - measured;
	if (difference > target->refresh_millihz / 8U) {
		xe_native_refresh_fail(native, target, target, 1, "the refresh did not change", measured);
		return ESTALE;
	}

	/* The panel runs the refresh; a switch's window follows the frame's new length. */
	native->refresh_index = found;
	native->refresh_now = target->refresh_millihz;
	if (native->evade.vtotal != 0U)
		native->evade.vtotal = (target->vertical >> 16) + 1U;
	if (native->planes_evade.vtotal != 0U)
		native->planes_evade.vtotal = (target->vertical >> 16) + 1U;

	/* Two frames of the new refresh are watched. */
	kern_snprintf(what, sizeof(what), "refresh change to %u mHz of", (unsigned)target->refresh_millihz);
	xe_native_underrun_end(native, what, native->width, native->height, drv_xe_de_read(&native->de, XE_DE_PLANE_WM + native->plane_offset),
	    drv_xe_de_read(&native->de, XE_DE_PLANE_WM_SAGV + native->plane_offset), xe_native_plane_blocks(native));
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: the panel runs at %u mHz (measured %u mHz)\n", (unsigned)target->refresh_millihz, (unsigned)measured);

	/* Succeeded: the panel runs the refresh. */
	return 0;
}

/*
 * Starts a lease: both buffers are cleared to black and written back, so
 * a frame smaller than the plane leaves black around it; when the panel's
 * switch is planned the pipe goes to the panel's extent showing a black
 * buffer.
 */
void
drv_xe_native_lease_start(
	struct xe_device *device)
{
	struct xe_native *native;
	unsigned index;
	int held;

	native = device->native;

	/* After the display core failed nothing is written; the lease is the bootfb display's. */
	if (native->core_failed != 0U)
		return;

	/* A held panel only keeps what the lease needs when it is lit again, and clears the memory of its buffers. */
	held = drv_xe_display_held(device, XE_HOLD_PANEL);
	if (!held) {
		/* A watch after a plane update ends before the switch's watch begins. */
		xe_native_underrun_check(native, 1);
	}

	/* Clears each buffer and writes its lines back. */
	for (index = 0U; index < 2U; index++) {
		kern_memset(native->buffers[index].buffer.address, 0, (size_t)native->buffers[index].bytes);
		drv_xe_cpu_flush(native->buffers[index].buffer.address, (size_t)native->buffers[index].bytes);
	}

	/* The lease is on from here. */
	native->lease = 1U;

	/* A held panel keeps the lease as the pipe it starts from: the panel's extent when that is planned, the firmware's refresh and no frame. */
	if (held) {
		native->held_lease = 1U;
		native->held_panel_mode = 0U;
		if (native->panel.decision == XE_PANEL_SWITCH)
			native->held_panel_mode = 1U;
		native->held_refresh_millihz = xe_native_refresh_firmware_millihz(native);
		native->held_frame_valid = 0U;
		native->held_tick_valid = 0U;
		return;
	}

	/* The pipe goes to the panel's extent when that is planned and not done. */
	if (native->failed == 0U && native->panel.decision == XE_PANEL_SWITCH && native->panel_mode == 0U)
		xe_native_enter_panel(native);

	/* The firmware's own source gets the lease's watermarks, which the first frame's surface arms. */
	if (native->failed == 0U && native->panel.decision == XE_PANEL_SAME)
		xe_native_same_wm(native);
}

/*
 * Shows a frame by flipping the plane (see the head of the file).
 */
int
drv_xe_native_present(
	struct xe_device *device,
	struct xe_user_object *frame,
	const struct gpu_display_present *request,
	const struct xe_frame_layout *layout)
{
	struct xe_native *native;
	uint32_t surface;
	int error;

	native = device->native;

	/* After the display core or the flips failed the caller copies. */
	if (native->core_failed != 0U || native->failed != 0U)
		return EIO;

	/* A held panel shows nothing: the frame is copied into the buffer the plane does not show, to be shown when the panel is lit again. */
	if (drv_xe_display_held(device, XE_HOLD_PANEL))
		return xe_native_present_held(native, frame, layout);

	/* A plane update's watch ends once two frames have passed. */
	xe_native_underrun_check(native, 0);

	/* The flip before has latched, so the buffer it left is free. */
	error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
	if (error != 0) {
		xe_native_fail(native, "a flip did not latch");
		return EIO;
	}

	/* A shared frame the plane reads where it lies is scanned out directly; a Tile4 one only on watermarks made for either layout, else it is copied. */
	if ((request->flags & GPU_DISPLAY_PRESENT_BLOB) != 0U && (layout->tile4 == 0 || native->tile4_wm != 0U)) {
		error = xe_native_direct(native, frame, layout, &surface);
		if (error == 0) {
			xe_native_arm(native, surface, layout->stride, layout->format, layout->tile4);
			native->direct_frames++;

			/* The session takes the frame shown before back once this returns: waits for the latch. */
			error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
			if (error != 0) {
				xe_native_fail(native, "a direct flip did not latch");
				return EIO;
			}

			/* Succeeded: the frame is on the screen. */
			return 0;
		}
	}

	/* Any other frame is copied into the buffer the plane does not show and flipped to. */
	xe_native_copy(native, frame, layout);
	xe_native_arm(native, (uint32_t)native->buffers[native->back].ggtt_address, native->buffer_stride, layout->format, 0);
	native->back ^= 1U;
	native->copied_frames++;

	/* Succeeded: the flip is armed for the next vertical blank. */
	return 0;
}

/*
 * Waits until the newest flip has latched.
 */
int
drv_xe_native_wait(
	struct xe_device *device,
	uint64_t timeout_ns,
	uint64_t *latched_tick)
{
	struct xe_native *native;
	uint64_t timeout_ms;
	int error;

	native = device->native;

	/* After the display core or the flips failed the caller answers by itself. */
	if (native->core_failed != 0U || native->failed != 0U)
		return EIO;

	/* A held panel has nothing to wait for: the last frame recorded while it was held, or the last flip, is the answer. */
	if (drv_xe_display_held(device, XE_HOLD_PANEL)) {
		*latched_tick = native->latched_tick;
		if (native->held_tick_valid != 0U)
			*latched_tick = native->held_tick;
		return 0;
	}

	/* A plane update's watch ends once two frames have passed. */
	xe_native_underrun_check(native, 0);

	/* Waits at most the caller's time, cut to the latch limit. */
	timeout_ms = timeout_ns / 1000000U;
	if (timeout_ms > XE_NATIVE_LATCH_MS)
		timeout_ms = XE_NATIVE_LATCH_MS;
	error = xe_native_wait_latch(native, timeout_ms);
	if (error != 0) {
		/* A flip that never latches fails the flips; a shorter wait only times out. */
		if (timeout_ms >= XE_NATIVE_LATCH_MS) {
			xe_native_fail(native, "a flip did not latch");
			return EIO;
		}

		return ETIMEDOUT;
	}

	/* Succeeded: the newest flip is on the screen. */
	*latched_tick = native->latched_tick;
	return 0;
}

/*
 * Reports the pipe as the overlay's plan of the planes needs it (native.h
 * says what each field is).  Beyond the header's ENODEV (no native display,
 * flips failed) the overlay plane is not offered, and the answer is ENODEV
 * too, when the firmware's pipe is not pipe A (the plane registers the
 * overlay writes are pipe A's), when the pipe has no cursor plane (the
 * universal planes' blocks end where the cursor's start), or when the
 * timings leave no window to write the planes in.
 */
int
drv_xe_native_planes_pipe(
	struct xe_device *device,
	struct xe_planes_pipe *pipe)
{
	struct xe_native *native;
	uint32_t plane_buffer;
	uint32_t cursor_buffer;
	unsigned index;

	/* Nothing is reported unless it is offered. */
	kern_memset(pipe, 0, sizeof(*pipe));
	native = device->native;
	if (native == NULL || native->failed != 0U)
		return ENODEV;
	if (native->firmware.pipe != 0U || !native->cursor_ready || native->planes_evade.vtotal == 0U)
		return ENODEV;

	/* The watermark inputs and the extent frames are shown at. */
	pipe->wm = native->wm_pipe;
	pipe->width = native->width;
	pipe->height = native->height;

	/*
	 * The blocks the universal planes share: from the first plane's start
	 * to the cursor's start, as the registers hold them now (the cursor's
	 * part follows the planes' range, and the first plane's end is not
	 * where the range ends once other planes have parts).
	 */
	plane_buffer = drv_xe_de_read(&native->de, XE_DE_PLANE_BUFFER + native->plane_offset);
	cursor_buffer = drv_xe_de_read(&native->de, XE_DE_CURSOR_BUFFER + native->plane_offset);
	pipe->ddb_start = plane_buffer & XE_DE_BUFFER_START_MASK;
	pipe->ddb_end = cursor_buffer & XE_DE_BUFFER_START_MASK;
	if (pipe->ddb_end <= pipe->ddb_start) {
		kern_logf("xe: display: the planes' blocks are empty (plane 0x%08x, cursor 0x%08x); the overlay plane is not offered\n",
		    (unsigned)plane_buffer,
		    (unsigned)cursor_buffer);
		kern_memset(pipe, 0, sizeof(*pipe));
		return ENODEV;
	}

	/* A scaler the firmware left off, or the panel's switch turned off, is free; the overlay's own use of one is not seen here. */
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		if ((native->firmware.scaler_control[index] & XE_DE_SCALER_ENABLE) == 0U ||
		    (native->panel_mode != 0U && (native->panel.scalers & (1U << index)) != 0U))
			pipe->scalers_free |= 1U << index;
	}

	/*
	 * The CD clock is not known to the native display (0).  Isochronous
	 * priority control is what the firmware left in the display arbiter's
	 * second control; Linux computes the transition watermarks only when
	 * it is on.
	 *
	 * Values referenced: Linux 6.18.67
	 * drivers/gpu/drm/i915/display/intel_display_regs.h (DISP_ARB_CTL2,
	 * DISP_IPC_ENABLE) and skl_watermark.c (skl_watermark_ipc_enabled()).
	 */
	pipe->cdclk_khz = 0U;
	pipe->ipc = (drv_xe_de_read(&native->de, XE_DE_ARB_CONTROL2) & XE_DE_IPC_ENABLE) != 0U;

	/* Succeeded: the pipe is reported. */
	return 0;
}

/*
 * Reports the highest CD clock a plan may count on (native.h).
 */
uint32_t
drv_xe_native_cdclk_ceiling(
	struct xe_device *device)
{
	struct xe_native *native;
	uint32_t ceiling;

	/* Without the native display nothing is known, and a plan checks nothing. */
	native = device->native;
	if (native == NULL)
		return 0U;

	/* The table's highest while rises are allowed, else the clock running. */
	ceiling = drv_xe_cdclk_ceiling(&native->cdclk);

	/* Succeeded: the highest clock a plan may count on. */
	return ceiling;
}

/*
 * Raises the CD clock for a plan's need (native.h).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c
 * (intel_set_cdclk_pre_plane_update(): the clock rises before the planes
 * that need it are written).
 */
int
drv_xe_native_cdclk_raise(
	struct xe_device *device,
	uint32_t need_khz)
{
	struct xe_native *native;
	uint32_t from_khz;
	uint32_t wanted_khz;
	uint32_t target_khz;
	uint32_t ceiling;
	int error;

	/* Without the native display, or after its failure, nothing is raised. */
	native = device->native;
	if (native == NULL)
		return ENOSPC;
	if (native->failed != 0U)
		return ENOSPC;

	/* A clock that could not be read is not checked: the plan counted on nothing, so nothing is asked of it. */
	ceiling = drv_xe_cdclk_ceiling(&native->cdclk);
	if (ceiling == 0U)
		return 0;

	/* A clock that already carries the planes needs no change, whether or not changes are allowed. */
	if (need_khz <= native->cdclk.cdclk_khz)
		return 0;

	/* The lowest row of the table that is at least the base and the need; none is that high. */
	wanted_khz = need_khz;
	if (native->cdclk.base_khz > wanted_khz)
		wanted_khz = native->cdclk.base_khz;
	target_khz = drv_xe_cdclk_lowest(native->cdclk.traits, wanted_khz);
	if (target_khz == 0U)
		return ENOSPC;

	/* Changes that are not allowed, or rises stopped after a failure, cannot carry the need. */
	if (native->cdclk.legal == 0U)
		return ENOSPC;
	if (native->cdclk.rise_off != 0U)
		return ENOSPC;

	/* Changes the clock and says what came of it. */
	from_khz = native->cdclk.cdclk_khz;
	error = xe_native_cdclk_change(native, target_khz);
	if (error != 0) {
		kern_logf("xe: display: XXX the CD clock was not raised to %u kHz (error %d); it runs at %u kHz\n",
		    (unsigned)target_khz,
		    error,
		    (unsigned)native->cdclk.cdclk_khz);
		return error;
	}

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: display: CD clock raised %u -> %u kHz (the planes need %u kHz)\n",
			(unsigned)from_khz,
			(unsigned)target_khz,
			(unsigned)need_khz);

	/* Succeeded: the clock carries the planes. */
	return 0;
}

/*
 * Reports whether the CD clock runs above the base and can be lowered (native.h).
 */
int
drv_xe_native_cdclk_raised(
	const struct xe_device *device)
{
	struct xe_native *native;
	int lowerable;

	/* Without the native display the clock is never raised. */
	native = device->native;
	if (native == NULL)
		return 0;

	/* Above the base, allowed to go back, and the display not failed. */
	lowerable = xe_native_cdclk_lowerable(native);

	/* Succeeded: whether the clock can be lowered. */
	return lowerable;
}

/*
 * Lowers the CD clock to the base (native.h).
 */
void
drv_xe_native_cdclk_settle(
	struct xe_device *device)
{
	struct xe_native *native;

	/* Without the native display there is no clock to lower. */
	native = device->native;
	if (native == NULL)
		return;

	/* Lowers it when it is raised. */
	xe_native_cdclk_settle(native);
}

/*
 * Reports the CD clock the external outputs' modes are limited by (native.h).
 */
uint32_t
drv_xe_native_cdclk_floor(
	struct xe_device *device)
{
	struct xe_native *native;

	/* Without the native display no clock is known. */
	native = device->native;
	if (native == NULL)
		return 0U;

	/* Succeeded: the floor decided at the start. */
	return native->cdclk_floor_khz;
}

/*
 * Makes a commit's primary frame ready as a presentation would show it,
 * without arming the plane (native.h says what is returned).  The caller
 * holds the lease mutex and the overlay's lock.
 */
int
drv_xe_native_desktop_surface(
	struct xe_device *device,
	struct xe_user_object *frame,
	const struct xe_frame_layout *layout,
	int blob,
	struct xe_native_desktop *desktop)
{
	struct xe_native *native;
	uint32_t surface;
	int error;

	native = device->native;

	/* Without the native display, or after a failure, there is no plane to prepare for. */
	if (native == NULL || native->failed != 0U)
		return EIO;

	/* A plane update's watch ends once two frames have passed. */
	xe_native_underrun_check(native, 0);

	/* The flip or update before has latched, so the buffer it left is free. */
	error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
	if (error != 0) {
		xe_native_fail(native, "a flip did not latch");
		return EIO;
	}

	/* A shared frame the plane reads where it lies needs no copy. */
	if (blob != 0) {
		error = xe_native_direct(native, frame, layout, &surface);
		if (error == 0) {
			desktop->surface = surface;
			desktop->stride = layout->stride;
			desktop->format = layout->format;
			desktop->tile4 = layout->tile4;
			native->direct_frames++;

			/* Succeeded: the frame is bound for the plane. */
			return 0;
		}
	}

	/* Any other frame is copied into the buffer the plane does not show. */
	xe_native_copy(native, frame, layout);
	desktop->surface = (uint32_t)native->buffers[native->back].ggtt_address;
	desktop->stride = native->buffer_stride;
	desktop->format = layout->format;
	desktop->tile4 = 0;
	native->back ^= 1U;
	native->copied_frames++;

	/* Succeeded: the buffer is ready for the plane. */
	return 0;
}

/*
 * Writes a plane update of the overlay (native.h says what it is).  The
 * caller holds the display's lease mutex and the overlay's lock.
 *
 * Where this differs from what native.h says of the failures, the
 * difference is deliberate and is what the overlay may rely on: a pipe
 * with no window plan (the timings leave no line to write in) answers
 * EINVAL and writes nothing, and a window that is not found in
 * XE_NATIVE_UPDATE_TRIES tries is not an error: the writes are made
 * without one, once, with the plane lock and the window lock held, since a
 * plane left half changed is worse than one frame that may mix the old and
 * the new planes.  So ETIMEDOUT is never answered.  The count of such
 * updates is logged at its first and kept.
 */
int
drv_xe_native_plane_update(
	struct xe_device *device,
	const struct xe_native_plane_update *update)
{
	struct xe_native *native;
	unsigned long enabled;
	unsigned attempt;
	unsigned index;
	int crossed;
	int opened;
	int error;

	native = device->native;

	/* Without the native display, or after its flips failed, there is no plane to write. */
	if (native == NULL || native->failed != 0U)
		return EIO;

	/* A part that holds more writes than the update can carry is refused with nothing written. */
	if (update->before_count > XE_NATIVE_UPDATE_WRITES)
		return EINVAL;
	if (update->window_count > XE_NATIVE_UPDATE_WRITES)
		return EINVAL;

	/* A plane the pipe does not have is refused with nothing written. */
	if (update->desktop_plane < 1U || update->desktop_plane > XE_NATIVE_UNIVERSAL_PLANES)
		return EINVAL;
	if (update->latch_plane < 1U || update->latch_plane > XE_NATIVE_UNIVERSAL_PLANES)
		return EINVAL;

	/* A pipe with no window plan offers no overlay plane, so no update should come; one that does is refused, since it could only be written without a window. */
	if (native->planes_evade.vtotal == 0U)
		return EINVAL;

	/* A watch after an earlier update ends before this update's watch begins. */
	xe_native_underrun_check(native, 1);

	/* The flip or update before has latched, so the registers it armed are live and the writes below change none a frame still reads. */
	error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
	if (error != 0) {
		xe_native_fail(native, "a flip did not latch");
		return EIO;
	}

	/* The first plane's registers from before the first update of the lease are what the lease's end puts back. */
	if (native->planes_changed == 0U) {
		for (index = 0U; index < XE_NATIVE_ALONE_WM_FIRST; index++)
			native->alone[index] = drv_xe_de_read(&native->de, xe_native_alone_registers[index] + native->plane_offset);
		for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
			native->alone[XE_NATIVE_ALONE_WM_FIRST + index] = drv_xe_de_read(&native->de, xe_native_wm_register(index) + native->plane_offset);
		native->planes_changed = 1U;
	}

	/* The words that arm nothing and that no frame before the update reads are written first, outside the window. */
	drv_xe_native_plane_hold(device);
	xe_native_update_write(native, update->before, update->before_count);
	drv_xe_native_plane_release(device);

	/* The update is watched for an underrun from here on. */
	xe_native_underrun_begin(native);

	/*
	 * Looks for a window a few times: the words that arm are written in
	 * a line the frame's vertical blank is not near, so they latch
	 * together.
	 *
	 * Procedure referenced: Linux 6.18.67
	 * drivers/gpu/drm/i915/display/intel_display.c (intel_pre_update_crtc():
	 * the words that do not arm are written before the vertical blank
	 * evasion starts; intel_update_crtc(): the words that arm are written
	 * inside it).
	 */
	opened = 0;
	for (attempt = 0U; attempt < XE_NATIVE_UPDATE_TRIES; attempt++) {
		error = xe_native_window_enter(native, &native->planes_evade, 0);
		if (error == 0) {
			opened = 1;
			break;
		}
	}

	if (opened != 0) {
		/* The window's words, each plane's surface last, then the window is left. */
		xe_native_update_write(native, update->window, update->window_count);
		crossed = xe_native_window_exit(native, 0);

		/* Writes that crossed a vertical blank are counted; the first is said. */
		if (crossed != 0) {
			native->planes_crossed++;
			if (native->planes_crossed == 1U)
				kern_logf("xe: display: a plane update's writes crossed a vertical blank (one frame may mix the old and new planes)\n");
		}
	} else {
		/* No window: the words are written all the same, with the plane lock and the window lock held, and the count and the first are said. */
		drv_xe_native_plane_hold(device);
		enabled = spin_lock_irqsave(&native->window_lock);

		xe_native_update_write(native, update->window, update->window_count);

		spin_unlock_irqrestore(&native->window_lock, enabled);
		drv_xe_native_plane_release(device);

		native->planes_unwindowed++;
		if (native->planes_unwindowed == 1U)
			kern_logf("xe: display: XXX no window for a plane update; it was written without one (one frame may mix the old and new planes)\n");
	}

	/* The planes and scalers the window turned on or off, and the desktop's surface, are kept for the lease's end and a failure. */
	xe_native_update_record(native, update);

	/* From now on presentations flip the update's desktop plane, and the newest flip latches when the update's surface is live on its latch plane. */
	native->desktop_plane = update->desktop_plane;
	native->latch_plane = update->latch_plane;
	native->armed_surface = update->latch_surface & XE_DE_PLANE_SURFACE_MASK;
	native->armed_latched = 0U;

	/* The watch ends at the next operation two frames later. */
	native->underrun_pending = native->observing;
	native->underrun_frame = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
	native->underrun_cdclk_khz = 0U;

	/* Succeeded: the update is armed for the next vertical blank. */
	return 0;
}

/*
 * Ends a lease: the plane goes back to the firmware's framebuffer and,
 * once that flip has latched, every direct frame is given back.  A flip
 * back that does not latch keeps them and fails the flips.
 */
void
drv_xe_native_lease_end(
	struct xe_device *device)
{
	struct xe_native *native;
	unsigned switched;
	int error;

	native = device->native;
	if (native == NULL)
		return;

	/* The lease is over. */
	native->lease = 0U;

	/* A held panel, or one whose core failed, writes nothing: the memory is given back now and the record is the firmware's. */
	if (native->core_failed != 0U || drv_xe_display_held(device, XE_HOLD_PANEL)) {
		native->held_lease = 0U;
		native->held_panel_mode = 0U;
		native->held_refresh_millihz = xe_native_refresh_firmware_millihz(native);
		native->held_frame_valid = 0U;
		native->held_tick_valid = 0U;
		drv_xe_direct_free(&native->direct);
		mutex_lock(&native->cursor_lock);
		if (native->cursor_ready && drv_xe_display_held(device, XE_HOLD_CURSOR))
			drv_xe_cursor_hide(&native->cursor, 1);
		mutex_unlock(&native->cursor_lock);
		return;
	}

	/* After a failure the plane is the firmware's already. */
	if (native->failed != 0U)
		return;

	/*
	 * A watch after a plane update ends before the way back's watch
	 * begins; the way back's end would otherwise put the mask back over
	 * the one this watch kept.
	 */
	xe_native_underrun_check(native, 1);

	/* A pipe at the panel's extent is watched for underruns while it goes back. */
	switched = native->panel_mode;
	if (switched != 0U)
		xe_native_underrun_begin(native);

	/* Turns the overlay's planes off and the first plane's words back, then points the plane at the firmware's framebuffer and waits for it. */
	(void)xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
	xe_native_planes_back(native);
	xe_native_restore(native);
	error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
	if (error != 0) {
		xe_native_underrun_end(native, NULL, 0U, 0U, 0U, 0U, 0U);
		xe_native_fail(native, "the flip back to the firmware's framebuffer did not latch");
		return;
	}

	/* No frame of the lease is read any more, and its cursor is hidden and forgotten, under the cursor lock. */
	drv_xe_direct_free(&native->direct);
	mutex_lock(&native->cursor_lock);
	if (native->cursor_ready)
		drv_xe_cursor_hide(&native->cursor, 1);
	mutex_unlock(&native->cursor_lock);

	/* The way back is watched for two frames. */
	if (switched != 0U)
		xe_native_underrun_end(native, "switch back to", (native->firmware.source >> 16) + 1U, (native->firmware.source & 0xffffU) + 1U,
		    native->fw_wm[0], native->fw_wm[XE_NATIVE_WM_SAGV], xe_native_plane_blocks(native));

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: display: lease ended after %llu direct and %llu copied frames; the plane shows the firmware's framebuffer\n",
			(unsigned long long)native->direct_frames,
			(unsigned long long)native->copied_frames);
}

/*
 * Reports whether the panel's plane shows the firmware's framebuffer.
 */
int
drv_xe_native_shows_firmware(
	struct xe_device *device)
{
	struct xe_native *native;
	uint32_t surface;
	uint32_t control;
	uint32_t stride;
	uint32_t source;
	uint32_t total;
	uint32_t control_vrr;
	uint32_t scaler[XE_NATIVE_SCALERS];
	unsigned index;
	unsigned same;

	native = device->native;

	/* A plane the driver never moved is the firmware's. */
	if (native == NULL)
		return 1;

	/* A held panel, or one whose core failed, shows nothing to read. */
	if (native->core_failed != 0U || drv_xe_display_held(device, XE_HOLD_PANEL))
		return 0;

	/* The registers as they are now, not as the driver last armed them. */
	surface = drv_xe_de_read(&native->de, XE_DE_PLANE_LIVE + native->plane_offset);
	control = drv_xe_de_read(&native->de, XE_DE_PLANE_CONTROL + native->plane_offset);
	stride = drv_xe_de_read(&native->de, XE_DE_PLANE_STRIDE + native->plane_offset);

	/*
	 * The pipe's source and the scalers the switch turned off, when it is
	 * planned.  They have no live copy to read: these are the values
	 * written, and the plane's live surface above is what shows they were
	 * latched (the plane and the scalers are written in one window, so a
	 * live surface that is the firmware's means the rest latched with it).
	 */
	source = native->firmware.source;
	for (index = 0U; index < XE_NATIVE_SCALERS; index++)
		scaler[index] = native->firmware.scaler_control[index];
	if (native->panel.decision == XE_PANEL_SWITCH) {
		source = drv_xe_de_read(&native->de, XE_DE_PIPE_SOURCE + native->plane_offset);
		for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
			if ((native->panel.scalers & (1U << index)) != 0U)
				scaler[index] = drv_xe_de_read(&native->de, XE_DE_SCALER_CONTROL + xe_native_scaler_at(native, index));
		}
	}

	/* The same surface, control and stride as the firmware left, and the same source and scalers. */
	same = 1U;
	if ((surface & XE_DE_PLANE_SURFACE_MASK) != (native->firmware.surface & XE_DE_PLANE_SURFACE_MASK))
		same = 0U;
	if (control != native->firmware.control)
		same = 0U;
	if (stride != native->firmware.stride)
		same = 0U;
	if (source != native->firmware.source)
		same = 0U;
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		if (scaler[index] != native->firmware.scaler_control[index])
			same = 0U;
	}

	/*
	 * With a list of refreshes, the transcoder's vertical total and the
	 * enable of its variable refresh control are the firmware's too (the
	 * control's other bits follow the enable and are not compared).
	 */
	total = drv_xe_de_read(&native->de, XE_DE_VERTICAL_TOTAL + native->plane_offset);
	control_vrr = drv_xe_de_read(&native->de, XE_DE_VRR_CONTROL + native->plane_offset);
	if (native->refreshes.count >= 1U) {
		if (total != native->firmware.vertical)
			same = 0U;
		if (((control_vrr ^ native->firmware.vrr_control) & XE_DE_VRR_ENABLE) != 0U)
			same = 0U;
	}
	if (same != 0U)
		return 1;

	kern_logf("xe: display: the plane is not the firmware's yet (surface 0x%08x control 0x%08x stride 0x%x source 0x%08x scalers 0x%08x 0x%08x, vertical total 0x%08x, variable refresh control 0x%08x; the firmware's 0x%08x 0x%08x 0x%x 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x)\n",
	    (unsigned)surface,
	    (unsigned)control,
	    (unsigned)stride,
	    (unsigned)source,
	    (unsigned)scaler[0],
	    (unsigned)scaler[1],
	    (unsigned)total,
	    (unsigned)control_vrr,
	    (unsigned)native->firmware.surface,
	    (unsigned)native->firmware.control,
	    (unsigned)native->firmware.stride,
	    (unsigned)native->firmware.source,
	    (unsigned)native->firmware.scaler_control[0],
	    (unsigned)native->firmware.scaler_control[1],
	    (unsigned)native->firmware.vertical,
	    (unsigned)native->firmware.vrr_control);

	/* Succeeded: another picture is on the plane. */
	return 0;
}

/*
 * Reports the panel's refresh boundaries from the pipe's frame counter.
 */
int
drv_xe_native_refresh(
	struct xe_device *device,
	uint64_t cursor,
	uint64_t timeout_ns,
	uint64_t *sequence)
{
	struct xe_native *native;
	uint64_t deadline;
	uint64_t now;
	uint64_t count;
	int held;

	native = device->native;

	/* After the flips failed the caller counts by itself; a core that failed has no boundaries, as a held panel has none. */
	if (native->failed != 0U && native->core_failed == 0U)
		return EIO;

	/* Reads the count until it passes the cursor or the time runs out. */
	deadline = clock_ticks() + kern_ns_to_ticks(timeout_ns);
	for (;;) {
		/* A count above the cursor (or any count for a zero cursor) is the answer; a held count is the last one and no boundary comes. */
		count = xe_native_count(native, &held);
		if (held) {
			if (cursor == 0U) {
				*sequence = count;
				return 0;
			}
		} else if (cursor == 0U || count > cursor) {
			*sequence = count;
			return 0;
		}

		/* The time ran out before the next boundary. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(XE_NATIVE_POLL_MS));
	}
}

/*
 * Reports nonzero while the native display offers its cursor plane: it
 * flips, and the cursor got its part of the display buffer.
 */
int
drv_xe_native_cursor_ready(
	const struct xe_device *device)
{
	int ready;

	/* The flips must go on. */
	ready = drv_xe_native_ready(device);
	if (!ready)
		return 0;

	/* Succeeded: whether the cursor was made. */
	return device->native->cursor_ready;
}

/*
 * Takes the cursor lock; without the native display there is none.
 */
void
drv_xe_native_cursor_lock(
	struct xe_device *device)
{
	struct xe_native *native;

	/* A device without the native display has no cursor plane to guard. */
	native = device->native;
	if (native == NULL)
		return;

	mutex_lock(&native->cursor_lock);
}

/*
 * Lets go the cursor lock; without the native display there is none.
 */
void
drv_xe_native_cursor_unlock(
	struct xe_device *device)
{
	struct xe_native *native;

	/* A device without the native display has no cursor plane to guard. */
	native = device->native;
	if (native == NULL)
		return;

	mutex_unlock(&native->cursor_lock);
}

/*
 * Sets the cursor's image from an object of the lease holder's session:
 * its lines the GPU wrote without snooping are dropped first.  The
 * caller holds the cursor lock.
 */
int
drv_xe_native_cursor_set(
	struct xe_device *device,
	const struct xe_user_object *object,
	const struct gpu_display_cursor_image *request)
{
	const uint8_t *rows;
	int ready;
	int error;

	/* After the display core failed nothing is written. */
	if (device->native != NULL && device->native->core_failed != 0U)
		return EIO;

	/* Without the cursor plane the caller draws the cursor itself. */
	ready = drv_xe_native_cursor_ready(device);
	if (!ready)
		return EOPNOTSUPP;

	/* The image's rows in the direct map, read as the GPU left them. */
	rows = (const uint8_t *)object->address + request->offset;
	if (object->write_combine != 0U)
		drv_xe_cpu_flush(rows, (size_t)request->stride * request->height);

	/* Into the cursor's spare buffer. */
	error = drv_xe_cursor_set(&device->native->cursor, rows, request->width, request->height, request->stride, request->format == GPU_PIXEL_RGBA8888);
	if (error != 0)
		return error;

	/* Succeeded: the image is the cursor's. */
	return 0;
}

/*
 * Shows the cursor at (x, y).  The caller holds the cursor lock.
 */
int
drv_xe_native_cursor_move(
	struct xe_device *device,
	int32_t x,
	int32_t y)
{
	int ready;
	int error;

	/* After the display core failed nothing is written. */
	if (device->native != NULL && device->native->core_failed != 0U)
		return EIO;

	/* Without the cursor plane there is nothing to move. */
	ready = drv_xe_native_cursor_ready(device);
	if (!ready)
		return EOPNOTSUPP;

	/* The place from the next vertical blank. */
	error = drv_xe_cursor_move(&device->native->cursor, x, y);
	if (error != 0)
		return error;

	/* Succeeded: the cursor moves. */
	return 0;
}

/*
 * Hides the cursor; its image is kept.  The caller holds the cursor lock.
 */
int
drv_xe_native_cursor_hide(
	struct xe_device *device)
{
	int ready;

	/* After the display core failed nothing is written. */
	if (device->native != NULL && device->native->core_failed != 0U)
		return EIO;

	/* Without the cursor plane there is nothing to hide. */
	ready = drv_xe_native_cursor_ready(device);
	if (!ready)
		return EOPNOTSUPP;

	/* Succeeded: off from the next vertical blank. */
	drv_xe_cursor_hide(&device->native->cursor, 0);
	return 0;
}

/*
 * Gives the display back to the firmware's framebuffer and frees
 * everything.  The DC states are held off again, since nothing tells
 * the DMC any more what the display needs.  Buffers or frames the plane
 * may still read (the flip back did not latch) are kept for good.
 */
void
drv_xe_native_fini(
	struct xe_device *device)
{
	struct xe_native *native;
	int error;
	int held;
	unsigned index;

	/* A device without the native display has nothing to give back. */
	native = device->native;
	if (native == NULL)
		return;

	/* A held panel, or one whose core failed, is not written: its planes are off or its power is gone. */
	held = native->core_failed != 0U || drv_xe_display_held(device, XE_HOLD_PANEL);

	/* A watch after a plane update ends before the mask goes back to the firmware's for good. */
	if (!held)
		xe_native_underrun_check(native, 1);

	/* The cursor off, its buffers given back once the plane leaves them (a held one has no plane to leave them: the buffers go at once). */
	if (native->cursor_ready) {
		if (held) {
			drv_xe_object_destroy(device, &native->cursor.buffers[0]);
			drv_xe_object_destroy(device, &native->cursor.buffers[1]);
			native->cursor.made = 0;
		} else {
			drv_xe_cursor_fini(&native->cursor);
		}
		native->cursor_ready = 0;
	}

	/* The plane back on the firmware's framebuffer, unless a failure put it there already. */
	error = 0;
	if (native->failed == 0U && !held) {
		(void)xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);

		/* A lease that is still on has its overlay's planes turned off and the first plane's words put back first. */
		xe_native_planes_back(native);
		xe_native_restore(native);
		error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);

		/*
		 * The firmware's framebuffer is latched, so no plane reads a
		 * shrunk picture: the CD clock goes back to the base.  The
		 * change opens the underrun watch, which ends before the mask
		 * goes back for good, as at the head of the function.  A flip back
		 * that did not latch leaves the clock where it is.
		 */
		if (error == 0) {
			xe_native_cdclk_settle(native);
			xe_native_underrun_check(native, 1);
		}
	}

	/* What the plane may still read stays; the rest goes. */
	if (error == 0) {
		drv_xe_direct_free(&native->direct);
		for (index = 0U; index < 2U; index++)
			drv_xe_object_destroy(device, &native->buffers[index]);
	} else {
		kern_logf("xe: display: XXX the plane did not go back to the firmware's framebuffer; its buffers are kept\n");
	}

	/* The DC states stay off from here on (a held panel's are not the driver's to write). */
	if (!held)
		drv_xe_de_dc_off_get(&native->de, XE_DC_GONE);

	/* Forgets the native display. */
	device->native = NULL;
	kern_free(native->store.bytes);
	kern_free(native);
}

/*
 * Decides whether the firmware's pipe and plane can be taken over (see
 * the head of the file for what is needed).
 */
int
drv_xe_native_check(
	const struct xe_native_firmware *firmware,
	uint32_t width,
	uint32_t height,
	uint64_t ggtt_address)
{
	uint32_t source_width;
	uint32_t source_height;
	uint32_t size;
	uint32_t stride;
	uint32_t field;

	/* The transcoder must run and drive its port. */
	if ((firmware->transcoder & XE_DE_TRANSCODER_ENABLE) == 0U || (firmware->ddi & XE_DE_DDI_FUNCTION_ENABLE) == 0U)
		return XE_NATIVE_PIPE_OFF;

	/* The plane must be on, 32-bit XRGB, linear, unrotated, without asynchronous flips or decompression. */
	if ((firmware->control & XE_DE_PLANE_ENABLE) == 0U)
		return XE_NATIVE_PLANE_OFF;
	if ((firmware->control & XE_DE_PLANE_FORMAT_MASK) != XE_DE_PLANE_FORMAT_XRGB)
		return XE_NATIVE_PLANE_FORMAT;
	if ((firmware->control & XE_DE_PLANE_TILING_MASK) != XE_DE_PLANE_TILING_LINEAR || (firmware->control & XE_DE_PLANE_DECOMPRESS) != 0U)
		return XE_NATIVE_PLANE_TILED;
	if ((firmware->control & XE_DE_PLANE_ROTATION_MASK) != 0U)
		return XE_NATIVE_PLANE_ROTATED;
	if ((firmware->control & XE_DE_PLANE_ASYNC) != 0U)
		return XE_NATIVE_PLANE_ASYNC;

	/* The plane must show its surface from the top-left at the pipe's top-left. */
	if (firmware->offset != 0U || firmware->position != 0U)
		return XE_NATIVE_PLANE_OFFSET;

	/* The plane must cover the pipe's source exactly, at the framebuffer's extent. */
	source_width = (firmware->source >> 16) + 1U;
	source_height = (firmware->source & 0xffffU) + 1U;
	size = ((height - 1U) << 16) | (width - 1U);
	if (source_width != width || source_height != height || firmware->size != size)
		return XE_NATIVE_PLANE_SIZE;

	/* The plane must scan the loader's framebuffer out. */
	if ((uint64_t)(firmware->surface & XE_DE_PLANE_SURFACE_MASK) != ggtt_address)
		return XE_NATIVE_FRAMEBUFFER;

	/* No panel self refresh may hold the panel's own copy. */
	if ((firmware->psr1 & XE_DE_PSR1_ENABLE) != 0U || (firmware->psr2 & XE_DE_PSR2_ENABLE) != 0U || (firmware->dp2 & XE_DE_PANEL_REPLAY_ENABLE) != 0U)
		return XE_NATIVE_SELF_REFRESH;

	/* The driver's buffers must have a stride the plane takes. */
	stride = (width * XE_NATIVE_PIXEL_BYTES + XE_DE_PLANE_LINEAR_UNIT - 1U) & ~(XE_DE_PLANE_LINEAR_UNIT - 1U);
	field = drv_xe_native_stride_field(stride, 0);
	if (field == 0U)
		return XE_NATIVE_STRIDE;

	/* Succeeded: the pipe and plane can be taken over. */
	return XE_NATIVE_TAKEN;
}

/*
 * Decides how the firmware's pipe shows frames of the panel's own extent
 * (the transcoder's active extent), looking at the reasons in order: a
 * plane's scaler, a source that is the panel's already, a source larger
 * than the panel's, no pipe scaler to turn off, coefficients or a scale
 * factor the driver could not put back, frame buffer compression (its
 * buffer is the firmware's width), and an extent the plane cannot show.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_pfit_enable(),
 * skl_detach_scaler()).
 */
int
drv_xe_native_panel_plan(
	const struct xe_native_firmware *firmware,
	struct xe_native_panel *panel)
{
	uint32_t active_width;
	uint32_t active_height;
	uint32_t source_width;
	uint32_t source_height;
	uint32_t control;
	unsigned plane_scalers;
	unsigned pipe_scalers;
	uint32_t field;
	unsigned index;
	int filter;
	int too_large;

	/* The panel's extent, and the firmware's source. */
	active_width = (firmware->horizontal & 0xffffU) + 1U;
	active_height = (firmware->vertical & 0xffffU) + 1U;
	source_width = (firmware->source >> 16) + 1U;
	source_height = (firmware->source & 0xffffU) + 1U;

	/* The enabled scalers: how many are a plane's, the pipe's own (bit 0 the first), and whether one holds coefficients or a scale factor. */
	plane_scalers = 0U;
	pipe_scalers = 0U;
	filter = 0;
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		control = firmware->scaler_control[index];
		if ((control & XE_DE_SCALER_ENABLE) == 0U)
			continue;
		if ((control & XE_DE_SCALER_BINDING_MASK) != 0U) {
			plane_scalers++;
			continue;
		}
		pipe_scalers |= 1U << index;
		if ((control & XE_DE_SCALER_FILTER_MASK) == XE_DE_SCALER_FILTER_PROGRAMMED || (control & XE_DE_SCALER_PROGRAM_FACTOR) != 0U)
			filter = 1;
	}

	/* Whether the plane cannot show the panel's extent: a side past the plane's, frames past the display's largest, or a row it takes no stride for. */
	too_large = 0;
	if (active_width > XE_NATIVE_PANEL_MAX_WIDTH) {
		too_large = 1;
	} else if (active_height > XE_NATIVE_PANEL_MAX_HEIGHT) {
		too_large = 1;
	} else if ((uint64_t)active_width * active_height * XE_NATIVE_PIXEL_BYTES > XE_NATIVE_PANEL_MAX_BYTES) {
		too_large = 1;
	} else {
		field = drv_xe_native_stride_field(active_width * XE_NATIVE_PIXEL_BYTES, 0);
		if (field == 0U)
			too_large = 1;
	}

	/* The answer for every decision but the switch: the firmware's source stays. */
	panel->width = source_width;
	panel->height = source_height;
	panel->scalers = 0U;

	/* The first reason that holds. */
	if (plane_scalers != 0U) {
		panel->decision = XE_PANEL_PLANE_SCALER;
	} else if (source_width == active_width && source_height == active_height) {
		panel->decision = XE_PANEL_SAME;
	} else if (source_width > active_width || source_height > active_height) {
		panel->decision = XE_PANEL_DOWNSCALE;
	} else if (pipe_scalers == 0U) {
		panel->decision = XE_PANEL_NO_SCALER;
	} else if (filter) {
		panel->decision = XE_PANEL_FILTER;
	} else if ((firmware->fbc_control & XE_DE_FBC_ENABLE) != 0U) {
		panel->decision = XE_PANEL_COMPRESSED;
	} else if (too_large) {
		panel->decision = XE_PANEL_TOO_LARGE;
	} else {
		panel->decision = XE_PANEL_SWITCH;
	}

	/* The switch's extent is the panel's, and the scalers it turns off. */
	if (panel->decision == XE_PANEL_SWITCH) {
		panel->width = active_width;
		panel->height = active_height;
		panel->scalers = pipe_scalers;
	}

	/* The words of the extent: the source's width is on top, the plane size's height. */
	panel->source = ((panel->width - 1U) << 16) | (panel->height - 1U);
	panel->plane_size = ((panel->height - 1U) << 16) | (panel->width - 1U);

	/* Succeeded: the decision. */
	return panel->decision;
}

/*
 * Computes the first plane's watermark words for a surface of a width:
 * the six levels, the transition, the SAGV level and its transition,
 * each turned off where the plane's part cannot hold it.  The work is the
 * one pipe B's plane gets (drv_xe_pipe_plane()).
 */
int
drv_xe_native_panel_wm(
	const struct xe_wm_pipe *pipe,
	uint32_t width,
	uint32_t plane_blocks,
	uint32_t *words)
{
	struct xe_wm_level level[XE_WM_LEVELS];
	struct xe_wm_level sagv;
	struct xe_wm_level other;
	unsigned index;

	/* Each level, off without a latency, and the part that holds it. */
	for (index = 0U; index < XE_WM_LEVELS; index++) {
		kern_memset(&level[index], 0, sizeof(level[index]));
		if (pipe->latency_us[index] != 0U)
			drv_xe_wm_level(pipe, width, pipe->latency_us[index], index != 0U ? &level[index - 1U] : NULL, &level[index]);
		words[index] = drv_xe_wm_fit_word(drv_xe_wm_word(&level[index]), plane_blocks);
	}

	/* The transition from level 0. */
	drv_xe_wm_transition(&level[0], &other);
	words[XE_NATIVE_WM_TRANS] = drv_xe_wm_fit_word(drv_xe_wm_word(&other), plane_blocks);

	/* The SAGV level, and its transition. */
	kern_memset(&sagv, 0, sizeof(sagv));
	if (pipe->sagv_block_us != 0U)
		drv_xe_wm_level(pipe, width, pipe->sagv_block_us + pipe->latency_us[0], &level[0], &sagv);
	words[XE_NATIVE_WM_SAGV] = drv_xe_wm_fit_word(drv_xe_wm_word(&sagv), plane_blocks);
	drv_xe_wm_transition(&sagv, &other);
	words[XE_NATIVE_WM_SAGV_TRANS] = drv_xe_wm_fit_word(drv_xe_wm_word(&other), plane_blocks);

	/* A part that holds no level 0, or no SAGV level where the pipe has one, cannot serve the panel. */
	if (words[0] == 0U)
		return ENOSPC;
	if (pipe->sagv_block_us != 0U && words[XE_NATIVE_WM_SAGV] == 0U)
		return ENOSPC;

	/* Succeeded: the words are written. */
	return 0;
}

/*
 * Works out the scanlines the panel's switch does not start on: the
 * evasion time's lines before the delayed vertical blank, where the
 * pipe's double-buffered registers latch.  A model of Linux's for display
 * 20 without a variable refresh rate, a display stream compressor or an
 * interlaced mode.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vblank.c (intel_vblank_evade_init(),
 * intel_vblank_evade()).
 */
int
drv_xe_native_evade_plan(
	const struct xe_native_firmware *firmware,
	uint32_t pixel_rate_khz,
	struct xe_native_evade *evade)
{
	uint64_t lines;
	uint32_t vtotal;
	uint32_t vdisplay;
	uint32_t htotal;
	uint32_t blank_start;

	/* The totals, and the line the delayed vertical blank is on. */
	vtotal = (firmware->vertical >> 16) + 1U;
	vdisplay = (firmware->vertical & 0xffffU) + 1U;
	htotal = (firmware->horizontal >> 16) + 1U;
	blank_start = vdisplay + (firmware->context_latency & XE_DE_CONTEXT_LATENCY_MASK);

	/* No window without a pixel rate, or when the blank is past the frame. */
	evade->vtotal = vtotal;
	evade->min = 0U;
	evade->max = 0U;
	if (pixel_rate_khz == 0U || blank_start >= vtotal)
		return EINVAL;

	/* The lines the evasion time takes, rounded up. */
	lines = ((uint64_t)XE_NATIVE_EVADE_US * pixel_rate_khz + (uint64_t)1000U * htotal - 1U) / ((uint64_t)1000U * htotal);

	/* The window: that many lines before the blank, up to the line before it. */
	evade->min = 0U;
	if (blank_start > lines)
		evade->min = (uint32_t)(blank_start - lines);
	evade->max = blank_start - 1U;

	/* Succeeded: the window is placed. */
	return 0;
}

/*
 * Reports whether the switch may start on the scanline the register holds:
 * the register reads one less than the line being scanned, and a line
 * inside the window is not clear.
 */
int
drv_xe_native_evade_clear(
	const struct xe_native_evade *evade,
	uint32_t scanline)
{
	uint32_t line;

	/* No frame, no window. */
	if (evade->vtotal == 0U)
		return 1;

	/* The line being scanned. */
	line = ((scanline & XE_DE_SCANLINE_MASK) + 1U) % evade->vtotal;

	/* A line before the window is clear. */
	if (line < evade->min)
		return 1;

	/* A line after the window is clear. */
	if (line > evade->max)
		return 1;

	/* Inside the window: not clear. */
	return 0;
}

/*
 * Reports nonzero when the firmware runs the panel on the variable
 * refresh timing generator at one fixed refresh.
 *
 * The control's enable and flip line enable are set, its CMRR enable is
 * clear, the push control's enable is set, and the minimum vertical
 * total, the maximum vertical total and the flip line (each held less
 * one, so as the vertical total's field is) all equal that field.  The
 * guardband and the control's other bits do not change the answer, since
 * the generator is only stopped.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_is_fixed_rr(),
 * intel_vrr_get_config(), intel_vrr_flipline_offset(): no offset on
 * display 13 and later).
 */
int
drv_xe_native_vrr_fixed(
	const struct xe_native_firmware *firmware)
{
	uint32_t total;

	/* The vertical total less one, which the generator's totals equal. */
	total = firmware->vertical >> 16;

	/* The generator is on, and its flip line is in use. */
	if ((firmware->vrr_control & XE_DE_VRR_ENABLE) == 0U)
		return 0;
	if ((firmware->vrr_control & XE_DE_VRR_FLIP_LINE_ENABLE) == 0U)
		return 0;

	/* CMRR makes the refresh from a ratio, which is another form. */
	if ((firmware->vrr_control & XE_DE_VRR_CMRR_ENABLE) != 0U)
		return 0;

	/* Without the push control's enable the frames are not started. */
	if ((firmware->vrr_push & XE_DE_VRR_PUSH_ENABLE) == 0U)
		return 0;

	/* One fixed refresh: the minimum, the maximum and the flip line all are the total. */
	if ((firmware->vrr_vmin & XE_DE_VRR_VMIN_MASK) != total)
		return 0;
	if ((firmware->vrr_vmax & XE_DE_VRR_LINE_MASK) != total)
		return 0;
	if ((firmware->vrr_flipline & XE_DE_VRR_LINE_MASK) != total)
		return 0;
	return 1;
}

/*
 * Decides the refreshes the panel can run at.
 *
 * The firmware's timing is found in the panel's EDID, and the other
 * timings of the same pixel clock, line and visible height, which differ
 * only in the vertical total, are offered when the sink can take a change
 * of the vertical total alone (inside its range, with variable refresh
 * off or at one fixed refresh) and the vertical blank of each holds the
 * watermarks.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c
 * (intel_set_transcoder_timings_lrr()) and intel_vrr.c
 * (intel_vrr_compute_config(): a refresh change of the vertical total
 * alone within the panel's range), and drivers/gpu/drm/drm_edid.c
 * (get_monitor_range(), drm_get_monitor_range(): the range is taken only
 * when it is "range limits only" in a continuous-frequency EDID 1.4).
 */
int
drv_xe_native_refresh_list(
	const struct xe_native_refresh_input *input,
	struct xe_native_refreshes *list)
{
	const struct xe_native_firmware *firmware;
	const struct gpu_edid *edid;
	const struct gpu_display_timing *found;
	const struct gpu_display_timing *other;
	struct gpu_display_timing sources[XE_NATIVE_REFRESHES];
	struct xe_native_refresh entries[XE_NATIVE_REFRESHES];
	unsigned order[XE_NATIVE_REFRESHES];
	struct xe_wm_pipe wm;
	uint64_t h_active;
	uint64_t h_total;
	uint64_t h_sync_start;
	uint64_t h_sync_end;
	uint64_t v_active;
	uint64_t v_total;
	uint64_t v_sync_start;
	uint64_t v_sync_end;
	uint64_t other_total;
	uint64_t other_sync_end;
	uint32_t found_total;
	uint32_t context_latency;
	uint32_t timing_count;
	unsigned count;
	unsigned index;
	unsigned slot;
	unsigned first;
	unsigned move;
	unsigned candidates;
	unsigned listed;
	int fits;
	int found_at;
	int window;
	int same;
	int error;
	int why;

	/* Starts with an empty list. */
	kern_memset(list, 0, sizeof(*list));
	kern_memset(entries, 0, sizeof(entries));
	kern_memset(sources, 0, sizeof(sources));
	firmware = input->firmware;
	edid = input->edid;

	/*
	 * Reads the firmware's timing: each field of the registers is the
	 * value less one, the sync's start and end counted from the first
	 * active pixel or line.
	 */
	h_active = (uint64_t)(firmware->horizontal & 0xffffU) + 1U;
	h_total = (uint64_t)(firmware->horizontal >> 16) + 1U;
	h_sync_start = (uint64_t)(firmware->hsync & 0xffffU) + 1U;
	h_sync_end = (uint64_t)(firmware->hsync >> 16) + 1U;
	v_active = (uint64_t)(firmware->vertical & 0xffffU) + 1U;
	v_total = (uint64_t)(firmware->vertical >> 16) + 1U;
	v_sync_start = (uint64_t)(firmware->vsync & 0xffffU) + 1U;
	v_sync_end = (uint64_t)(firmware->vsync >> 16) + 1U;
	context_latency = firmware->context_latency & XE_DE_CONTEXT_LATENCY_MASK;

	/* A panel with no EDID, or an EDID with no timing, offers its measured refresh alone. */
	if (edid == NULL || edid->timing_count == 0U) {
		list->why = XE_REFRESH_NO_EDID;
		return XE_REFRESH_NO_EDID;
	}

	/* Finds the EDID's timing the firmware runs: the first with a refresh that matches every edge of the frame. */
	timing_count = edid->timing_count;
	if (timing_count > GPU_EDID_TIMINGS_MAX)
		timing_count = GPU_EDID_TIMINGS_MAX;
	found = NULL;
	found_at = -1;
	for (index = 0U; index < timing_count; index++) {
		other = &edid->timings[index];
		if (other->refresh_mhz == 0U)
			continue;
		if (!xe_native_timing_matches(other, h_active, h_sync_start, h_sync_end, h_total, v_active, v_sync_start, v_sync_end, v_total))
			continue;
		found = other;
		found_at = (int)index;
		break;
	}

	/* A timing the EDID does not name cannot be changed from. */
	if (found == NULL) {
		list->why = XE_REFRESH_NO_MATCH;
		return XE_REFRESH_NO_MATCH;
	}

	/*
	 * The firmware's entry: the EDID timing's refresh, and the
	 * registers' words as they are, so that putting it back writes
	 * exactly what the firmware left.
	 */
	found_total = (uint32_t)xe_native_vertical_total(found);
	entries[0].refresh_millihz = found->refresh_mhz;
	entries[0].vertical = firmware->vertical;
	entries[0].vblank = firmware->vblank;
	entries[0].vsync = firmware->vsync;
	entries[0].vblank_lines = xe_native_blank_lines(v_total, v_active, context_latency);
	sources[0] = *found;
	count = 1U;

	/* The window the firmware's entry is changed from; without one, nothing is. */
	error = xe_native_refresh_window(firmware, firmware->vertical, found->pixel_khz, &entries[0].timing_evade);
	window = 1;
	if (error != 0) {
		kern_memset(&entries[0].timing_evade, 0, sizeof(entries[0].timing_evade));
		window = 0;
	}

	/* Tells why no other refresh is offered, when the sink cannot take a change of the vertical total alone. */
	why = XE_REFRESH_OFFERED;
	if ((firmware->vrr_control & XE_DE_VRR_ENABLE) != 0U && !drv_xe_native_vrr_fixed(firmware)) {
		/* Variable refresh is on in a form other than one fixed refresh: the vertical total is not the panel's to change. */
		why = XE_REFRESH_VRR;
	} else if (!input->msa_ignored) {
		/* The sink reads the timing from the stream, so the stream's must not change. */
		why = XE_REFRESH_MSA;
	} else if (!edid->has_range || !edid->range_limits_only || !edid->continuous) {
		/* The sink does not take any timing inside a range. */
		why = XE_REFRESH_NO_RANGE;
	} else if (!xe_native_refresh_in_range(edid, found->refresh_mhz)) {
		/* The firmware's own refresh is outside the range the sink promises. */
		why = XE_REFRESH_NO_RANGE;
	}

	/* Keeps the firmware's entry alone for any of those reasons. */
	if (why != XE_REFRESH_OFFERED) {
		list->count = count;
		list->firmware = 0U;
		list->why = why;
		list->modes[0] = entries[0];
		return why;
	}

	/* The watermark inputs at the pixel rate and line the firmware runs. */
	wm = input->wm;
	wm.pixel_rate_khz = found->pixel_khz;
	wm.htotal = (uint32_t)h_total;

	/*
	 * Looks at each other timing of the EDID that differs from the
	 * firmware's in the vertical total alone: the same pixel clock, line
	 * and visible height and polarities, inside the range, not a rate
	 * listed already.
	 */
	candidates = 0U;
	listed = 1U;
	for (index = 0U; index < timing_count; index++) {
		/* The list is full. */
		if (count >= XE_NATIVE_REFRESHES)
			break;
		other = &edid->timings[index];

		/* The firmware's own timing. */
		if ((int)index == found_at)
			continue;

		/* The same pixel clock, and the same line. */
		if (other->pixel_khz != found->pixel_khz)
			continue;
		if (other->h_active != found->h_active || other->h_front != found->h_front)
			continue;
		if (other->h_sync != found->h_sync || other->h_back != found->h_back)
			continue;

		/* The same visible height and polarities. */
		if (other->v_active != found->v_active || other->flags != found->flags)
			continue;

		/* A different vertical total the vertical total register holds. */
		other_total = xe_native_vertical_total(other);
		if (other_total == found_total || other_total > 65536U)
			continue;

		/* A refresh a panel is not listed at below, or one the sink does not promise. */
		if (other->refresh_mhz < GPU_MODES_RATE_MIN_MHZ)
			continue;
		if (!xe_native_refresh_in_range(edid, other->refresh_mhz))
			continue;

		/* A rate that is one listed already. */
		same = 0;
		for (slot = 0U; slot < count; slot++) {
			if (gpu_display_timing_same_rate(entries[slot].refresh_millihz, other->refresh_mhz))
				same = 1;
		}
		if (same)
			continue;

		/* A timing with no active line cannot be written. */
		other_sync_end = (uint64_t)other->v_active + other->v_front + other->v_sync;
		if (other_sync_end == 0U || other->v_active == 0U)
			continue;

		/* A candidate: the entry's words. */
		candidates++;
		entries[count].refresh_millihz = other->refresh_mhz;
		entries[count].vertical = (uint32_t)((other_total - 1U) << 16) | (firmware->vertical & 0xffffU);
		entries[count].vblank = (uint32_t)((other_total - 1U) << 16) | (firmware->vblank & 0xffffU);
		entries[count].vsync = (uint32_t)((other_sync_end - 1U) << 16) | (uint32_t)(other->v_active + other->v_front - 1U);
		entries[count].vblank_lines = xe_native_blank_lines(other_total, other->v_active, context_latency);

		/* No blank line, or no window to change in, drops it. */
		if (entries[count].vblank_lines == 0U)
			continue;
		if (!window)
			continue;
		error = xe_native_refresh_window(firmware, entries[count].vertical, found->pixel_khz, &entries[count].timing_evade);
		if (error != 0)
			continue;

		/* A blank that cannot hold the watermarks' latencies drops it. */
		fits = drv_xe_native_vblank_fits(&wm, input->plane_width, entries[count].vblank_lines, input->highest_level, input->sagv_enabled, input->scalers_on);
		if (fits == 0)
			continue;

		/* Lists it. */
		sources[count] = *other;
		count++;
		listed++;
	}

	/* Tells whether anything was offered, and if not why. */
	if (listed > 1U) {
		why = XE_REFRESH_OFFERED;
	} else if (candidates != 0U) {
		why = XE_REFRESH_VBLANK;
	} else {
		why = XE_REFRESH_ONE;
	}

	/* Puts the EDID's preferred timing first when it is listed at a usable refresh, else the firmware's. */
	first = 0U;
	if (edid->has_preferred) {
		for (index = 0U; index < count; index++) {
			if (entries[index].refresh_millihz < GPU_MODES_DEFAULT_MIN_MHZ)
				continue;
			if (!xe_native_same_timing(&sources[index], &edid->preferred))
				continue;
			first = index;
			break;
		}
	}

	/* The rest follow the first in the order they were found. */
	order[0] = first;
	slot = 1U;
	for (index = 0U; index < count; index++) {
		if (index == first)
			continue;
		order[slot] = index;
		slot++;
	}

	/* Puts the rest by refresh, highest first, equal ones keeping their order. */
	for (index = 2U; index < count; index++) {
		move = order[index];
		slot = index;
		while (slot > 1U && entries[order[slot - 1U]].refresh_millihz < entries[move].refresh_millihz) {
			order[slot] = order[slot - 1U];
			slot--;
		}
		order[slot] = move;
	}

	/* Publishes the entries in that order, and where the firmware's went. */
	for (index = 0U; index < count; index++) {
		list->modes[index] = entries[order[index]];
		if (order[index] == 0U)
			list->firmware = index;
	}
	list->count = count;
	list->why = why;

	/* Reports why no other refresh was offered, or that some were. */
	return why;
}

/*
 * Reports whether a vertical blank holds the watermarks' latencies.
 *
 * Every enabled level, and the SAGV block time when it is on, needs the
 * frame start's line, the lines its latency takes, the scaler's prefill
 * when one stays on, and the lines level 0 of the plane and the cursor
 * need, inside the blank.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_is_vblank_too_short(),
 * skl_max_wm_level_for_vblank(), skl_wm_check_vblank()) and intel_crtc.c
 * (intel_usecs_to_scanlines()).
 */
int
drv_xe_native_vblank_fits(
	const struct xe_wm_pipe *pipe,
	uint32_t width,
	uint32_t vblank_lines,
	unsigned highest_level,
	int sagv_enabled,
	int scalers_on)
{
	struct xe_wm_level plane;
	struct xe_wm_level cursor;
	uint64_t wm0;
	uint64_t prefill;
	uint64_t line_time_us;
	uint64_t need;
	unsigned top;
	unsigned level;

	/* A pipe with no pixel rate or no line has no lines to count. */
	if (pipe->pixel_rate_khz == 0U || pipe->htotal == 0U)
		return 0;

	/* The levels the pipe has. */
	top = highest_level;
	if (top > XE_WM_LEVELS - 1U)
		top = XE_WM_LEVELS - 1U;

	/* The lines level 0 of the plane and of the cursor need, the larger. */
	drv_xe_wm_level(pipe, width, pipe->latency_us[0], NULL, &plane);
	drv_xe_wm_level(pipe, XE_CURSOR_SIDE, pipe->latency_us[0], NULL, &cursor);
	wm0 = plane.lines;
	if (cursor.lines > wm0)
		wm0 = cursor.lines;

	/* A scaler that stays on fetches four line times ahead. */
	prefill = 0U;
	if (scalers_on) {
		line_time_us = ((uint64_t)1000U * pipe->htotal + pipe->pixel_rate_khz - 1U) / pipe->pixel_rate_khz;
		prefill = xe_native_usec_lines(pipe, 4U * line_time_us);
	}

	/* Each enabled level's latency, level 0's counted as none. */
	for (level = 0U; level <= top; level++) {
		if (pipe->latency_us[level] == 0U)
			continue;
		need = 1U + prefill + wm0;
		if (level != 0U)
			need += xe_native_usec_lines(pipe, pipe->latency_us[level]);

		/* A blank shorter than the level needs is too short. */
		if (need > vblank_lines)
			return 0;
	}

	/* The SAGV block time, when SAGV is on and the panel has one. */
	if (sagv_enabled && pipe->sagv_block_us != 0U) {
		need = 1U + xe_native_usec_lines(pipe, pipe->sagv_block_us) + prefill + wm0;

		/* A blank shorter than the memory wake-up needs is too short. */
		if (need > vblank_lines)
			return 0;
	}

	/* Succeeded: the blank holds every latency. */
	return 1;
}

/*
 * Reports whether a refresh change may start on the scanline the register
 * holds.
 *
 * The line being scanned is the register's plus one (modulo the total);
 * a line before the window is in the active lines, so the writes take
 * effect at that frame's end.
 */
int
drv_xe_native_timing_clear(
	const struct xe_native_evade *evade,
	uint32_t scanline)
{
	uint32_t line;

	/* No frame, no line. */
	if (evade->vtotal == 0U)
		return 0;

	/* The line being scanned. */
	line = ((scanline & XE_DE_SCANLINE_MASK) + 1U) % evade->vtotal;

	/* A line before the window is clear. */
	if (line < evade->min)
		return 1;

	/* Inside the window or past it: not clear. */
	return 0;
}

/* Reports the lines a time takes at the pipe's pixel rate and line, rounded up. */
static uint64_t
xe_native_usec_lines(
	const struct xe_wm_pipe *pipe,
	uint64_t microseconds)
{
	uint64_t line_kilo;

	/* A line takes htotal pixels; the time's pixels are its microseconds times the rate in kilohertz over 1000. */
	line_kilo = (uint64_t)1000U * pipe->htotal;

	/* Succeeded: the lines, rounded up. */
	return (microseconds * pipe->pixel_rate_khz + line_kilo - 1U) / line_kilo;
}

/* Reports whether a timing's active edges, sync edges and totals are the given ones, each as a count of pixels or lines. */
static int
xe_native_timing_matches(
	const struct gpu_display_timing *timing,
	uint64_t h_active,
	uint64_t h_sync_start,
	uint64_t h_sync_end,
	uint64_t h_total,
	uint64_t v_active,
	uint64_t v_sync_start,
	uint64_t v_sync_end,
	uint64_t v_total)
{
	uint64_t line;
	uint64_t frame;

	/* The line: the active pixels, the sync's start and end, and the total. */
	if (timing->h_active != h_active)
		return 0;
	line = (uint64_t)timing->h_active + timing->h_front;
	if (line != h_sync_start)
		return 0;
	line += timing->h_sync;
	if (line != h_sync_end)
		return 0;
	line += timing->h_back;
	if (line != h_total)
		return 0;

	/* The frame: the active lines, the sync's start and end, and the total. */
	if (timing->v_active != v_active)
		return 0;
	frame = (uint64_t)timing->v_active + timing->v_front;
	if (frame != v_sync_start)
		return 0;
	frame += timing->v_sync;
	if (frame != v_sync_end)
		return 0;
	frame += timing->v_back;
	if (frame != v_total)
		return 0;

	/* Succeeded: the same frame. */
	return 1;
}

/* Reports a timing's lines in a frame. */
static uint64_t
xe_native_vertical_total(
	const struct gpu_display_timing *timing)
{
	/* Succeeded: the active, front, sync and back lines. */
	return (uint64_t)timing->v_active + timing->v_front + timing->v_sync + timing->v_back;
}

/*
 * Reports the lines of a frame after the delayed vertical blank starts, 0
 * when the active lines and the context latency reach the total.
 */
static uint32_t
xe_native_blank_lines(
	uint64_t v_total,
	uint64_t v_active,
	uint32_t context_latency)
{
	/* The blank starts at or past the frame's end. */
	if (v_active + context_latency >= v_total)
		return 0U;

	/* Succeeded: the blank's lines. */
	return (uint32_t)(v_total - v_active - context_latency);
}

/*
 * Reports whether a refresh is inside the EDID's vertical range, with 50
 * millihertz of room: a timing's refresh is rounded, and a sink names the
 * range in whole hertz.
 */
static int
xe_native_refresh_in_range(
	const struct gpu_edid *edid,
	uint32_t refresh_millihz)
{
	uint64_t low;
	uint64_t high;

	/* The range in millihertz. */
	low = (uint64_t)edid->v_min_hz * 1000U;
	high = (uint64_t)edid->v_max_hz * 1000U;

	/* Below the range's lowest. */
	if (low > (uint64_t)refresh_millihz + GPU_DISPLAY_TIMING_SAME_MHZ)
		return 0;

	/* Above the range's highest. */
	if ((uint64_t)refresh_millihz > high + GPU_DISPLAY_TIMING_SAME_MHZ)
		return 0;

	/* Succeeded: inside the range. */
	return 1;
}

/*
 * Works out the lines a change to a vertical word is not started on: the
 * window of the firmware's registers with that word and no context
 * latency, at the firmware's pixel clock.  Returns 0, or EINVAL when none
 * can be made.
 */
static int
xe_native_refresh_window(
	const struct xe_native_firmware *firmware,
	uint32_t vertical,
	uint32_t pixel_khz,
	struct xe_native_evade *evade)
{
	struct xe_native_firmware copy;
	int error;

	/* The firmware's registers with the entry's vertical word and no context latency. */
	copy = *firmware;
	copy.vertical = vertical;
	copy.context_latency = 0U;

	/* Places the window. */
	error = drv_xe_native_evade_plan(&copy, pixel_khz, evade);
	if (error != 0)
		return error;

	/* Succeeded: the window is placed. */
	return 0;
}

/* Reports whether two timings have the same clock and every horizontal and vertical field. */
static int
xe_native_same_timing(
	const struct gpu_display_timing *first,
	const struct gpu_display_timing *second)
{
	/* The clock. */
	if (first->pixel_khz != second->pixel_khz)
		return 0;

	/* The line. */
	if (first->h_active != second->h_active || first->h_front != second->h_front)
		return 0;
	if (first->h_sync != second->h_sync || first->h_back != second->h_back)
		return 0;

	/* The frame. */
	if (first->v_active != second->v_active || first->v_front != second->v_front)
		return 0;
	if (first->v_sync != second->v_sync || first->v_back != second->v_back)
		return 0;

	/* Succeeded: the same timing. */
	return 1;
}

/*
 * Reports the plane's stride field for a stride in bytes: 64-byte units
 * for a linear surface, 128-byte tiles for Tile4, rounded up; 0 for an
 * empty stride or one past the largest the driver flips to.
 */
uint32_t
drv_xe_native_stride_field(
	uint32_t stride_bytes,
	int tile4)
{
	uint32_t unit;

	/* An empty or overlong stride is not taken. */
	if (stride_bytes == 0U || stride_bytes > XE_NATIVE_MAX_STRIDE)
		return 0U;

	/* The unit of the layout. */
	unit = XE_DE_PLANE_LINEAR_UNIT;
	if (tile4)
		unit = XE_DE_PLANE_TILE_UNIT;

	/* Succeeded: whole units, rounded up. */
	return (stride_bytes + unit - 1U) / unit;
}

/*
 * Reports nonzero when a frame can be scanned out where it lies.
 */
int
drv_xe_native_direct_fits(
	uint32_t plane_width,
	uint32_t plane_height,
	uint64_t object_bytes,
	uint64_t offset,
	uint32_t stride,
	uint32_t width,
	uint32_t height)
{
	uint64_t span;

	/* The frame must cover the plane, which shows its top-left part. */
	if (width < plane_width || height < plane_height)
		return 0;

	/* Its rows must be whole 64-byte units the plane takes, at least a plane's row long. */
	if ((stride % XE_DE_PLANE_LINEAR_UNIT) != 0U || stride > XE_NATIVE_MAX_STRIDE || stride < plane_width * XE_NATIVE_PIXEL_BYTES)
		return 0;

	/* It must start on a page. */
	if ((offset % XE_NATIVE_PAGE_BYTES) != 0U)
		return 0;

	/* Every row the plane reads must lie in the object. */
	span = (uint64_t)stride * plane_height;
	if (offset > object_bytes || span > object_bytes - offset)
		return 0;

	/* Succeeded: the plane can read the frame where it lies. */
	return 1;
}

/*
 * Reports nonzero when a Tile4 frame can be scanned out where it lies
 * through a display page table.
 */
int
drv_xe_native_tile4_fits(
	uint32_t plane_width,
	uint32_t plane_height,
	uint64_t object_bytes,
	uint64_t offset,
	uint32_t stride,
	uint32_t width,
	uint32_t height)
{
	uint64_t span;

	/* The frame must cover the plane, which shows its top-left part. */
	if (width < plane_width || height < plane_height)
		return 0;

	/* Its rows of tiles must be whole tiles across that the plane takes, at least a plane's row long. */
	if ((stride % XE_TILE4_ROW_BYTES) != 0U || stride > XE_NATIVE_MAX_STRIDE || stride < plane_width * XE_NATIVE_PIXEL_BYTES)
		return 0;

	/* It must start on a tile. */
	if ((offset % XE_TILE4_BYTES) != 0U)
		return 0;

	/* The table's rows must be the length the plane, given the stride, reads them at. */
	if (drv_xe_dpt_tile4_pitch(width, stride) == 0U)
		return 0;

	/* Every row of tiles of the frame must lie in the object. */
	span = (uint64_t)stride * xe_image_align(height, XE_TILE4_ROWS);
	if (offset > object_bytes || span > object_bytes - offset)
		return 0;

	/* Succeeded: the plane can read the frame where it lies. */
	return 1;
}

/*
 * Reports the bytes of the display page table that maps an image: an
 * entry per page the image's bytes span, rounded up to whole pages.
 */
uint64_t
drv_xe_native_dpt_bytes(
	uint64_t image_bytes)
{
	uint64_t pages;

	/* The pages the image spans. */
	pages = xe_image_align(image_bytes, XE_NATIVE_PAGE_BYTES) / XE_NATIVE_PAGE_BYTES;

	/* Succeeded: their entries in whole pages. */
	return xe_image_align(pages * XE_NATIVE_DPT_ENTRY_BYTES, XE_NATIVE_PAGE_BYTES);
}

/*
 * Fills a display page table with the entries of an image's pages, in
 * the GGTT's entry format.
 */
int
drv_xe_native_dpt_fill(
	uint64_t *table,
	uint64_t bus_address,
	uint64_t image_bytes,
	unsigned pat_index)
{
	uint64_t pages;
	uint64_t page;
	uint64_t entry;
	int error;

	/* The pages the image spans. */
	pages = xe_image_align(image_bytes, XE_NATIVE_PAGE_BYTES) / XE_NATIVE_PAGE_BYTES;

	/* One entry per page, in order. */
	for (page = 0U; page < pages; page++) {
		/* Encodes the page's entry. */
		error = drv_xe_ggtt_entry(bus_address + page * XE_NATIVE_PAGE_BYTES, pat_index, 0U, &entry);
		if (error != 0)
			return error;

		table[page] = entry;
	}

	/* Succeeded: the table maps every page of the image. */
	return 0;
}

/*
 * Works out the refresh in millihertz from frames counted over a time in
 * microseconds.
 */
uint32_t
drv_xe_native_refresh_from(
	uint32_t frames,
	uint64_t elapsed_us)
{
	uint64_t millihz;

	/* Nothing counted, or no time, tells nothing. */
	if (frames == 0U || elapsed_us == 0U)
		return 0U;

	/* Frames per second times 1000, rounded to the nearest. */
	millihz = ((uint64_t)frames * 1000000000ULL + elapsed_us / 2U) / elapsed_us;

	/* Succeeded: the refresh. */
	return (uint32_t)millihz;
}

/*
 * Extends the 32-bit frame counter to 64 bits: the counter's distance
 * from the low half of the last value, added to it, so a wrap of the
 * counter carries into the high half.
 */
uint64_t
drv_xe_native_count_extend(
	uint64_t last,
	uint32_t counter)
{
	uint32_t moved;

	/* How far the counter moved since the last value, modulo 2^32. */
	moved = counter - (uint32_t)last;

	/* Succeeded: the last value moved on as far. */
	return last + moved;
}

/*
 * Finds or makes the binding of a shared frame a plane of the given
 * extent reads where it lies.
 *
 * The frame must suit the plane in its layout (linear rows, or Tile4
 * through a display page table).  A frame bound already is flipped to
 * again; otherwise a free slot, or the one used longest ago that the
 * plane does not show (armed_surface), takes it, holding the frame's
 * pages while the plane may read them.  Both the panel and the external
 * outputs flip this way.  Returns 0 with the surface's GGTT address, or
 * the reason the frame is copied instead, in *refusal too (EINVAL for a
 * frame that does not fit, ENOSPC or the binding's error).
 */
int
drv_xe_direct_frame(
	struct xe_direct *direct,
	struct xe_user_object *frame,
	const struct xe_frame_layout *layout,
	uint32_t plane_width,
	uint32_t plane_height,
	uint32_t armed_surface,
	uint32_t *surface,
	const char **refusal)
{
	struct xe_direct_slot *slot;
	struct xe_direct_slot *oldest;
	struct xe_user_object *owner;
	unsigned index;
	int fits;
	int error;

	*refusal = "";

	/* The frame must be one the plane reads as it is, in its layout. */
	if (layout->tile4) {
		fits = drv_xe_native_tile4_fits(plane_width, plane_height, frame->bytes, layout->offset, layout->stride, layout->width, layout->height);
	} else {
		fits = drv_xe_native_direct_fits(plane_width, plane_height, frame->bytes, layout->offset, layout->stride, layout->width, layout->height);
	}
	if (!fits) {
		*refusal = "the frame's layout does not suit the plane";
		return EINVAL;
	}

	/* The pages' owner; an alias and its owner share one binding. */
	owner = frame;
	if (frame->alias_of != NULL)
		owner = frame->alias_of;

	/* A frame bound already is flipped to again. */
	direct->use_clock++;
	for (index = 0U; index < XE_DIRECT_SLOTS; index++) {
		slot = &direct->slots[index];
		if (slot->owner == owner &&
		    slot->offset == layout->offset &&
		    slot->stride == layout->stride &&
		    slot->tile4 == layout->tile4) {
			slot->used = direct->use_clock;
			*surface = (uint32_t)slot->ggtt_address;
			return 0;
		}
	}

	/* A free slot, or the one used longest ago that the plane does not show. */
	oldest = NULL;
	for (index = 0U; index < XE_DIRECT_SLOTS; index++) {
		slot = &direct->slots[index];
		if (slot->owner == NULL) {
			oldest = slot;
			break;
		}
		if ((uint32_t)slot->ggtt_address == armed_surface)
			continue;
		if (oldest == NULL || slot->used < oldest->used)
			oldest = slot;
	}
	if (oldest == NULL) {
		*refusal = "no slot for the frame";
		return ENOSPC;
	}
	if (oldest->owner != NULL)
		xe_direct_slot_free(direct, oldest);

	/* Binds the frame the way its layout is read. */
	error = xe_direct_bind(direct, owner, layout, plane_height, oldest);
	if (error != 0) {
		*refusal = "the frame could not be bound";
		return error;
	}

	/* The slot holds the pages while the plane may read them. */
	oldest->owner = drv_xe_user_object_hold(frame);
	oldest->offset = layout->offset;
	oldest->stride = layout->stride;
	oldest->tile4 = layout->tile4;
	oldest->used = direct->use_clock;
	*surface = (uint32_t)oldest->ggtt_address;

	/* Succeeded: the frame can be scanned out. */
	return 0;
}

/*
 * Frees every slot of a plane's direct frames: the bindings go and the
 * pages are let go.  The plane reads none of them any more.
 */
void
drv_xe_direct_free(
	struct xe_direct *direct)
{
	unsigned index;

	/* Each slot in use. */
	for (index = 0U; index < XE_DIRECT_SLOTS; index++) {
		if (direct->slots[index].owner != NULL)
			xe_direct_slot_free(direct, &direct->slots[index]);
	}
}

/* Reads the firmware's pipe and plane registers, writing nothing. */
static void
xe_native_read(
	struct xe_de *de,
	unsigned pipe,
	struct xe_native_firmware *firmware)
{
	uint32_t at;
	uint32_t scaler;
	unsigned index;

	/* The fields the start reads later are 0 until it does. */
	kern_memset(firmware, 0, sizeof(*firmware));

	/* The pipe's and its transcoder's registers sit at the same distance from pipe A's. */
	at = pipe * XE_DE_PLANE_PIPE_STRIDE;
	firmware->pipe = pipe;
	firmware->transcoder = drv_xe_de_read(de, XE_DE_TRANSCODER_CONFIG + at);
	firmware->ddi = drv_xe_de_read(de, XE_DE_DDI_FUNCTION + at);
	firmware->source = drv_xe_de_read(de, XE_DE_PIPE_SOURCE + at);
	firmware->horizontal = drv_xe_de_read(de, XE_DE_HORIZONTAL_TOTAL + at);
	firmware->vertical = drv_xe_de_read(de, XE_DE_VERTICAL_TOTAL + at);

	/* The transcoder's syncs and its variable refresh timing generator. */
	firmware->hsync = drv_xe_de_read(de, XE_DE_HORIZONTAL_SYNC + at);
	firmware->vsync = drv_xe_de_read(de, XE_DE_VERTICAL_SYNC + at);
	firmware->vrr_control = drv_xe_de_read(de, XE_DE_VRR_CONTROL + at);
	firmware->vrr_vmin = drv_xe_de_read(de, XE_DE_VRR_VMIN + at);
	firmware->vrr_vmax = drv_xe_de_read(de, XE_DE_VRR_VMAX + at);
	firmware->vrr_flipline = drv_xe_de_read(de, XE_DE_VRR_FLIPLINE + at);
	firmware->vrr_push = drv_xe_de_read(de, XE_DE_VRR_PUSH + at);

	/* The panel's self refresh and replay controls. */
	firmware->psr1 =drv_xe_de_read(de, XE_DE_PSR1_CONTROL + at);
	firmware->psr2 = drv_xe_de_read(de, XE_DE_PSR2_CONTROL + at);
	firmware->dp2 = drv_xe_de_read(de, XE_DE_DP2_CONTROL + at);

	/* The first plane's registers. */
	firmware->control = drv_xe_de_read(de, XE_DE_PLANE_CONTROL + at);
	firmware->stride = drv_xe_de_read(de, XE_DE_PLANE_STRIDE + at);
	firmware->position = drv_xe_de_read(de, XE_DE_PLANE_POSITION + at);
	firmware->size = drv_xe_de_read(de, XE_DE_PLANE_SIZE + at);
	firmware->surface = drv_xe_de_read(de, XE_DE_PLANE_SURFACE + at);
	firmware->offset = drv_xe_de_read(de, XE_DE_PLANE_OFFSET + at);

	/* The transcoder's vertical blank and set context latency, and the frame buffer compressor's control. */
	firmware->vblank = drv_xe_de_read(de, XE_DE_VERTICAL_BLANK + at);
	firmware->context_latency = drv_xe_de_read(de, XE_DE_CONTEXT_LATENCY + at);
	firmware->fbc_control = drv_xe_de_read(de, XE_DE_FBC_CONTROL);

	/* The pipe's scalers: the next pipe's are 2 KiB further, the second 256 bytes after the first. */
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		scaler = pipe * XE_DE_SCALER_PIPE_STRIDE + index * XE_DE_SCALER_STRIDE;
		firmware->scaler_control[index] = drv_xe_de_read(de, XE_DE_SCALER_CONTROL + scaler);
		firmware->scaler_position[index] = drv_xe_de_read(de, XE_DE_SCALER_POSITION + scaler);
		firmware->scaler_size[index] = drv_xe_de_read(de, XE_DE_SCALER_SIZE + scaler);
		firmware->scaler_vphase[index] = drv_xe_de_read(de, XE_DE_SCALER_VPHASE + scaler);
		firmware->scaler_hphase[index] = drv_xe_de_read(de, XE_DE_SCALER_HPHASE + scaler);
	}

	/* What the pipe's and the transcoder's power loses, which a cold light writes back. */
	firmware->dbox = drv_xe_de_read(de, XE_NATIVE_DBOX + at);
	firmware->clock_select = drv_xe_de_read(de, XE_NATIVE_CLOCK_SELECT + pipe * XE_NATIVE_CLOCK_SELECT_STRIDE);
	firmware->dp_tp = drv_xe_de_read(de, XE_NATIVE_DP_TP + at);
	firmware->ddi2 = drv_xe_de_read(de, XE_NATIVE_DDI_FUNCTION2 + at);
	firmware->msa = drv_xe_de_read(de, XE_NATIVE_MSA + at);
	firmware->m_n[0] = drv_xe_de_read(de, XE_NATIVE_DATA_M + at);
	firmware->m_n[1] = drv_xe_de_read(de, XE_NATIVE_DATA_N + at);
	firmware->m_n[2] = drv_xe_de_read(de, XE_NATIVE_LINK_M + at);
	firmware->m_n[3] = drv_xe_de_read(de, XE_NATIVE_LINK_N + at);
	firmware->hblank = drv_xe_de_read(de, XE_NATIVE_HBLANK + at);
	firmware->mult = drv_xe_de_read(de, XE_NATIVE_MULT + at);
	firmware->chicken_trans = drv_xe_de_read(de, XE_DE_CHICKEN_TRANS(pipe));
	firmware->transconf = drv_xe_de_read(de, XE_DE_TRANSCODER_CONFIG + at);
	firmware->pipe_misc = drv_xe_de_read(de, XE_NATIVE_PIPE_MISC + at);
	firmware->pipe_misc2 = drv_xe_de_read(de, XE_NATIVE_PIPE_MISC2 + at);
	firmware->pipe_chicken = drv_xe_de_read(de, XE_NATIVE_PIPE_CHICKEN + at);
	firmware->bottom = drv_xe_de_read(de, XE_NATIVE_BOTTOM_COLOR + at);
	firmware->gamma_mode = drv_xe_de_read(de, XE_NATIVE_GAMMA_MODE + pipe * XE_NATIVE_GAMMA_MODE_STRIDE);
	firmware->csc_mode = drv_xe_de_read(de, XE_NATIVE_CSC_MODE + pipe * XE_NATIVE_CSC_MODE_STRIDE);
	firmware->linetime = drv_xe_de_read(de, XE_NATIVE_LINETIME + pipe * XE_NATIVE_LINETIME_STRIDE);
	firmware->vrr_vsync = drv_xe_de_read(de, XE_NATIVE_VRR_VSYNC + at);
	firmware->emp_sdp = drv_xe_de_read(de, XE_NATIVE_EMP_SDP + at);
	firmware->plane_color = drv_xe_de_read(de, XE_DE_PLANE_COLOR + at);
}

/*
 * Reads what the panel's power loses that only the DC states held off
 * allow reading (the display engine's start holds them): what the wells
 * the driver took over left (the display buffer slices, the bandwidth
 * buddy, the arbiter's control), the two panel power sequencers and which
 * one runs the panel, the requesters of the power wells (the log), the
 * pipe DMC's control, the port's PHY buffers and clock, the C10 PHY's PLL
 * and the sink's DPCD.  A part that cannot be read is 0 with its mark
 * (c10_read, dpcd_read) 0, which the cold light replaces with the
 * standard's defaults; the start goes on.
 */
static void
xe_native_read_more(
	struct xe_native *native)
{
	struct xe_native_firmware *firmware;
	struct xe_cx0 phy;
	struct xe_de *de;
	uint32_t base;
	uint32_t word;
	unsigned index;
	int error;

	firmware = &native->firmware;
	de = &native->de;

	/* The display buffer slices that run (slice 0 always), the bandwidth buddy's four words and the arbiter's control, which the display core's power up puts back. */
	de->power->dbuf_slices = 1U;
	for (index = 0U; index < XE_NATIVE_DBUF_SLICES; index++) {
		if ((drv_xe_de_read(de, xe_native_dbuf_slice_register(index)) & XE_NATIVE_DBUF_POWER_STATE) != 0U)
			de->power->dbuf_slices |= 1U << index;
	}
	for (index = 0U; index < 2U; index++) {
		de->power->buddy[index * 2U] = drv_xe_de_read(de, XE_NATIVE_BUDDY + index * XE_NATIVE_BUDDY_STRIDE);
		de->power->buddy[index * 2U + 1U] = drv_xe_de_read(de, XE_NATIVE_BUDDY_MASK + index * XE_NATIVE_BUDDY_STRIDE);
	}
	de->power->arb2 = drv_xe_de_read(de, XE_DE_ARB_CONTROL2);

	/* The two panel power sequencers: status, control, on delays and off delays of each. */
	for (index = 0U; index < XE_NATIVE_PPS_COUNT; index++) {
		base = XE_NATIVE_PPS_BASE + index * XE_NATIVE_PPS_STRIDE;
		firmware->pps[index][0] = drv_xe_de_read(de, base);
		firmware->pps[index][1] = drv_xe_de_read(de, base + XE_NATIVE_PPS_CONTROL);
		firmware->pps[index][2] = drv_xe_de_read(de, base + XE_NATIVE_PPS_ON_DELAYS);
		firmware->pps[index][3] = drv_xe_de_read(de, base + XE_NATIVE_PPS_OFF_DELAYS);
	}

	/* The one whose power is on runs the panel, else the one with the VDD forced, else the first. */
	firmware->pps_index = XE_NATIVE_PPS_COUNT;
	for (index = 0U; index < XE_NATIVE_PPS_COUNT && firmware->pps_index == XE_NATIVE_PPS_COUNT; index++) {
		if ((firmware->pps[index][1] & XE_NATIVE_PPS_POWER_ON) != 0U)
			firmware->pps_index = index;
	}
	for (index = 0U; index < XE_NATIVE_PPS_COUNT && firmware->pps_index == XE_NATIVE_PPS_COUNT; index++) {
		if ((firmware->pps[index][1] & XE_NATIVE_PPS_FORCE_VDD) != 0U)
			firmware->pps_index = index;
	}
	if (firmware->pps_index == XE_NATIVE_PPS_COUNT) {
		firmware->pps_index = 0U;
		kern_logf("xe: display: neither panel power sequencer has the panel's power on; the first is used\n");
	}

	/* Who asks for the power wells, for the log only: the firmware, the driver, the KVMR and the debug requests. */
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: display: power well requests: firmware 0x%08x, driver 0x%08x, KVMR 0x%08x, debug 0x%08x\n",
			(unsigned)drv_xe_de_read(de, XE_DE_WELL_FIRMWARE),
			(unsigned)drv_xe_de_read(de, XE_DE_WELL_DRIVER),
			(unsigned)drv_xe_de_read(de, XE_NATIVE_WELL_KVMR),
			(unsigned)drv_xe_de_read(de, XE_NATIVE_WELL_DEBUG));

	/* The pipe DMC's control, the port's clock, the PHY's buffer controls (the lane reversal and the width in the first), the DDI's buffer and clock valid frequency, and the transcoder's ALPM control. */
	firmware->pipedmc = drv_xe_de_read(de, XE_NATIVE_PIPEDMC_CONTROL);
	firmware->port_clock = drv_xe_de_read(de, drv_xe_cx0_register(drv_xe_de_traits(de), XE_PORT_A, XE_CX0_REGISTER_CLOCK));
	for (index = 0U; index < XE_NATIVE_PORT_BUFS; index++)
		firmware->port_buf[index] = drv_xe_de_read(de, drv_xe_cx0_register(drv_xe_de_traits(de), XE_PORT_A, XE_CX0_REGISTER_BUF_CTL1 + index));
	firmware->ddi_buf = drv_xe_de_read(de, XE_NATIVE_DDI_BUF);
	firmware->ddi_valfreq = drv_xe_de_read(de, XE_NATIVE_DDI_VALFREQ);
	firmware->alpm = drv_xe_de_read(de, XE_NATIVE_ALPM + firmware->pipe * XE_DE_PLANE_PIPE_STRIDE);

	/* The C10 PHY's PLL, read from lane 0; a bus that does not answer leaves it unread. */
	word = (firmware->port_buf[0] & XE_NATIVE_PORT_REVERSAL) != 0U ? 1U : 0U;
	error = drv_xe_cx0_init(&phy, de, XE_PORT_A, XE_CX0_BOTH_LANES, word);
	if (error == 0)
		error = drv_xe_cx0_c10_readout(&phy, &firmware->c10);
	firmware->c10_read = (error == 0) ? 1U : 0U;
	if (error != 0) {
		kern_memset(&firmware->c10, 0, sizeof(firmware->c10));
		kern_logf("xe: display: the C10 PHY's PLL could not be read (%d)\n", error);
	}

	/* The sink's DPCD over the panel's AUX channel. */
	firmware->dpcd_read = (xe_native_read_dpcd(native) == 0) ? 1U : 0U;
	if (firmware->dpcd_read == 0U) {
		kern_memset(firmware->dpcd_caps, 0, sizeof(firmware->dpcd_caps));
		kern_memset(firmware->dpcd_rates, 0, sizeof(firmware->dpcd_rates));
		firmware->dpcd_lanes = 0U;
		firmware->dpcd_spread = 0U;
		firmware->dpcd_coding = 0U;
		firmware->dpcd_rate_select = 0U;
		firmware->dpcd_alpm = 0U;
		kern_logf("xe: display: the sink's DPCD could not be read\n");
	}

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: display: kept for a cold light: PPS %u (0x%08x), C10 %s, SSC %u, reversal %u, rate select %u, DBUF 0x%x\n",
			firmware->pps_index,
			(unsigned)firmware->pps[firmware->pps_index][1],
			(firmware->c10_read != 0U) ? "read" : "not read",
			(unsigned)(firmware->port_clock & XE_NATIVE_PORT_SSC_PLLB),
			(unsigned)word,
			(unsigned)firmware->dpcd_rate_select,
			(unsigned)de->power->dbuf_slices);
}

/*
 * Reads the sink's DPCD over the panel's AUX channel A: the receiver
 * capabilities and the rates the link may use, the lane count and
 * enhanced framing, the spread, the coding, the rate select and the ALPM
 * word.  The channel's power is asked for when it was not, and let go
 * again after.  Returns 0, or the channel's error with the fields as far
 * as they were read.
 */
static int
xe_native_read_dpcd(
	struct xe_native *native)
{
	struct xe_native_firmware *firmware;
	uint8_t byte;
	int was_on;
	int error;

	firmware = &native->firmware;

	/* The channel. */
	error = drv_xe_aux_init(&native->aux, &native->de, XE_AUX_A);
	if (error != 0)
		return error;

	/* Its power is asked for if nobody has. */
	was_on = (drv_xe_de_read(&native->de, native->aux.control) & XE_NATIVE_AUX_POWER_REQUEST) != 0U;
	if (!was_on)
		drv_xe_aux_power(&native->aux, 1);

	/* The capabilities, the rates, then the link's bytes; the first that fails ends the reads. */
	error = drv_xe_aux_dpcd(&native->aux, 0, XE_NATIVE_DPCD_CAPS, firmware->dpcd_caps, sizeof(firmware->dpcd_caps));
	if (error == 0)
		error = drv_xe_aux_dpcd(&native->aux, 0, XE_NATIVE_DPCD_RATES, firmware->dpcd_rates, sizeof(firmware->dpcd_rates));
	if (error == 0) {
		error = drv_xe_aux_dpcd(&native->aux, 0, XE_NATIVE_DPCD_LANES, &byte, 1U);
		firmware->dpcd_lanes = byte;
	}
	if (error == 0) {
		error = drv_xe_aux_dpcd(&native->aux, 0, XE_NATIVE_DPCD_SPREAD, &byte, 1U);
		firmware->dpcd_spread = byte;
	}
	if (error == 0) {
		error = drv_xe_aux_dpcd(&native->aux, 0, XE_NATIVE_DPCD_CODING, &byte, 1U);
		firmware->dpcd_coding = byte;
	}
	if (error == 0) {
		error = drv_xe_aux_dpcd(&native->aux, 0, XE_NATIVE_DPCD_RATE_SELECT, &byte, 1U);
		firmware->dpcd_rate_select = byte;
	}
	if (error == 0) {
		error = drv_xe_aux_dpcd(&native->aux, 0, XE_NATIVE_DPCD_ALPM, &byte, 1U);
		firmware->dpcd_alpm = byte;
	}

	/* The power is as it was. */
	if (!was_on)
		drv_xe_aux_power(&native->aux, 0);
	return error;
}

/*
 * Reads the first plane's and the cursor's watermark words and buffer
 * ranges as they are now: the end of the start, after the cursor's part
 * was planned and the plane's buffer made smaller to hold it.  The cold
 * light writes these back (not the firmware's, which would overlap the
 * cursor's part).  The words are in the order of XE_NATIVE_WM_*.
 */
static void
xe_native_read_rest(
	struct xe_native *native)
{
	unsigned index;

	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++) {
		native->rest.plane_wm[index] = drv_xe_de_read(&native->de, xe_native_wm_register(index) + native->plane_offset);
		native->rest.cursor_wm[index] = drv_xe_de_read(&native->de, xe_native_cursor_wm_register(index) + native->plane_offset);
	}
	native->rest.plane_buf = drv_xe_de_read(&native->de, XE_DE_PLANE_BUFFER + native->plane_offset);
	native->rest.cursor_buf = drv_xe_de_read(&native->de, XE_DE_CURSOR_BUFFER + native->plane_offset);
}

/* Reports the register of a display buffer slice's control. */
static uint32_t
xe_native_dbuf_slice_register(
	unsigned slice)
{
	static const uint32_t registers[XE_NATIVE_DBUF_SLICES] = { 0x45008U, 0x44fe8U, 0x44300U, 0x44304U };

	return registers[slice % XE_NATIVE_DBUF_SLICES];
}

/* Reports the register of a cursor watermark word (from pipe A's) in the order of XE_NATIVE_WM_*. */
static uint32_t
xe_native_cursor_wm_register(
	unsigned word)
{
	if (word == XE_NATIVE_WM_TRANS)
		return XE_DE_CURSOR_WM_TRANS;
	if (word == XE_NATIVE_WM_SAGV)
		return XE_DE_CURSOR_WM_SAGV;
	if (word == XE_NATIVE_WM_SAGV_TRANS)
		return XE_DE_CURSOR_WM_SAGV_TRANS;
	return XE_DE_CURSOR_WM + word * 4U;
}

/*
 * Chooses the panel's pipe among those the firmware left lit and puts its
 * plane first in the device's list, which the rest of the display takes as
 * the panel's.  Writes no register.  Returns 0, or ENOENT when no lit pipe
 * is known to be the panel's, or when, with more than one lit plane, the
 * panel's reads other stolen memory than the loader's framebuffer.
 */
static int
xe_native_choose(
	struct xe_device *device,
	struct xe_de *probe,
	const struct xe_bootfb_layout *layout,
	struct xe_firmware_pipe *pipes)
{
	struct xe_memory *memory;
	struct xe_firmware_plane swapped;
	uint64_t offset;
	unsigned panel;
	unsigned found;
	unsigned index;
	int shown;

	memory = &device->memory;

	/* The pipes are read into an array sized for the planes the start keeps. */
	if (device->display->pipe_count > XE_FIRMWARE_PLANES_MAX) {
		kern_logf("xe: display: %u pipes are more than the driver reads; the copies stay\n", device->display->pipe_count);
		return ENOENT;
	}

	/* Reads every pipe and chooses the panel's. */
	drv_xe_firmware_pipes_read(probe, pipes, device->display->pipe_count);
	panel = drv_xe_firmware_pipes_panel(pipes, device->display->pipe_count);

	/* The panel's plane among those the start kept; no pipe has the number of no pipe. */
	found = memory->plane_count;
	for (index = 0U; index < memory->plane_count; index++) {
		if (memory->planes[index].pipe == panel)
			found = index;
	}
	if (found == memory->plane_count) {
		kern_logf("xe: display: %u lit planes, none known to be the panel's; the copies stay\n", memory->plane_count);
		return ENOENT;
	}

	/* With more than one lit plane, the panel's must show the loader's framebuffer. */
	offset = layout->fb_physical - memory->stolen_bus_base;
	shown = drv_xe_firmware_pipes_framebuffer(found, memory->plane_count, memory->planes[found].stolen_known, memory->planes[found].stolen_offset, offset);
	if (!shown) {
		kern_logf("xe: display: the panel's plane reads stolen offset 0x%llx, the framebuffer is at 0x%llx; the copies stay\n",
		    (unsigned long long)memory->planes[found].stolen_offset,
		    (unsigned long long)offset);
		return ENOENT;
	}

	/* The panel's plane already first needs no change. */
	if (found == 0U)
		return 0;

	/* Puts the panel's plane first. */
	swapped = memory->planes[0];
	memory->planes[0] = memory->planes[found];
	memory->planes[found] = swapped;

	/* Succeeded: the first plane is the panel's. */
	return 0;
}

/*
 * Stops the pipes the firmware lit besides the panel's, when there are
 * any, so their ports are free for the external outputs.  The DC states
 * are held off and the power wells are the driver's.
 */
static void
xe_native_stop_others(
	struct xe_native *native,
	const struct xe_firmware_pipe *pipes)
{
	struct xe_device *device;
	struct xe_ports ports;
	unsigned panel;
	unsigned count;
	unsigned pipe;
	unsigned others;

	device = native->device;
	panel = native->firmware.pipe;
	count = device->display->pipe_count;

	/* Looks for a pipe besides the panel's that is on. */
	others = 0U;
	for (pipe = 0U; pipe < count; pipe++) {
		if (pipe == panel)
			continue;
		if (pipes[pipe].plane_on != 0U || pipes[pipe].transcoder_on != 0U)
			others = 1U;
	}
	if (others == 0U)
		return;

	/* Stops them, the VBT's ports saying what each is wired to; without a VBT the list is empty and the DDI alone says. */
	(void)drv_xe_ports_read(device, &ports);
	drv_xe_firmware_pipes_stop(&native->de, pipes, count, panel, &ports);
}

/*
 * Starts the display engine's power and the DMC: the DC states held off,
 * the lit wells taken over, the DMC's file read, parsed and loaded, and
 * the version's DC states allowed once it is.  A missing or refused DMC
 * leaves the DC states off and the display running.  Returns 0 (the DC
 * states still held off, which the caller lets go), or EIO when a lit
 * well does not stay on.
 */
static int
xe_native_core_start(
	struct xe_native *native)
{
	struct xe_device *device;
	struct xe_firmware file;
	uint32_t taken;
	int error;

	device = native->device;

	/* The display engine, with the wake lock where the version uses it, and its DC states off. */
	drv_xe_de_init(&native->de, &device->gts[XE_GT_PRIMARY].mmio, &device->de_power);
	drv_xe_de_dc_off_get(&native->de, XE_DC_START);

	/* The wells the firmware lit become the driver's. */
	error = drv_xe_de_wells_take(&native->de, &taken);
	if (error != 0) {
		drv_xe_de_dc_off_put(&native->de, XE_DC_START);
		return EIO;
	}

	/*
	 * Power well 1 is the driver's too: the firmware may hold its
	 * request in the driver's word, where the takeover does not see it,
	 * and the display core's power down turns it off through the
	 * driver's request.
	 */
	error = drv_xe_de_well_on(&native->de, XE_DE_WELL_1);
	if (error != 0) {
		drv_xe_de_dc_off_put(&native->de, XE_DC_START);
		return EIO;
	}

	/*
	 * The PHYs are let go as the core's init does, in case the firmware
	 * left them latched (display 14).
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/
	 * intel_display_power.c lines 1685 to 1687.
	 */
	drv_xe_de_phy_hold(&native->de, 0);

	/* Without a DMC file the DC states stay off. */
	drv_xe_dmc_init(&native->dmc);
	error = drv_xe_firmware_request(&file, device->family_info->dmc_file);
	if (error != 0) {
		kern_logf("xe: display: no DMC (%s: %d); the DC states stay off\n", device->family_info->dmc_file, error);
		return 0;
	}

	/* The programs are copied into storage the size of the file. */
	native->store.bytes = kern_calloc(1U, file.size);
	native->store.room = file.size;
	native->store.used = 0U;
	if (native->store.bytes == NULL) {
		native->store.room = 0U;
		drv_xe_firmware_release(&file);
		kern_logf("xe: display: no memory for the DMC; the DC states stay off\n");
		return 0;
	}

	/* Parses the file for the display's revision. */
	error = drv_xe_dmc_parse(&native->dmc, device->display_version.revision, device->display->dmc_max_bytes, file.data, file.size, &native->store);
	drv_xe_firmware_release(&file);
	if (error != 0) {
		kern_logf("xe: display: the DMC file was refused (%d, file %d/0x%x, main %d); the DC states stay off\n",
		    error,
		    native->dmc.file_refused,
		    (unsigned)native->dmc.file_found,
		    native->dmc.program[XE_DMC_MAIN].refused);
		return 0;
	}

	/* Loads the programs; the version's DC states are allowed once the main program reads back. */
	drv_xe_dmc_load(&native->dmc, &native->de);
	if (native->dmc.loaded == 0) {
		kern_logf("xe: display: the DMC did not load (read back 0x%08x); the DC states stay off\n", (unsigned)native->dmc.main_readback);
		return 0;
	}
	drv_xe_de_dc_allow(&native->de, device->display->dc_allowed);

	/* Succeeded: the power is the driver's and the DMC runs. */
	return 0;
}

/*
 * Measures the refresh: the pipe's frame counter is read, the driver
 * sleeps a while, and the frames counted over the time slept give the
 * rate.  Returns 0, or EIO when the counter does not move (the pipe does
 * not scan out).
 */
static int
xe_native_measure(
	struct xe_native *native)
{
	uint32_t first;
	uint32_t last;
	uint64_t started;
	uint64_t ended;

	/* The counter, the time slept, the counter again. */
	first = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
	started = clock_ticks();
	sched_sleep(started + kern_ms_to_ticks(XE_NATIVE_MEASURE_MS));
	ended = clock_ticks();
	last = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);

	/* The rate of the frames counted. */
	native->refresh_millihz = drv_xe_native_refresh_from(last - first, kern_ticks_to_us(ended - started));
	if (native->refresh_millihz == 0U) {
		kern_logf("xe: display: the pipe's frame counter did not move (0x%08x); the copies stay\n", (unsigned)first);
		return EIO;
	}

	/* The count starts from the counter. */
	native->frame_count = last;
	native->counter_last = last;

	/* Succeeded: the refresh is known. */
	return 0;
}

/*
 * Makes the two buffers: the plane's extent with rows of whole 64-byte
 * units, zeroed and written back, bound into the GGTT with the uncached
 * page attribute.  Returns 0, or the allocation's or the binding's error.
 */
static int
xe_native_buffers(
	struct xe_native *native)
{
	struct xe_device *device;
	unsigned pat_index;
	unsigned index;
	int error;

	device = native->device;

	/* Rows of whole 64-byte units, and the attribute the display reads through. */
	native->buffer_stride = (native->width * XE_NATIVE_PIXEL_BYTES + XE_DE_PLANE_LINEAR_UNIT - 1U) & ~(XE_DE_PLANE_LINEAR_UNIT - 1U);
	pat_index = device->gts[XE_GT_PRIMARY].graphics->pat_kernel_uncached;

	/* Each buffer: made, written back, bound. */
	for (index = 0U; index < 2U; index++) {
		error = drv_xe_object_create(device, (uint64_t)native->buffer_stride * native->height, &native->buffers[index]);
		if (error != 0) {
			kern_logf("xe: display: no memory for a %ux%u buffer: %d; the copies stay\n", native->width, native->height, error);
			return error;
		}
		drv_xe_cpu_flush(native->buffers[index].buffer.address, (size_t)native->buffers[index].bytes);
		error = drv_xe_object_bind(device, &native->buffers[index], pat_index);
		if (error != 0) {
			kern_logf("xe: display: a buffer could not be bound: %d; the copies stay\n", error);
			return error;
		}
	}

	/* The first buffer is the first the plane is flipped to. */
	native->back = 0U;

	/* Succeeded: the buffers are ready. */
	return 0;
}

/*
 * Arms a flip of the plane to a surface: the stride (64-byte units for
 * linear rows, tiles for Tile4) and the control (the firmware's, with the
 * frame's byte order and layout) first, then the surface, whose write arms
 * the double-buffered registers for the next vertical blank.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_noarm(), icl_plane_update_arm(): PLANE_SURF written
 * last).
 */
static void
xe_native_arm(
	struct xe_native *native,
	uint32_t surface,
	uint32_t stride_bytes,
	uint32_t format,
	int tile4)
{
	uint32_t control;
	uint32_t stride;
	uint32_t at;

	/* The plane the desktop is on: the first one unless the overlay moved it. */
	at = xe_native_plane_at(native, native->desktop_plane);

	/* The firmware's control, linear or Tile4, with R in the low byte for an RGBA frame. */
	control = native->firmware.control & ~(XE_DE_PLANE_RGB_ORDER | XE_DE_PLANE_TILING_MASK);
	if (tile4)
		control |= XE_DE_PLANE_TILING_4;
	if (format == GPU_PIXEL_RGBA8888)
		control |= XE_DE_PLANE_RGB_ORDER;
	stride = drv_xe_native_stride_field(stride_bytes, tile4);

	/* The stride and the control, then the surface that arms them. */
	drv_xe_de_write(&native->de, XE_DE_PLANE_STRIDE + at, stride);
	drv_xe_de_write(&native->de, XE_DE_PLANE_CONTROL + at, control);
	drv_xe_de_write(&native->de, XE_DE_PLANE_SURFACE + at, surface & XE_DE_PLANE_SURFACE_MASK);

	/* The flip is armed and not yet seen latched, on the plane it was written to; that plane shows it. */
	native->armed_surface = surface & XE_DE_PLANE_SURFACE_MASK;
	native->armed_latched = 0U;
	native->latch_plane = native->desktop_plane;
	native->shown_surface = native->armed_surface;

	/* What was armed, for the record a sleep or a power off keeps of the frame shown. */
	native->armed_valid = 1U;
	native->armed_stride = stride_bytes;
	native->armed_format = format;
	native->armed_tile4 = tile4 != 0 ? 1U : 0U;
	native->armed_buffer = 2U;
	if (surface == (uint32_t)native->buffers[0].ggtt_address)
		native->armed_buffer = 0U;
	else if (surface == (uint32_t)native->buffers[1].ggtt_address)
		native->armed_buffer = 1U;
}

/*
 * Waits until the armed surface is the live one, reading it every
 * millisecond for at most timeout_ms.  Returns 0 (the tick of the latch
 * recorded), or ETIMEDOUT.
 */
static int
xe_native_wait_latch(
	struct xe_native *native,
	uint64_t timeout_ms)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t live;
	uint32_t at;

	/* A latch already seen needs no read. */
	if (native->armed_latched != 0U)
		return 0;

	/* The plane whose live surface tells the armed surface latched (an update's latch plane is not always the desktop's). */
	at = xe_native_plane_at(native, native->latch_plane);

	/* Reads the live surface until it is the armed one or the time runs out. */
	deadline = clock_ticks() + kern_ms_to_ticks(timeout_ms);
	for (;;) {
		/* The armed surface is scanned out. */
		live = drv_xe_de_read(&native->de, XE_DE_PLANE_LIVE + at) & XE_DE_PLANE_SURFACE_MASK;
		if (live == native->armed_surface)
			break;

		/* The time ran out. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(XE_NATIVE_POLL_MS));
	}

	/* The flip latched now. */
	native->armed_latched = 1U;
	native->latched_tick = clock_ticks();

	/* Succeeded: the armed surface is on the screen. */
	return 0;
}

/*
 * Finds or makes the binding of a shared frame the plane reads where it
 * lies.  Returns 0 with the surface's GGTT address, or the reason the
 * frame is copied instead (EINVAL for a frame that does not fit, ENOSPC
 * or the binding's error).
 */
static int
xe_native_direct(
	struct xe_native *native,
	struct xe_user_object *frame,
	const struct xe_frame_layout *layout,
	uint32_t *surface)
{
	const char *refusal;
	int error;

	/* The binding, found or made for the plane's extent; the one the desktop's plane shows keeps its place. */
	error = drv_xe_direct_frame(&native->direct,
				    frame,
				    layout,
				    native->width,
				    native->height,
				    native->shown_surface,
				    surface,
				    &refusal);
	if (error != 0) {
		xe_native_way(native, 2U, refusal);
		return error;
	}

	/* Succeeded: the frame can be scanned out. */
	xe_native_way(native, 1U, "");
	return 0;
}

/*
 * Copies the frame's top-left part the plane shows into the buffer the
 * plane does not show, then writes the copied lines back.  The plane
 * takes the frame's byte order, so the pixels go as they are: a linear
 * frame's rows whole, a Tile4 frame's rows in runs of 16 bytes gathered
 * from its tiles.
 */
static void
xe_native_copy(
	struct xe_native *native,
	const struct xe_user_object *frame,
	const struct xe_frame_layout *layout)
{
	const uint8_t *start;
	uint8_t *buffer;
	uint8_t *row_start;
	uint64_t span;
	uint32_t copy_width;
	uint32_t copy_height;
	uint32_t row_bytes;
	uint32_t run;
	uint32_t row;
	uint32_t x;

	/* The part both have. */
	copy_width = layout->width;
	if (copy_width > native->width)
		copy_width = native->width;
	copy_height = layout->height;
	if (copy_height > native->height)
		copy_height = native->height;
	row_bytes = copy_width * XE_NATIVE_PIXEL_BYTES;

	/* The frame's bytes the copy reads: its rows, or its rows of tiles. */
	start = (const uint8_t *)frame->address + layout->offset;
	span = (uint64_t)layout->stride * copy_height;
	if (layout->tile4)
		span = (uint64_t)layout->stride * xe_image_align(copy_height, XE_TILE4_ROWS);

	/* The frame's lines the GPU wrote without snooping are dropped first. */
	if (frame->write_combine != 0U)
		drv_xe_cpu_flush(start, (size_t)span);

	/* Every row, then the buffer's lines written back for the display. */
	buffer = native->buffers[native->back].buffer.address;
	for (row = 0U; row < copy_height; row++) {
		row_start = buffer + (size_t)row * native->buffer_stride;

		/* A linear row goes whole. */
		if (!layout->tile4) {
			kern_memcpy(row_start, start + (size_t)row * layout->stride, (size_t)row_bytes);
			continue;
		}

		/* A Tile4 row goes in runs of 16 bytes, each from its place in the tiles. */
		for (x = 0U; x < row_bytes; x += XE_TILE4_RUN_BYTES) {
			run = row_bytes - x;
			if (run > XE_TILE4_RUN_BYTES)
				run = XE_TILE4_RUN_BYTES;
			kern_memcpy(row_start + x, start + xe_tile4_offset(layout->stride, x, row), (size_t)run);
		}
	}
	drv_xe_cpu_flush(buffer, (size_t)native->buffer_stride * copy_height);
	xe_native_way(native, 2U, "an ordinary frame");
}

/*
 * Puts the first plane back on the firmware's framebuffer, and the pipe
 * back to the firmware's source and scalers when it was switched to the
 * panel's extent.  The panel's extent is left in a window, plane first.
 */
static void
xe_native_restore(
	struct xe_native *native)
{
	int error;

	/* The firmware's timing and variable refresh timing generator first, when a change of the refresh moved them. */
	xe_native_restore_refresh(native);

	/* A pipe never switched needs the plane only. */
	if (native->panel_mode == 0U) {
		xe_native_restore_plane(native);
		return;
	}

	/* The writes are made in a window; without one they are made all the same, in the same order. */
	error = xe_native_window_enter(native, &native->evade, 0);
	if (error == 0) {
		xe_native_restore_panel(native);
		(void)xe_native_window_exit(native, 1);
	} else {
		kern_logf("xe: display: no switch window; the firmware's pipe is put back unaligned\n");
		drv_xe_native_plane_hold(native->device);
		xe_native_restore_panel(native);
		drv_xe_native_plane_release(native->device);
	}

	/* The pipe is the firmware's from here. */
	native->panel_mode = 0U;
}

/*
 * Writes the firmware's timing back when a refresh change moved it, and
 * starts the variable refresh timing generator a change stopped, before
 * the pipe's source, scalers and plane go back.
 */
static void
xe_native_restore_refresh(
	struct xe_native *native)
{
	/* The transcoder runs another refresh: the firmware's timing goes back, two frames waited for. */
	if (native->refresh_index != native->refreshes.firmware)
		xe_native_timing_restore(native, &native->refreshes.modes[native->refresh_index]);

	/* The generator the change stopped runs again as the firmware left it. */
	if (native->vrr_off != 0U)
		xe_native_vrr_start(native);
}

/*
 * Writes a listed refresh's vertical sync, blank and total, the total
 * last, so every frame between has its sync inside the frame it is part
 * of.  The caller holds the plane's lock (a window, or the plane held).
 */
static void
xe_native_timing_write(
	struct xe_native *native,
	const struct xe_native_refresh *entry)
{
	/* The sync first, then the blank, then the total that sets the frame's length. */
	drv_xe_de_write(&native->de, XE_DE_VERTICAL_SYNC + native->plane_offset, entry->vsync);
	drv_xe_de_write(&native->de, XE_DE_VERTICAL_BLANK + native->plane_offset, entry->vblank);
	drv_xe_de_write(&native->de, XE_DE_VERTICAL_TOTAL + native->plane_offset, entry->vertical);
}

/*
 * Puts the firmware's refresh's timing back over the one running: written
 * in the running refresh's window, or, with no window to be had, without
 * one; two frames are waited for.  The firmware's refresh is the panel's
 * from here, and the switch's window follows the frame's length.
 */
static void
xe_native_timing_restore(
	struct xe_native *native,
	const struct xe_native_refresh *running)
{
	const struct xe_native_refresh *entry;
	int error;

	entry = &native->refreshes.modes[native->refreshes.firmware];

	/* The writes are made in a window; without one they are made all the same. */
	error = xe_native_window_enter(native, &running->timing_evade, 1);
	if (error == 0) {
		xe_native_timing_write(native, entry);
		(void)xe_native_window_exit(native, 0);
	} else {
		kern_logf("xe: display: no window for the refresh change; the firmware's timing is put back unaligned\n");
		drv_xe_native_plane_hold(native->device);
		xe_native_timing_write(native, entry);
		drv_xe_native_plane_release(native->device);
	}

	/* The firmware's timing takes effect at the end of the frame it was written in. */
	xe_native_wait_frames(native, 2U);

	/* The firmware's refresh is the panel's. */
	xe_native_refresh_firmware(native);
}

/*
 * Makes the firmware's refresh the panel's: the refresh the transcoder
 * runs and its rate, and the vertical total the two switch windows are
 * planned for.  The registers are not written.
 */
static void
xe_native_refresh_firmware(
	struct xe_native *native)
{
	const struct xe_native_refresh *entry;

	entry = &native->refreshes.modes[native->refreshes.firmware];

	/* The refresh the transcoder runs. */
	native->refresh_index = native->refreshes.firmware;
	native->refresh_now = entry->refresh_millihz;

	/* The windows follow the frame's length (a window that was not planned stays so). */
	if (native->evade.vtotal != 0U)
		native->evade.vtotal = (entry->vertical >> 16) + 1U;
	if (native->planes_evade.vtotal != 0U)
		native->planes_evade.vtotal = (entry->vertical >> 16) + 1U;
}

/*
 * Stops the variable refresh timing generator the firmware runs at one
 * fixed refresh: the control without its enable, a wait for the live
 * enable to clear, then the push control 0.  Returns 0 with the generator
 * stopped, or ETIMEDOUT with the control as the firmware left it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_disable() of a
 * display before 30).
 */
static int
xe_native_vrr_stop(
	struct xe_native *native)
{
	uint32_t last;
	int error;

	/* The enable goes first. */
	drv_xe_de_write(&native->de, XE_DE_VRR_CONTROL + native->plane_offset, native->firmware.vrr_control & ~XE_DE_VRR_ENABLE);

	/* The generator is stopped when its live enable clears. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, XE_DE_VRR_STATUS + native->plane_offset, XE_DE_VRR_LIVE, 0U, XE_NATIVE_VRR_WAIT_US, &last);
	if (error != 0) {
		drv_xe_de_write(&native->de, XE_DE_VRR_CONTROL + native->plane_offset, native->firmware.vrr_control);
		kern_logf("xe: display: the variable refresh timing generator did not stop (status 0x%08x); its control is put back\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/* Then the push control goes. */
	drv_xe_de_write(&native->de, XE_DE_VRR_PUSH + native->plane_offset, 0U);
	native->vrr_off = 1U;
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: the variable refresh timing generator is stopped for the refresh change\n");

	/* Succeeded: the legacy timing generator makes the frames. */
	return 0;
}

/*
 * Starts the variable refresh timing generator a change stopped, as the
 * firmware left it: the push control, then the control, then a wait for
 * the live enable.  A generator that does not run is logged, not failed:
 * the legacy timing generator makes the firmware's frames all the same.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_enable(): the push
 * control before the control).
 */
static void
xe_native_vrr_start(
	struct xe_native *native)
{
	uint32_t last;
	int error;

	/* The push control, then the control. */
	drv_xe_de_write(&native->de, XE_DE_VRR_PUSH + native->plane_offset, native->firmware.vrr_push);
	drv_xe_de_write(&native->de, XE_DE_VRR_CONTROL + native->plane_offset, native->firmware.vrr_control);

	/* The generator runs when its live enable is set. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, XE_DE_VRR_STATUS + native->plane_offset, XE_DE_VRR_LIVE, XE_DE_VRR_LIVE, XE_NATIVE_VRR_WAIT_US, &last);
	if (error == 0)
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: the variable refresh timing generator runs again as the firmware left it\n");
	else
		kern_logf("xe: display: the variable refresh timing generator did not run again (status 0x%08x); the panel stays on the legacy timing generator\n", (unsigned)last);

	/* Either way the firmware's registers are back; another change stops the generator again. */
	native->vrr_off = 0U;
}

/*
 * A change that did not take: the firmware's timing goes back when the
 * transcoder runs another (written over the running refresh's window),
 * the firmware's refresh becomes the only one listed, and the watch for an
 * underrun ends.  The generator a change stopped stays stopped: the end of
 * the lease starts it.
 */
static void
xe_native_refresh_fail(
	struct xe_native *native,
	const struct xe_native_refresh *target,
	const struct xe_native_refresh *running,
	int written,
	const char *why,
	uint32_t measured)
{
	const struct xe_native_refresh *entry;

	entry = &native->refreshes.modes[native->refreshes.firmware];

	/* The firmware's timing goes back when the target's was written or another's runs. */
	if (written != 0 || running != entry)
		xe_native_timing_restore(native, running);
	native->refresh_dropped = 1U;
	xe_native_underrun_end(native, NULL, 0U, 0U, 0U, 0U, 0U);

	kern_logf("xe: display: the change to %u mHz did not take (%s, measured %u mHz); the panel is back at %u mHz, the only refresh offered until the next boot\n",
	    (unsigned)target->refresh_millihz,
	    why,
	    (unsigned)measured,
	    (unsigned)entry->refresh_millihz);
}

/*
 * Measures the refresh over a time: the pipe's frame counter is read, the
 * driver sleeps, and the frames counted over the time slept give the
 * rate.  Returns the refresh in millihertz, 0 when none was counted.
 */
static uint32_t
xe_native_measure_for(
	struct xe_native *native,
	unsigned milliseconds)
{
	uint32_t first;
	uint32_t last;
	uint64_t started;
	uint64_t ended;

	/* The counter, the time slept, the counter again. */
	first = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
	started = clock_ticks();
	sched_sleep(started + kern_ms_to_ticks(milliseconds));
	ended = clock_ticks();
	last = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);

	/* Succeeded: the rate of the frames counted. */
	return drv_xe_native_refresh_from(last - first, kern_ticks_to_us(ended - started));
}

/* Arms the flip back to the firmware's framebuffer, with the firmware's stride and control. */
static void
xe_native_restore_plane(
	struct xe_native *native)
{
	/* The firmware's registers, the surface last. */
	drv_xe_de_write(&native->de, XE_DE_PLANE_STRIDE + native->plane_offset, native->firmware.stride);
	drv_xe_de_write(&native->de, XE_DE_PLANE_CONTROL + native->plane_offset, native->firmware.control);
	drv_xe_de_write(&native->de, XE_DE_PLANE_SURFACE + native->plane_offset, native->firmware.surface);

	/* The firmware's surface is armed, on the first plane, which is the desktop's and the latch's again. */
	native->armed_surface = native->firmware.surface & XE_DE_PLANE_SURFACE_MASK;
	native->armed_latched = 0U;
	native->desktop_plane = 1U;
	native->latch_plane = 1U;
	native->shown_surface = native->armed_surface;
	native->armed_valid = 0U;
}

/*
 * Turns the planes the overlay's updates turned on off and puts the first
 * plane's words back, without a window: the planes 2 to 5 that are on and
 * the scalers an update turned on are turned off, then the first plane's
 * position, size, offset, key, chroma and color words, its watermarks and
 * its part of the display buffer are written as they were before the
 * first update.  The first plane's surface is not written: the restore
 * that follows arms it.  The caller holds the lease mutex, or is the
 * failure.  Does nothing when no update was made in the lease.
 *
 * The first plane's part is made from the registers as they are now, not
 * saved: while an update's picture is on, a second pipe's display buffer
 * split may have halved it.  The part runs from the first plane's start
 * to the cursor's start, and the watermarks that do not fit it for linear
 * rows are off (the firmware's framebuffer, in linear rows, follows).  The
 * answer the words for either layout give (drv_xe_native_tile4_scanout())
 * is worked out again for the part.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_disable_arm(): the chroma control, the watermarks, the
 * control and the surface are written, in that order, to turn a plane off)
 * and skl_scaler.c (skl_detach_scaler()).
 */
static void
xe_native_planes_back(
	struct xe_native *native)
{
	uint32_t words[XE_NATIVE_WM_WORDS];
	uint32_t at;
	uint32_t start;
	uint32_t end;
	uint32_t plane_buffer;
	uint32_t cursor_buffer;
	unsigned plane;
	unsigned index;

	/* No update was made: nothing was changed. */
	if (native->planes_changed == 0U)
		return;

	/* Each of the planes 2 to 5 an update turned on is turned off, its surface last. */
	for (plane = 2U; plane <= XE_NATIVE_UNIVERSAL_PLANES; plane++) {
		if ((native->planes_on & (1U << plane)) == 0U)
			continue;
		at = xe_native_plane_at(native, plane);

		/* Only the planes 1 to 3 have the chroma upsampler. */
		if (plane <= 3U)
			drv_xe_de_write(&native->de, XE_DE_PLANE_CHROMA + at, 0U);

		/* The watermark words, the part of the display buffer, the control, then the surface. */
		for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
			drv_xe_de_write(&native->de, xe_native_wm_register(index) + at, 0U);
		drv_xe_de_write(&native->de, XE_DE_PLANE_BUFFER + at, 0U);
		drv_xe_de_write(&native->de, XE_DE_PLANE_CONTROL + at, 0U);
		drv_xe_de_write(&native->de, XE_DE_PLANE_SURFACE + at, 0U);
	}

	/* Each scaler an update turned on is turned off: its control, position and size. */
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		if ((native->scalers_used & (1U << index)) == 0U)
			continue;
		drv_xe_de_write(&native->de, XE_DE_SCALER_CONTROL + xe_native_scaler_at(native, index), 0U);
		drv_xe_de_write(&native->de, XE_DE_SCALER_POSITION + xe_native_scaler_at(native, index), 0U);
		drv_xe_de_write(&native->de, XE_DE_SCALER_SIZE + xe_native_scaler_at(native, index), 0U);
	}

	/* The first plane's words are written by one holder at a time. */
	drv_xe_native_plane_hold(native->device);

	/* The first plane's position, size, offset, key, chroma and color words, as they were. */
	for (index = 0U; index < XE_NATIVE_ALONE_WM_FIRST; index++)
		drv_xe_de_write(&native->de, xe_native_alone_registers[index] + native->plane_offset, native->alone[index]);

	/* The part the first plane has now: from its start to the cursor's start. */
	plane_buffer = drv_xe_de_read(&native->de, XE_DE_PLANE_BUFFER + native->plane_offset);
	cursor_buffer = drv_xe_de_read(&native->de, XE_DE_CURSOR_BUFFER + native->plane_offset);
	start = plane_buffer & XE_DE_BUFFER_START_MASK;
	end = cursor_buffer & XE_DE_BUFFER_START_MASK;

	if (end > start) {
		/*
		 * The answer for the part, worked out again (the plane goes back
		 * to the firmware's framebuffer next, whose linear rows the saved
		 * words serve; the next lease writes the words for either layout).
		 */
		if (native->failed == 0U)
			(void)xe_native_part_either(native, end - start, 0, words);

		/* The watermark words that fit the part for linear rows, the rest off, then the part itself. */
		for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
			drv_xe_de_write(&native->de, xe_native_wm_register(index) + native->plane_offset, drv_xe_wm_fit_word(native->alone[XE_NATIVE_ALONE_WM_FIRST + index], end - start));
		drv_xe_de_write(&native->de, XE_DE_PLANE_BUFFER + native->plane_offset, ((end - 1U) << XE_DE_BUFFER_END_SHIFT) | start);
	} else {
		/* Cannot happen (no update comes while the part is empty): the words stay as they are. */
		kern_logf("xe: display: XXX the first plane's blocks are empty (plane 0x%08x, cursor 0x%08x); its watermarks are left\n",
		    (unsigned)plane_buffer,
		    (unsigned)cursor_buffer);
	}

	drv_xe_native_plane_release(native->device);

	/* The planes and scalers are the lease's again, and the next update saves the first plane's words anew. */
	native->planes_on = 1U << 1;
	native->scalers_used = 0U;
	native->planes_changed = 0U;
}

/*
 * Writes the firmware's pipe back, in the order that keeps every frame
 * between unscaled or scaled one to one with the plane inside the pipe's
 * source: the cursor off, the plane (watermarks that fit the part now,
 * size, layout, surface), the pipe's source, then each scaler, its size
 * last.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_pipe_fastset(),
 * commit_pipe_post_planes()) and skl_scaler.c (skl_pfit_enable()).
 */
static void
xe_native_restore_panel(
	struct xe_native *native)
{
	uint32_t blocks;
	unsigned index;

	/* A cursor past the firmware's source would be left where no pixel shows. */
	if (native->cursor_ready)
		drv_xe_cursor_hide(&native->cursor, 0);

	/* The firmware's watermark words, each turned off when the plane's part now cannot hold it. */
	blocks = xe_native_plane_blocks(native);
	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
		drv_xe_de_write(&native->de, xe_native_wm_register(index) + native->plane_offset, drv_xe_wm_fit_word(native->fw_wm[index], blocks));

	/* The firmware's plane size, layout and surface. */
	drv_xe_de_write(&native->de, XE_DE_PLANE_SIZE + native->plane_offset, native->firmware.size);
	xe_native_restore_plane(native);

	/* The pipe's source. */
	drv_xe_de_write(&native->de, XE_DE_PIPE_SOURCE + native->plane_offset, native->firmware.source);

	/* Each scaler the switch turned off: its phases, position and control, then its size, which arms them. */
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		if ((native->panel.scalers & (1U << index)) == 0U)
			continue;
		drv_xe_de_write(&native->de, XE_DE_SCALER_VPHASE + xe_native_scaler_at(native, index), native->firmware.scaler_vphase[index]);
		drv_xe_de_write(&native->de, XE_DE_SCALER_HPHASE + xe_native_scaler_at(native, index), native->firmware.scaler_hphase[index]);
		drv_xe_de_write(&native->de, XE_DE_SCALER_POSITION + xe_native_scaler_at(native, index), native->firmware.scaler_position[index]);
		drv_xe_de_write(&native->de, XE_DE_SCALER_CONTROL + xe_native_scaler_at(native, index), native->firmware.scaler_control[index]);
		drv_xe_de_write(&native->de, XE_DE_SCALER_SIZE + xe_native_scaler_at(native, index), native->firmware.scaler_size[index]);
	}
}

/*
 * Switches the pipe to the panel's extent on the black buffer: the
 * firmware's watermarks are kept, the panel's are computed for the part
 * the plane has now, and in one window the pipe's source, the plane (its
 * watermarks, size and surface) and then the scalers are written.
 */
static void
xe_native_enter_panel(
	struct xe_native *native)
{
	uint32_t blocks;
	unsigned index;
	int error;

	/* The firmware's watermark words, which the way back writes again. */
	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
		native->fw_wm[index] = drv_xe_de_read(&native->de, xe_native_wm_register(index) + native->plane_offset);

	/* The panel's watermark words for the part the plane has now: for either layout when they fit, else for linear rows. */
	blocks = xe_native_plane_blocks(native);
	error = xe_native_lease_wm(native, blocks, native->panel_wm);
	if (error != 0) {
		xe_native_fail(native, "the panel's watermarks do not fit the plane's buffer");
		return;
	}

	/* The writes are watched for an underrun. */
	xe_native_underrun_begin(native);

	/* Without a window nothing is written. */
	error = xe_native_window_enter(native, &native->evade, 0);
	if (error != 0) {
		xe_native_underrun_end(native, NULL, 0U, 0U, 0U, 0U, 0U);
		xe_native_fail(native, "no switch window");
		return;
	}
	xe_native_panel_writes(native);
	(void)xe_native_window_exit(native, 1);

	/* The pipe is the panel's, showing the black buffer. */
	native->panel_mode = 1U;
	native->back ^= 1U;

	/* The switch is on the screen once the surface is live. */
	error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
	if (error != 0) {
		xe_native_underrun_end(native, NULL, 0U, 0U, 0U, 0U, 0U);
		xe_native_fail(native, "the switch to the panel's extent did not latch");
		return;
	}

	/* Two frames at the new extent are watched. */
	xe_native_underrun_end(native, "switch to", native->width, native->height, native->panel_wm[0], native->panel_wm[XE_NATIVE_WM_SAGV], blocks);
}

/*
 * Works out the first plane's watermark words for frames of either layout
 * (linear rows or Tile4) at the extent frames are shown at, and keeps
 * whether they fit.  Each level, the transition, the SAGV level and its
 * transition is made by drv_xe_planes_wm() for the desktop surface in
 * XE_PLANES_EITHER (field by field the larger of both layouts'), and is
 * turned off where its smallest part (min_ddb) is more than the plane's
 * part of the given blocks.  Returns 0 with the words (and tile4_wm 1), or
 * ENOSPC when level 0 does not fit, or the SAGV level does not while the
 * pipe has a SAGV block time, or EINVAL for inputs the arithmetic refuses
 * (the words are left, tile4_wm 0 and a line says it).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_compute_plane_wm(),
 * skl_check_wm_level(): a level whose smallest part is larger than the
 * part is off).
 */
static int
xe_native_either_wm(
	struct xe_native *native,
	uint32_t blocks,
	uint32_t *words)
{
	struct xe_planes_pipe pipe;
	struct xe_planes_surface surface;
	struct xe_planes_wm wm;
	const struct xe_wm_level *level[XE_NATIVE_WM_WORDS];
	uint32_t made[XE_NATIVE_WM_WORDS];
	unsigned index;
	int error;

	/* The pipe's facts: the watermark inputs, the extent, and whether isochronous priority control is on (as the overlay's plan reads it). */
	kern_memset(&pipe, 0, sizeof(pipe));
	pipe.wm = native->wm_pipe;
	pipe.width = native->width;
	pipe.height = native->height;
	pipe.ddb_end = blocks;
	pipe.ipc = (drv_xe_de_read(&native->de, XE_DE_ARB_CONTROL2) & XE_DE_IPC_ENABLE) != 0U;

	/* The desktop on the first plane, 4 bytes a pixel, in either layout. */
	kern_memset(&surface, 0, sizeof(surface));
	surface.role = XE_PLANES_DESKTOP;
	surface.plane = 1U;
	surface.src_width = native->width;
	surface.src_height = native->height;
	surface.dst_width = native->width;
	surface.dst_height = native->height;
	surface.cpp = 4U;
	surface.layout = XE_PLANES_EITHER;
	error = drv_xe_planes_wm(&pipe, &surface, &wm);

	/* The levels in the order of XE_NATIVE_WM_*. */
	for (index = 0U; index < XE_WM_LEVELS; index++)
		level[index] = &wm.level[index];
	level[XE_NATIVE_WM_TRANS] = &wm.trans;
	level[XE_NATIVE_WM_SAGV] = &wm.sagv;
	level[XE_NATIVE_WM_SAGV_TRANS] = &wm.sagv_trans;

	/* Each word, off where the plane's part cannot hold the level. */
	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++) {
		made[index] = 0U;
		if (error == 0 && level[index]->enable != 0U && level[index]->min_ddb <= blocks)
			made[index] = drv_xe_wm_word(level[index]);
	}

	/* A part that holds no level 0, or no SAGV level where the pipe has one, cannot serve the plane. */
	if (error == 0 && made[0] == 0U)
		error = ENOSPC;
	if (error == 0 && native->wm_pipe.sagv_block_us != 0U && made[XE_NATIVE_WM_SAGV] == 0U)
		error = ENOSPC;

	/* Fits: the words are made. */
	if (error == 0) {
		for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
			words[index] = made[index];
		__atomic_store_n(&native->tile4_wm, 1U, __ATOMIC_RELAXED);
		return 0;
	}

	/* The plane stays on words for linear rows alone; Tile4 frames are copied. */
	__atomic_store_n(&native->tile4_wm, 0U, __ATOMIC_RELAXED);
	kern_logf("xe: display: the first plane's watermarks for either layout do not fit its %u blocks (%d); frames in Tile4 are copied\n", (unsigned)blocks, error);
	return error;
}

/*
 * Works out the first plane's words for the panel's switch: those for
 * linear rows (drv_xe_native_panel_wm(), which the switch needs to fit),
 * replaced by those for either layout when they fit too.  Returns 0, or
 * the linear words' ENOSPC.
 */
static int
xe_native_lease_wm(
	struct xe_native *native,
	uint32_t blocks,
	uint32_t *words)
{
	uint32_t either[XE_NATIVE_WM_WORDS];
	unsigned index;
	int error;

	/* The words for linear rows, which the panel needs in any case. */
	error = drv_xe_native_panel_wm(&native->wm_pipe, native->width, blocks, words);
	if (error != 0) {
		__atomic_store_n(&native->tile4_wm, 0U, __ATOMIC_RELAXED);
		return error;
	}

	/* The words for either layout, when they fit the part, are the ones written. */
	error = xe_native_either_wm(native, blocks, either);
	if (error == 0) {
		for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
			words[index] = either[index];
	}

	/* Succeeded: the words. */
	return 0;
}

/*
 * Writes the first plane's words for either layout where the lease is on
 * the firmware's own source (the same extent, no switch).  They are not
 * armed here: the first frame's surface (or the lease's end, which arms the
 * firmware's) latches them.  The lease's end leaves them: words for either
 * layout suit the firmware's linear framebuffer too (each enabled level
 * holds at least as many blocks).  Words that do not fit leave the plane's
 * own, which whoever moved its part (the display buffer's split, the cold
 * light) fit to the part.
 */
static void
xe_native_same_wm(
	struct xe_native *native)
{
	uint32_t words[XE_NATIVE_WM_WORDS];
	unsigned index;
	int error;

	/* The words for either layout; none that fit leaves the plane's own. */
	error = xe_native_either_wm(native, xe_native_plane_blocks(native), words);
	if (error != 0)
		return;

	/* The first plane's words are written by one holder at a time. */
	drv_xe_native_plane_hold(native->device);
	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
		drv_xe_de_write(&native->de, xe_native_wm_register(index) + native->plane_offset, words[index]);
	drv_xe_native_plane_release(native->device);
}

/*
 * Reports nonzero when the first plane shows frames at the extent the
 * words for either layout are made for (native->width by native->height,
 * unscaled), with the desktop on it: the firmware's own source, or the
 * panel's switch while it is on.  The caller holds the lease mutex.
 */
static int
xe_native_at_extent(
	const struct xe_native *native)
{
	/* The overlay moved the desktop off the first plane: its words are the overlay's. */
	if (native->desktop_plane != 1U)
		return 0;

	/* Succeeded: the firmware's own source, or the switch done. */
	return native->panel.decision == XE_PANEL_SAME || native->panel_mode != 0U;
}

/*
 * Works out the first plane's words for either layout for a part of the
 * given blocks that the plane has, or is about to have, after its part
 * changed, and keeps the answer they give (xe_native_either_wm()).  Only
 * the panel's switch and the firmware's own source have such words; any
 * other decision keeps the firmware's words and the answer false, and is
 * not worked out.  Returns 1 with the words when they fit and at_extent
 * is nonzero (the plane shows frames at the extent they are made for),
 * else 0 with words left as they are: the caller gives the plane words
 * for linear rows alone, fitted to the part.  The caller holds the lease
 * mutex.
 */
static int
xe_native_part_either(
	struct xe_native *native,
	uint32_t blocks,
	int at_extent,
	uint32_t *words)
{
	uint32_t either[XE_NATIVE_WM_WORDS];
	unsigned index;
	int error;

	/* Only the switch and the firmware's own source have words for either layout. */
	if (native->panel.decision != XE_PANEL_SWITCH && native->panel.decision != XE_PANEL_SAME)
		return 0;

	/* The answer for the part; words that do not fit, or a plane at another extent, take no words. */
	error = xe_native_either_wm(native, blocks, either);
	if (error != 0 || !at_extent)
		return 0;

	/* Succeeded: the words. */
	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
		words[index] = either[index];
	return 1;
}

/*
 * Moves the first plane off a Tile4 frame it scans out where it lies,
 * before its words become those for linear rows alone: the frame (its
 * binding's pages, offset and stride) is copied by the CPU into the buffer
 * the plane does not show, the copy is flipped to, and its latch is waited
 * for, so the words the plane has (which hold both layouts) are those the
 * Tile4 frame is read on to its last line.  The plane at the panel's
 * extent shows the frame's top-left part, so that part is copied.  The
 * caller holds the lease mutex.  Returns 0 (also when the plane shows no
 * Tile4 frame, or the frame's binding is not found: a line says it), or
 * EIO when the copy did not latch (the flips failed).
 */
static int
xe_native_untile_shown(
	struct xe_native *native)
{
	struct xe_direct_slot *slot;
	struct xe_frame_layout layout;
	unsigned index;
	int error;

	/* Only a Tile4 frame a lease flipped to is read in Tile4. */
	if (native->armed_valid == 0U || native->armed_tile4 == 0U)
		return 0;

	/* The binding the plane reads the frame through. */
	slot = NULL;
	for (index = 0U; index < XE_DIRECT_SLOTS; index++) {
		if (native->direct.slots[index].owner != NULL &&
		    native->direct.slots[index].tile4 != 0 &&
		    (uint32_t)native->direct.slots[index].ggtt_address == native->armed_surface) {
			slot = &native->direct.slots[index];
			break;
		}
	}
	if (slot == NULL) {
		kern_logf("xe: display: XXX the Tile4 frame on the first plane has no binding (surface 0x%08x); it is not copied\n", (unsigned)native->armed_surface);
		return 0;
	}

	/* The frame's part the plane shows, copied into the buffer it does not show and flipped to. */
	kern_memset(&layout, 0, sizeof(layout));
	layout.offset = slot->offset;
	layout.stride = slot->stride;
	layout.width = native->width;
	layout.height = native->height;
	layout.format = native->armed_format;
	layout.tile4 = 1;
	xe_native_copy(native, slot->owner, &layout);
	xe_native_arm(native, (uint32_t)native->buffers[native->back].ggtt_address, native->buffer_stride, layout.format, 0);
	native->back ^= 1U;
	native->copied_frames++;

	/* The copy is on the screen before the part shrinks. */
	error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
	if (error != 0) {
		xe_native_fail(native, "the copy of a Tile4 frame did not latch");
		return EIO;
	}

	/* Succeeded: the plane reads linear rows. */
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: the first plane's Tile4 frame is copied before its part of the display buffer shrinks\n");
	return 0;
}

/*
 * The panel's writes, in the order that keeps every frame between them
 * unscaled or scaled one to one with the plane inside the pipe's source:
 * the pipe's source, the plane (watermarks, size, then the black buffer's
 * layout and surface, which arms it), then each scaler off, its size last.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_pipe_fastset(),
 * commit_pipe_post_planes()) and skl_scaler.c (skl_detach_scaler()).
 */
static void
xe_native_panel_writes(
	struct xe_native *native)
{
	unsigned index;

	/* The pipe's source is the panel's extent. */
	drv_xe_de_write(&native->de, XE_DE_PIPE_SOURCE + native->plane_offset, native->panel.source);

	/* The plane's watermarks for its width, then its size. */
	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
		drv_xe_de_write(&native->de, xe_native_wm_register(index) + native->plane_offset, native->panel_wm[index]);
	drv_xe_de_write(&native->de, XE_DE_PLANE_SIZE + native->plane_offset, native->panel.plane_size);

	/* The black buffer, linear 32-bit; its surface arms the plane. */
	xe_native_arm(native, (uint32_t)native->buffers[native->back].ggtt_address, native->buffer_stride, GPU_PIXEL_BGRA8888, 0);

	/* Each scaler off: control, position, then the size that arms them. */
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		if ((native->panel.scalers & (1U << index)) == 0U)
			continue;
		drv_xe_de_write(&native->de, XE_DE_SCALER_CONTROL + xe_native_scaler_at(native, index), 0U);
		drv_xe_de_write(&native->de, XE_DE_SCALER_POSITION + xe_native_scaler_at(native, index), 0U);
		drv_xe_de_write(&native->de, XE_DE_SCALER_SIZE + xe_native_scaler_at(native, index), 0U);
	}
}

/*
 * Starts a window: takes the first plane's lock and reads the scanline,
 * with interrupts off, until it is a line the writes may start on; the
 * spin lock is kept and the frame counter noted.  The switch's window
 * (active_only 0) is a line outside the lines just before the delayed
 * vertical blank; a refresh change's (active_only 1) is an active line
 * before the lines just before the undelayed vertical blank.  Returns 0
 * with the window open, or ETIMEDOUT with nothing held after
 * XE_NATIVE_EVADE_READS reads.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vblank.c (intel_vblank_evade_init(),
 * intel_vblank_evade()).  The window is a model of it for a pipe with no
 * variable refresh rate, display stream compression or interlacing.
 */
static int
xe_native_window_enter(
	struct xe_native *native,
	const struct xe_native_evade *evade,
	int active_only)
{
	unsigned long enabled;
	uint32_t scanline;
	unsigned reads;
	int clear;

	/* One writer of the plane at a time. */
	drv_xe_native_plane_hold(native->device);

	/* Reads the scanline with interrupts off until it is clear. */
	for (reads = 0U; reads < XE_NATIVE_EVADE_READS; reads++) {
		enabled = spin_lock_irqsave(&native->window_lock);
		scanline = drv_xe_de_read(&native->de, XE_DE_SCANLINE + native->plane_offset);
		if (active_only != 0)
			clear = drv_xe_native_timing_clear(evade, scanline);
		else
			clear = drv_xe_native_evade_clear(evade, scanline);
		if (clear) {
			/* The window is open: the lock stays held. */
			native->window_flags = enabled;
			native->window_before = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
			return 0;
		}
		spin_unlock_irqrestore(&native->window_lock, enabled);
	}

	/* No line outside the window was seen: nothing was written. */
	drv_xe_native_plane_release(native->device);
	return ETIMEDOUT;
}

/*
 * Ends a window.  Writes that crossed a vertical blank are not repeated:
 * the order they are made in keeps every frame between safe.  Returns
 * nonzero when they crossed one; with say the switch's first crossing is
 * logged, once.
 */
static int
xe_native_window_exit(
	struct xe_native *native,
	int say)
{
	uint32_t after;
	unsigned crossed;

	/* The frame counter after the writes. */
	after = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);

	/* Interrupts and the plane back. */
	spin_unlock_irqrestore(&native->window_lock, native->window_flags);
	drv_xe_native_plane_release(native->device);

	/* A vertical blank in the middle is said once. */
	crossed = 0U;
	if (after != native->window_before)
		crossed = 1U;
	if (say != 0 && crossed != 0U && native->crossed_logged == 0U) {
		native->crossed_logged = 1U;
		kern_logf("xe: display: the pipe %c switch's writes crossed a vertical blank\n", 'A' + (int)native->firmware.pipe);
	}

	/* Succeeded: whether the writes crossed one. */
	return (int)crossed;
}

/*
 * Starts watching the pipe for a FIFO underrun: the mask lets the bit
 * through to the identity, which is cleared.  A pipe that raises the
 * underrun as an interrupt is not watched (letting it through would raise
 * one).
 */
static void
xe_native_underrun_begin(
	struct xe_native *native)
{
	uint32_t at;
	uint32_t enable;

	/* The pipe's registers sit 16 bytes from the previous pipe's. */
	native->observing = 0U;
	at = native->firmware.pipe * XE_DE_PIPE_IDENTITY_STRIDE;

	/* An underrun that is an interrupt stays masked. */
	enable = drv_xe_de_read(&native->de, XE_DE_PIPE_ENABLE + at);
	if ((enable & XE_DE_PIPE_UNDERRUN) != 0U) {
		if (native->irq_logged == 0U) {
			native->irq_logged = 1U;
			kern_logf("xe: display: pipe %c raises FIFO underruns as interrupts; the switch does not watch them\n", 'A' + (int)native->firmware.pipe);
		}
		return;
	}

	/* The mask lets the underrun bit through to the identity; the identity is cleared. */
	native->fw_mask = drv_xe_de_read(&native->de, XE_DE_PIPE_MASK + at);
	drv_xe_de_write(&native->de, XE_DE_PIPE_MASK + at, native->fw_mask & ~XE_DE_PIPE_UNDERRUN);
	drv_xe_de_write(&native->de, XE_DE_PIPE_IDENTITY + at, XE_DE_PIPE_UNDERRUN);
	native->observing = 1U;
}

/*
 * Ends the watch: after two frames at the new extent (when what names the
 * change) a latched underrun is logged, the identity bit is cleared, and
 * the mask goes back to the firmware's.  Without what the mask goes back
 * at once.
 */
static void
xe_native_underrun_end(
	struct xe_native *native,
	const char *what,
	uint32_t width,
	uint32_t height,
	uint32_t level0,
	uint32_t sagv,
	uint32_t blocks)
{
	uint32_t at;
	uint32_t identity;

	/* Nothing watched. */
	if (native->observing == 0U)
		return;
	at = native->firmware.pipe * XE_DE_PIPE_IDENTITY_STRIDE;

	/* Two frames of the new extent are read for the underrun. */
	identity = 0U;
	if (what != NULL) {
		xe_native_wait_frames(native, 2U);
		identity = drv_xe_de_read(&native->de, XE_DE_PIPE_IDENTITY + at);
		if ((identity & XE_DE_PIPE_UNDERRUN) != 0U) {
			kern_logf("xe: display: pipe %c reported a FIFO underrun after the %s %ux%u (watermarks 0x%08x 0x%08x, part %u blocks)\n",
			    'A' + (int)native->firmware.pipe,
			    what,
			    width,
			    height,
			    (unsigned)level0,
			    (unsigned)sagv,
			    (unsigned)blocks);
		}
	}

	/* The bit cleared and the mask the firmware's. */
	drv_xe_de_write(&native->de, XE_DE_PIPE_IDENTITY + at, XE_DE_PIPE_UNDERRUN);
	drv_xe_de_write(&native->de, XE_DE_PIPE_MASK + at, native->fw_mask);
	native->observing = 0U;
}

/*
 * Ends the watch a plane update began once two frames have passed (or at
 * once with force, before another watch begins or the display's use
 * ends): a latched underrun is logged, the identity bit is cleared and the
 * mask goes back to the firmware's.  Does nothing without a watch pending.
 * Never waits.
 */
static void
xe_native_underrun_check(
	struct xe_native *native,
	int force)
{
	uint32_t at;
	uint32_t count;
	uint32_t identity;

	/* No watch after a plane update is pending. */
	if (native->underrun_pending == 0U)
		return;

	/* The watch lasts two frames unless the caller needs the mask now. */
	count = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
	if (force == 0 && count - native->underrun_frame < 2U)
		return;

	/* The identity says whether the pipe reported an underrun, and the watch ends. */
	if (native->observing != 0U) {
		at = native->firmware.pipe * XE_DE_PIPE_IDENTITY_STRIDE;
		identity = drv_xe_de_read(&native->de, XE_DE_PIPE_IDENTITY + at);
		if ((identity & XE_DE_PIPE_UNDERRUN) != 0U) {
			if (native->underrun_cdclk_khz == 0U) {
				kern_logf("xe: display: pipe %c reported a FIFO underrun after a plane update (planes 0x%x)\n",
				    'A' + (int)native->firmware.pipe,
				    native->planes_on);
			} else {
				kern_logf("xe: display: pipe %c reported a FIFO underrun after a CD clock change (%u kHz)\n",
				    'A' + (int)native->firmware.pipe,
				    (unsigned)native->underrun_cdclk_khz);
			}
		}

		xe_native_underrun_end(native, NULL, 0U, 0U, 0U, 0U, 0U);
	}

	/* The watch is over. */
	native->underrun_pending = 0U;
}

/*
 * Tells whether the CD clock runs above the base and may go back to it:
 * the display has not failed, the state is one the table describes, and
 * the clock is above what the firmware left.  A state the table does not
 * describe has no base, so it never counts as raised.
 */
static int
xe_native_cdclk_lowerable(
	const struct xe_native *native)
{
	/* After a failure the display is left alone. */
	if (native->failed != 0U)
		return 0;

	/* Without a described state there is no base to go back to. */
	if (native->cdclk.legal == 0U)
		return 0;

	/* At or below the base there is nothing to lower. */
	if (native->cdclk.cdclk_khz <= native->cdclk.base_khz)
		return 0;

	/* Succeeded: the clock is raised. */
	return 1;
}

/*
 * Changes the CD clock to a row of the table under the display gate, so
 * no AUX or GMBUS transfer runs while it moves, and watches the pipe for
 * an underrun after it (also after a failure: the clock may have moved
 * part way).  Returns cdclk.h's answer.
 */
static int
xe_native_cdclk_change(
	struct xe_native *native,
	uint32_t target_khz)
{
	struct mutex *gate;
	int error;

	/* A watch after an earlier update ends before this change's watch begins. */
	xe_native_underrun_check(native, 1);
	xe_native_underrun_begin(native);

	/* Holds the display gate for the change. */
	gate = drv_xe_de_gate(&native->de);
	if (gate != NULL)
		mutex_lock(gate);

	/* Moves the clock. */
	error = drv_xe_cdclk_set(&native->de, &native->cdclk, target_khz);

	/* Lets the display gate go. */
	if (gate != NULL)
		mutex_unlock(gate);

	/* The change is watched for an underrun until the next operation two frames later. */
	native->underrun_pending = native->observing;
	native->underrun_frame = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
	native->underrun_cdclk_khz = native->cdclk.cdclk_khz;

	/* Reports what the change came to. */
	return error;
}

/*
 * Lowers the CD clock to the base when it is raised, says so, and says
 * so too when the clock stays (the cost is power only).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c
 * (intel_set_cdclk_post_plane_update(): the clock falls after the planes
 * that needed it are off).
 */
static void
xe_native_cdclk_settle(
	struct xe_native *native)
{
	uint32_t from_khz;
	int lowerable;
	int error;

	/* Nothing to do unless the clock is raised and may go back. */
	lowerable = xe_native_cdclk_lowerable(native);
	if (lowerable == 0)
		return;

	/* Changes the clock to the base and says what came of it. */
	from_khz = native->cdclk.cdclk_khz;
	error = xe_native_cdclk_change(native, native->cdclk.base_khz);
	if (error != 0) {
		kern_logf("xe: display: XXX the CD clock was not lowered to %u kHz (error %d); it runs at %u kHz\n",
		    (unsigned)native->cdclk.base_khz,
		    error,
		    (unsigned)native->cdclk.cdclk_khz);
		return;
	}

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: display: CD clock lowered %u -> %u kHz\n",
			(unsigned)from_khz,
			(unsigned)native->cdclk.base_khz);
}

/* Waits until the pipe's frame counter has moved by the frames given, for at most 100 ms. */
static void
xe_native_wait_frames(
	struct xe_native *native,
	unsigned frames)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t first;
	uint32_t count;

	/* The frame counter now, and the time limit. */
	first = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
	deadline = clock_ticks() + kern_ms_to_ticks(XE_NATIVE_MEASURE_MS);

	/* Reads the counter until it has moved far enough or the time runs out. */
	for (;;) {
		count = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
		if (count - first >= frames)
			return;

		/* The time ran out. */
		now = clock_ticks();
		if (now >= deadline)
			return;

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(XE_NATIVE_POLL_MS));
	}
}

/* Reports the blocks of the first plane's part of the display buffer as it is now (0 for none). */
static uint32_t
xe_native_plane_blocks(
	struct xe_native *native)
{
	uint32_t buffer;
	uint32_t start;
	uint32_t end;

	/* The register holds the part's first and last block; an end of 0 is none. */
	buffer = drv_xe_de_read(&native->de, XE_DE_PLANE_BUFFER + native->plane_offset);
	start = buffer & XE_DE_BUFFER_START_MASK;
	end = (buffer & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT;
	if (end == 0U || end < start)
		return 0U;

	/* Succeeded: the blocks. */
	return end - start + 1U;
}

/* Reports the register of a watermark word (from pipe A's) in the order of XE_NATIVE_WM_*. */
static uint32_t
xe_native_wm_register(
	unsigned word)
{
	/* The transition and the SAGV levels have registers of their own. */
	if (word == XE_NATIVE_WM_TRANS)
		return XE_DE_PLANE_WM_TRANS;
	if (word == XE_NATIVE_WM_SAGV)
		return XE_DE_PLANE_WM_SAGV;
	if (word == XE_NATIVE_WM_SAGV_TRANS)
		return XE_DE_PLANE_WM_SAGV_TRANS;

	/* Levels 0 to 5, 4 bytes apart. */
	return XE_DE_PLANE_WM + word * 4U;
}

/* Reports the distance of a scaler's registers from the first pipe's first scaler's. */
static uint32_t
xe_native_scaler_at(
	const struct xe_native *native,
	unsigned index)
{
	/* The pipe's scalers are 2 KiB from the previous pipe's, the second 256 bytes after the first. */
	return native->firmware.pipe * XE_DE_SCALER_PIPE_STRIDE + index * XE_DE_SCALER_STRIDE;
}

/* Reports the distance of a universal plane's registers (1 to 5) from the first pipe's first plane's. */
static uint32_t
xe_native_plane_at(
	const struct xe_native *native,
	unsigned plane)
{
	/* The pipe's planes are 4 KiB from the previous pipe's, each 256 bytes after the one before. */
	return XE_DE_PLANE_AT(native->firmware.pipe, plane);
}

/* Writes a part of a plane update's words in order. */
static void
xe_native_update_write(
	struct xe_native *native,
	const struct xe_native_write *writes,
	unsigned count)
{
	unsigned index;

	/* Each word, in the order the update gave. */
	for (index = 0U; index < count; index++)
		drv_xe_de_write(&native->de, writes[index].offset, writes[index].value);
}

/*
 * Keeps what a plane update's window turned on, so the lease's end and a
 * failure turn it off: each plane whose surface the window wrote (a surface
 * is on, 0 is off), the desktop's plane's surface (which a direct frame's
 * slot is kept for), and each scaler the window enabled or not.
 */
static void
xe_native_update_record(
	struct xe_native *native,
	const struct xe_native_plane_update *update)
{
	uint32_t offset;
	uint32_t value;
	unsigned index;
	unsigned plane;
	unsigned scaler;

	/* Each word of the window tells what it turned on or off. */
	for (index = 0U; index < update->window_count; index++) {
		offset = update->window[index].offset;
		value = update->window[index].value;

		/* A plane's surface: on for an address, off for 0. */
		for (plane = 1U; plane <= XE_NATIVE_UNIVERSAL_PLANES; plane++) {
			if (offset != XE_DE_PLANE_SURFACE + xe_native_plane_at(native, plane))
				continue;
			if (value != 0U)
				native->planes_on |= 1U << plane;
			else
				native->planes_on &= ~(1U << plane);

			/* The desktop's plane shows this surface. */
			if (plane == update->desktop_plane)
				native->shown_surface = value & XE_DE_PLANE_SURFACE_MASK;
		}

		/* A scaler's control: on when its enable is set. */
		for (scaler = 0U; scaler < XE_NATIVE_SCALERS; scaler++) {
			if (offset != XE_DE_SCALER_CONTROL + xe_native_scaler_at(native, scaler))
				continue;
			if ((value & XE_DE_SCALER_ENABLE) != 0U)
				native->scalers_used |= 1U << scaler;
			else
				native->scalers_used &= ~(1U << scaler);
		}
	}

	/* The first plane is always on. */
	native->planes_on |= 1U << 1;
}

/* Keeps the firmware's source: the decision says why, the extent is the source's. */
static void
xe_native_keep_source(
	struct xe_native *native,
	int decision)
{
	/* The firmware's source and its plane size, nothing to turn off. */
	native->panel.decision = decision;
	native->panel.width = (native->firmware.source >> 16) + 1U;
	native->panel.height = (native->firmware.source & 0xffffU) + 1U;
	native->panel.source = ((native->panel.width - 1U) << 16) | (native->panel.height - 1U);
	native->panel.plane_size = ((native->panel.height - 1U) << 16) | (native->panel.width - 1U);
	native->panel.scalers = 0U;

	/* Frames are shown at it. */
	native->width = native->panel.width;
	native->height = native->panel.height;
}

/* Gives the two buffers back (and their bindings). */
static void
xe_native_free_buffers(
	struct xe_native *native)
{
	/* Each buffer; one never made holds nothing. */
	drv_xe_object_destroy(native->device, &native->buffers[0]);
	drv_xe_object_destroy(native->device, &native->buffers[1]);
}

/* Works out what the first plane's watermarks are computed from, as the cursor's are. */
static void
xe_native_wm_inputs(
	struct xe_native *native)
{
	struct xe_wm_pipe *pipe;

	/* The latencies, the SAGV block time, the line total and the pixel rate. */
	pipe = &native->wm_pipe;
	xe_native_wm_latencies(native, pipe);
	pipe->pixel_rate_khz = drv_xe_wm_pixel_rate(native->refresh_millihz, pipe->htotal, (native->firmware.vertical >> 16) + 1U);
}

/* Reads the pipe's watermark latencies, its SAGV block time and the firmware's line total into a pipe's inputs; the pixel rate is left 0. */
static void
xe_native_wm_latencies(
	struct xe_native *native,
	struct xe_wm_pipe *pipe)
{
	/* Starts from nothing. */
	kern_memset(pipe, 0, sizeof(*pipe));

	/* The latencies, the SAGV block time and the line total. */
	drv_xe_wm_latency(drv_xe_de_read(&native->de, XE_DE_LATENCY_LP0_LP1),
			  drv_xe_de_read(&native->de, XE_DE_LATENCY_LP2_LP3),
			  drv_xe_de_read(&native->de, XE_DE_LATENCY_LP4_LP5),
			  pipe->latency_us);
	pipe->sagv_block_us = drv_xe_de_read(&native->de, XE_DE_LATENCY_SAGV) & XE_DE_LATENCY_MASK;
	pipe->htotal = (native->firmware.horizontal >> 16) + 1U;
}

/*
 * Works out what the panel's list decides the vertical blank against: the
 * highest watermark level the first plane's or the cursor's words enable,
 * whether either's SAGV word is enabled, and whether a pipe scaler stays
 * on while the refresh changes.  The plane's words are the panel's own
 * when the switch is planned, else the registers' (the firmware's).
 */
static void
xe_native_refresh_levels(
	struct xe_native *native,
	unsigned *highest_level,
	int *sagv_enabled,
	int *scalers_on)
{
	uint32_t plane;
	uint32_t cursor;
	unsigned index;

	/* Starts with nothing enabled. */
	*highest_level = 0U;
	*sagv_enabled = 0;
	*scalers_on = 0;

	/* The highest level either plane enables. */
	for (index = 0U; index < XE_NATIVE_WM_LEVELS; index++) {
		if (native->panel.decision == XE_PANEL_SWITCH)
			plane = native->panel_wm[index];
		else
			plane = drv_xe_de_read(&native->de, xe_native_wm_register(index) + native->plane_offset);
		cursor = drv_xe_de_read(&native->de, XE_DE_CURSOR_WM + native->plane_offset + index * 4U);
		if (((plane | cursor) & XE_NATIVE_WM_ENABLE) != 0U)
			*highest_level = index;
	}

	/* The SAGV word of either plane. */
	if (native->panel.decision == XE_PANEL_SWITCH)
		plane = native->panel_wm[XE_NATIVE_WM_SAGV];
	else
		plane = drv_xe_de_read(&native->de, XE_DE_PLANE_WM_SAGV + native->plane_offset);
	cursor = drv_xe_de_read(&native->de, XE_DE_CURSOR_WM_SAGV + native->plane_offset);
	if (((plane | cursor) & XE_NATIVE_WM_ENABLE) != 0U)
		*sagv_enabled = 1;

	/* A switch turns the scalers off; any other pipe keeps the firmware's. */
	if (native->panel.decision == XE_PANEL_SWITCH)
		return;
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		if ((native->firmware.scaler_control[index] & XE_DE_SCALER_ENABLE) != 0U)
			*scalers_on = 1;
	}
}

/* Names why the list holds no refresh but the firmware's. */
static const char *
xe_native_refresh_why(
	int why)
{
	/* The reason's sentence. */
	switch (why) {
	case XE_REFRESH_OFFERED:
		return "the others change the vertical total only";
	case XE_REFRESH_VRR:
		return "variable refresh is on";
	case XE_REFRESH_MSA:
		return "the sink does not ignore the stream's timing";
	case XE_REFRESH_NO_RANGE:
		return "the EDID has no range for it";
	case XE_REFRESH_ONE:
		return "the EDID names no other refresh at this clock";
	case XE_REFRESH_VBLANK:
		return "the other refreshes' vertical blank is too short";
	default:
		break;
	}

	/* Succeeded: not a reason of the list. */
	return "other";
}

/* Says what the sink told, what the firmware runs on, and the list that was decided. */
static void
xe_native_log_refreshes(
	const struct xe_native *native,
	const struct xe_panel_sink *sink,
	const struct xe_native_refresh_input *input,
	const char *dropped)
{
	const struct xe_native_refreshes *list;
	const struct xe_native_firmware *firmware;
	const char *state;
	char names[64];
	size_t length;
	unsigned index;
	unsigned port_count;
	unsigned downspread;
	unsigned edid_length;
	int dpcd_error;
	int edid_error;

	list = &native->refreshes;
	firmware = &native->firmware;

	/* What the sink answered; a sink that could not be read answers nothing. */
	port_count = 0U;
	downspread = 0U;
	edid_length = 0U;
	dpcd_error = ENOENT;
	edid_error = ENOENT;
	if (sink != NULL) {
		port_count = sink->port_count;
		downspread = sink->downspread;
		edid_length = sink->edid_length;
		dpcd_error = sink->dpcd_error;
		edid_error = sink->edid_error;
	}

	/* A sink that could not be read is for everyone; what it answered only for a reader of the diagnostics. */
	if (dpcd_error != 0 || edid_error != 0) {
		kern_logf("xe: display: panel DPCD 0x007 0x%02x 0x107 0x%02x (%d), EDID %u bytes (%d), watermark latencies %u %u %u %u %u %u us, SAGV %u us, highest level %u%s\n",
		    port_count,
		    downspread,
		    dpcd_error,
		    edid_length,
		    edid_error,
		    (unsigned)input->wm.latency_us[0],
		    (unsigned)input->wm.latency_us[1],
		    (unsigned)input->wm.latency_us[2],
		    (unsigned)input->wm.latency_us[3],
		    (unsigned)input->wm.latency_us[4],
		    (unsigned)input->wm.latency_us[5],
		    (unsigned)input->wm.sagv_block_us,
		    input->highest_level,
		    (input->sagv_enabled != 0) ? " with SAGV" : "");
	} else {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: display: panel DPCD 0x007 0x%02x 0x107 0x%02x (%d), EDID %u bytes (%d), watermark latencies %u %u %u %u %u %u us, SAGV %u us, highest level %u%s\n",
				port_count,
				downspread,
				dpcd_error,
				edid_length,
				edid_error,
				(unsigned)input->wm.latency_us[0],
				(unsigned)input->wm.latency_us[1],
				(unsigned)input->wm.latency_us[2],
				(unsigned)input->wm.latency_us[3],
				(unsigned)input->wm.latency_us[4],
				(unsigned)input->wm.latency_us[5],
				(unsigned)input->wm.sagv_block_us,
				input->highest_level,
				(input->sagv_enabled != 0) ? " with SAGV" : "");
	}

	/* What the firmware runs the panel on. */
	state = "variable";
	if ((firmware->vrr_control & XE_DE_VRR_ENABLE) == 0U)
		state = "off";
	else if (native->vrr_fixed != 0)
		state = "one fixed refresh, stopped while another refresh runs";
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: display: the firmware's variable refresh: control 0x%08x, minimum %u, maximum %u, flip line %u (each less one), push 0x%08x: %s\n",
			(unsigned)firmware->vrr_control,
			(unsigned)(firmware->vrr_vmin & XE_DE_VRR_VMIN_MASK),
			(unsigned)(firmware->vrr_vmax & XE_DE_VRR_LINE_MASK),
			(unsigned)(firmware->vrr_flipline & XE_DE_VRR_LINE_MASK),
			(unsigned)firmware->vrr_push,
			state);

	/* Without the firmware's timing in the EDID the measured refresh is offered alone. */
	if (list->count == 0U) {
		if (dropped == NULL)
			dropped = (list->why == XE_REFRESH_NO_EDID) ? "no EDID" : "no timing matches";
		kern_logf("xe: display: the panel's timing is not found in its EDID (%s); %u mHz is offered alone\n",
		    dropped,
		    (unsigned)native->refresh_millihz);
		return;
	}

	/* The refreshes, the default first. */
	names[0] = '\0';
	length = 0U;
	for (index = 0U; index < list->count; index++) {
		length += (size_t)kern_snprintf(names + length, sizeof(names) - length, "%s%u",
		    (index == 0U) ? "" : " ",
		    (unsigned)list->modes[index].refresh_millihz);
	}
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: display: the panel's refreshes (mHz): %s; the firmware runs it at %u (%s)\n",
			names,
			(unsigned)list->modes[list->firmware].refresh_millihz,
			xe_native_refresh_why(list->why));

	/* Each refresh of an offered list: its vertical total, blank lines and the line its change must start before. */
	if (list->why != XE_REFRESH_OFFERED)
		return;
	for (index = 0U; index < list->count; index++) {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: display: refresh %u mHz: vertical total %u, %u blank lines, timing changes before line %u\n",
				(unsigned)list->modes[index].refresh_millihz,
				(unsigned)((list->modes[index].vertical >> 16) + 1U),
				(unsigned)list->modes[index].vblank_lines,
				(unsigned)list->modes[index].timing_evade.min);
	}
}

/* Says what the panel's extent is and what is done about it, when the firmware's source is not it already. */
static void
xe_native_log_panel(
	const struct xe_native *native)
{
	uint32_t active_width;
	uint32_t active_height;
	uint32_t source_width;
	uint32_t source_height;

	/* The panel's extent, and the firmware's source. */
	active_width = (native->firmware.horizontal & 0xffffU) + 1U;
	active_height = (native->firmware.vertical & 0xffffU) + 1U;
	source_width = (native->firmware.source >> 16) + 1U;
	source_height = (native->firmware.source & 0xffffU) + 1U;

	/* A source that is the panel's says nothing. */
	if (native->panel.decision == XE_PANEL_SAME)
		return;

	/* The switch. */
	if (native->panel.decision == XE_PANEL_SWITCH) {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: display: the panel is %ux%u; the firmware's source %ux%u is scaled by pipe scaler(s) 0x%x: frames are shown at the panel's extent (switch window lines %u-%u of %u, vertical blank 0x%08x, context latency %u)\n",
				active_width,
				active_height,
				source_width,
				source_height,
				native->panel.scalers,
				native->evade.min,
				native->evade.max,
				native->evade.vtotal,
				(unsigned)native->firmware.vblank,
				(unsigned)(native->firmware.context_latency & XE_DE_CONTEXT_LATENCY_MASK));
		return;
	}

	/* Anything else keeps the source. */
	kern_logf("xe: display: the panel is %ux%u; the firmware's source %ux%u stays (%s)\n",
	    active_width,
	    active_height,
	    source_width,
	    source_height,
	    xe_native_panel_reason(native->panel.decision));
}

/* Names a decision that keeps the firmware's source. */
static const char *
xe_native_panel_reason(
	int decision)
{
	/* The reason's name. */
	switch (decision) {
	case XE_PANEL_PLANE_SCALER:
		return "a plane scaler";
	case XE_PANEL_DOWNSCALE:
		return "a larger source";
	case XE_PANEL_NO_SCALER:
		return "no pipe scaler";
	case XE_PANEL_TOO_LARGE:
		return "too large";
	case XE_PANEL_FILTER:
		return "a programmed filter";
	case XE_PANEL_COMPRESSED:
		return "frame buffer compression";
	case XE_PANEL_NO_ROOM:
		return "no room for the watermarks";
	case XE_PANEL_NO_MEMORY:
		return "no memory for the buffers";
	case XE_PANEL_NO_WINDOW:
		return "no switch window";
	default:
		break;
	}

	/* Succeeded: not a reason the source stays. */
	return "other";
}

/*
 * Fails the flips for the rest of the boot: the overlay's planes are
 * turned off and the first plane goes back to the firmware's
 * framebuffer, which the copies draw on again; the overlay is told.  The
 * buffers and the direct frames stay bound until the device stops, since
 * the plane may still read them.
 */
static void
xe_native_fail(
	struct xe_native *native,
	const char *why)
{
	uint32_t armed;
	uint32_t live;
	unsigned others;

	/* The surface armed and the live one of the plane that latches it, for the log. */
	armed = native->armed_surface;
	live = drv_xe_de_read(&native->de, XE_DE_PLANE_LIVE + xe_native_plane_at(native, native->latch_plane));

	/* The flips fail and the cursor is hidden, under the cursor lock, so no cursor operation is under way once this is let go. */
	mutex_lock(&native->cursor_lock);
	native->failed = 1U;
	if (native->cursor_ready)
		drv_xe_cursor_hide(&native->cursor, 1);
	mutex_unlock(&native->cursor_lock);

	/* A watch after a plane update ends before the way back is written. */
	xe_native_underrun_check(native, 1);

	/*
	 * The overlay's planes go off, the first plane's words go back, and
	 * the plane goes back to the firmware's framebuffer, with no lock of
	 * the cursor held.  Afterwards the first plane and the cursor alone
	 * hold the pipe's part of the display buffer.
	 */
	others = native->planes_on & ~(1U << 1);
	xe_native_planes_back(native);
	xe_native_restore(native);

	/*
	 * A plane the overlay turned on stops reading its picture at the
	 * vertical blank the writes latch at.  The first plane's surface may
	 * be the firmware's already (so the latch wait returns at once and
	 * sees none of the others), so one frame of the pipe's counter, which
	 * advances at that blank, is waited for as well; a time out goes on.
	 */
	if (others != 0U) {
		(void)xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
		xe_native_wait_frames(native, 1U);
	}

	/* The overlay gives up its pictures and tells the sessions, with no lock of the cursor held (it has none when it is not on). */
	drv_xe_overlay_native_failed(native->device);

	kern_logf("xe: display: %s (armed 0x%08x, live 0x%08x); presentations are copied from here on\n",
	    why,
	    (unsigned)armed,
	    (unsigned)live);
}

/* Logs the way frames go whenever it changes, with the reason a frame was copied. */
static void
xe_native_way(
	struct xe_native *native,
	unsigned way,
	const char *why)
{
	/* The same way as before says nothing. */
	if (way == native->last_way)
		return;
	native->last_way = way;

	/* Says which way the frames go now. */
	if (way == 1U) {
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: frames are scanned out where they lie\n");
	} else {
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: frames are copied (%s)\n", why);
	}
}

/*
 * Reads the frame counter and moves the count on by what it moved since it
 * was last read, which never goes back.  A count held (its family's hold
 * set, or the display core failed) is not read: *held is nonzero and the
 * last count is the answer.
 *
 * The counter is read outside the count lock, so two readers may take the
 * lock in the other order; the difference is looked at as a signed number
 * under the lock, and one that is not positive changes nothing.
 */
static uint64_t
xe_native_count(
	struct xe_native *native,
	int *held)
{
	unsigned long enabled;
	uint32_t counter;
	int32_t difference;
	uint64_t count;
	int stopped;

	/* A held count is not read. */
	stopped = native->core_failed != 0U || drv_xe_display_held(native->device, XE_HOLD_COUNT);
	counter = 0U;
	if (!stopped)
		counter = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);

	/* Moves the count on under its lock; a hold that came while the counter was read throws the reading away. */
	enabled = spin_lock_irqsave(&native->count_lock);

	if (!stopped && drv_xe_display_held(native->device, XE_HOLD_COUNT))
		stopped = 1;
	if (!stopped) {
		difference = (int32_t)(counter - native->counter_last);
		if (difference > 0) {
			native->frame_count += (uint64_t)(uint32_t)difference;
			native->counter_last = counter;
		}
	}
	count = native->frame_count;

	spin_unlock_irqrestore(&native->count_lock, enabled);

	/* Succeeded: the count, and whether it is the last one. */
	*held = stopped;
	return count;
}

/* Names a reason the firmware's display is not taken over. */
static const char *
xe_native_reason(
	int reason)
{
	/* The reason's name. */
	switch (reason) {
	case XE_NATIVE_NO_PIPE:
		return "no lit pipe";
	case XE_NATIVE_PIPE_OFF:
		return "the transcoder does not run";
	case XE_NATIVE_PLANE_OFF:
		return "the plane is off";
	case XE_NATIVE_PLANE_FORMAT:
		return "the plane is not 32-bit XRGB";
	case XE_NATIVE_PLANE_TILED:
		return "the plane is tiled or compressed";
	case XE_NATIVE_PLANE_ROTATED:
		return "the plane is rotated";
	case XE_NATIVE_PLANE_ASYNC:
		return "the plane flips asynchronously";
	case XE_NATIVE_PLANE_OFFSET:
		return "the plane is offset";
	case XE_NATIVE_PLANE_SIZE:
		return "the plane does not cover the pipe";
	case XE_NATIVE_FRAMEBUFFER:
		return "the plane does not show the loader's framebuffer";
	case XE_NATIVE_SELF_REFRESH:
		return "panel self refresh is on";
	case XE_NATIVE_STRIDE:
		return "the plane is too wide";
	default:
		return "unknown";
	}
}

/*
 * Binds a frame of an owner's pages for a plane, with the uncached
 * attribute the display reads through: the rows of a linear frame the
 * plane reads (plane_height of them) straight into the GGTT; for a Tile4
 * frame a display page table of its rows of tiles, each row a power of two
 * of entries long as the display reads it, written back and bound on its
 * alignment.  Records the address the plane is given in the slot.
 * Returns 0, or the allocation's, the encoding's or the binding's error
 * with nothing kept.
 */
static int
xe_direct_bind(
	struct xe_direct *direct,
	const struct xe_user_object *owner,
	const struct xe_frame_layout *layout,
	uint32_t plane_height,
	struct xe_direct_slot *slot)
{
	struct xe_device *device;
	uint64_t bytes;
	uint64_t bus_address;
	unsigned pat_index;
	int error;

	device = direct->device;
	pat_index = device->gts[XE_GT_PRIMARY].graphics->pat_kernel_uncached;
	bus_address = (uint64_t)owner->run.paddr + layout->offset;

	/* A linear frame: the rows the plane reads, whole pages, straight into the GGTT. */
	if (!layout->tile4) {
		bytes = xe_image_align((uint64_t)layout->stride * plane_height, XE_NATIVE_PAGE_BYTES);
		error = drv_xe_ggtt_bind(device, bus_address, bytes, pat_index, &slot->ggtt_address);
		if (error != 0)
			return error;

		/* Succeeded: the plane reads the frame at its own range. */
		return 0;
	}

	/* A Tile4 frame: a table of its rows of tiles, each row a power of two of tiles long. */
	bytes = drv_xe_dpt_tile4_bytes(layout->width, layout->stride, layout->height);
	if (bytes == 0U)
		return EINVAL;
	error = drv_xe_object_create(device, bytes, &slot->dpt);
	if (error != 0)
		return error;

	/* The entries of the frame's pages, written back for the display, which does not snoop. */
	error = drv_xe_dpt_tile4_fill(slot->dpt.buffer.address, bus_address, layout->width, layout->stride, layout->height, pat_index);
	if (error != 0) {
		drv_xe_object_destroy(device, &slot->dpt);
		return error;
	}
	drv_xe_cpu_flush(slot->dpt.buffer.address, (size_t)slot->dpt.bytes);

	/* The table into the GGTT on its alignment. */
	error = drv_xe_object_bind_aligned(device, &slot->dpt, pat_index, XE_NATIVE_DPT_ALIGNMENT);
	if (error != 0) {
		drv_xe_object_destroy(device, &slot->dpt);
		return error;
	}

	/* Succeeded: the plane reads the frame through the table, which starts with it. */
	slot->ggtt_address = slot->dpt.ggtt_address;
	return 0;
}

/* Unbinds a slot's frame (and its display page table) and lets its pages go. */
static void
xe_direct_slot_free(
	struct xe_direct *direct,
	struct xe_direct_slot *slot)
{
	int error;

	/* The binding goes; a binding that does not go keeps the pages for good. */
	if (slot->tile4) {
		drv_xe_object_destroy(direct->device, &slot->dpt);
		error = 0;
		if (slot->dpt.allocated != 0U)
			error = EBUSY;
	} else {
		error = drv_xe_ggtt_unbind(direct->device, slot->ggtt_address);
	}
	if (error != 0) {
		kern_logf("xe: display: XXX a frame's binding could not be removed: %d; its pages are kept\n", error);
	} else {
		drv_xe_user_object_let_go(slot->owner);
	}

	/* The slot is free; a table that could not be removed is kept for good. */
	slot->owner = NULL;
	slot->ggtt_address = 0U;
	slot->tile4 = 0;
	kern_memset(&slot->dpt, 0, sizeof(slot->dpt));
}

/*
 * ==== The sleep and the panel's power (native.h) ====
 */

/* Reports whether a family of the display's entries is held. */
int
drv_xe_display_held(
	const struct xe_device *device,
	unsigned bit)
{
	unsigned held;

	/* Only one family's bit is asked about. */
	if (bit == 0U || (bit & (bit - 1U)) != 0U || (bit & XE_HOLD_ALL) != bit)
		return 0;

	/* A sleep's hold, and the panel's power off's when the native display has one. */
	held = __atomic_load_n(&device->display_quiesced, __ATOMIC_SEQ_CST);
	if (device->native != NULL)
		held |= __atomic_load_n(&device->native->dark, __ATOMIC_SEQ_CST);

	/* Succeeded: whether the bit is in either. */
	if ((held & bit) != 0U)
		return 1;
	return 0;
}

/* Reports whether the panel is lit. */
int
drv_xe_native_lit(
	struct xe_device *device)
{
	struct xe_native *native;

	/* Without the native display the firmware's panel is lit. */
	native = device->native;
	if (native == NULL)
		return 1;

	/* A cold power off or a failed cold light left the panel dark. */
	if (native->lit == 0U)
		return 0;

	/* Succeeded: the panel is lit. */
	return 1;
}

/*
 * Turns the panel off as a cold power off.
 *
 * Every step is tried whatever an earlier one did; the first step that
 * timed out gives the error.  The caller holds the lease mutex and the
 * outputs' mutex, and the overlay has yielded.
 */
int
drv_xe_native_light_off_cold(
	struct xe_device *device)
{
	struct xe_native *native;
	int first_error;
	int error;
	int vrr_stopped;

	/* Without the native display there is no panel of ours to turn off. */
	native = device->native;
	if (native == NULL)
		return 0;

	/* A dark panel has nothing to turn off. */
	if (native->lit == 0U)
		return 0;

	first_error = 0;
	vrr_stopped = 0;

	/* The DC states stay off for the whole of the power off: the DMC must not touch the registers that go. */
	drv_xe_de_dc_off_get(&native->de, XE_DC_PANEL);

	/* The sequencer the backlight's own controller names is the one that runs the panel. */
	xe_native_pps_choose(native);

	/* The watch for an underrun a plane update began ends while the pipe has power. */
	xe_native_underrun_check(native, 1);
	native->underrun_pending = 0U;

	/* The light goes first, as the panel's sequence wants. */
	drv_xe_backlight_dark(device);

	/* The variable refresh timing generator is stopped while the transcoder still runs. */
	error = xe_native_off_vrr_stop(native, &vrr_stopped);
	xe_native_off_note(&first_error, error);

	/* The planes and the cursor go dark and the frame is waited for. */
	xe_native_off_planes(native);

	/* The transcoder stops. */
	error = xe_native_off_transcoder(native);
	xe_native_off_note(&first_error, error);

	/* The variable refresh generator's own words are cleared once the transcoder is stopped. */
	if (vrr_stopped != 0)
		xe_native_off_vrr_end(native, &first_error);

	/* The DDI function and the scalers go. */
	xe_native_off_ddi_function(native);
	xe_native_off_scalers(native);

	/* The sink is put to sleep before its link goes down. */
	error = xe_native_off_sink(native);
	xe_native_off_note(&first_error, error);

	/* The DDI buffer, the transport and the transcoder's clock select go. */
	drv_xe_pipe_transcoder_buffer_off(&native->de, 0U, XE_PORT_A);
	drv_xe_pipe_transcoder_clock(&native->de, 0U, XE_PORT_A, 0);

	/* The panel's power goes off, and when it did is kept for the wait before it may come on again. */
	error = xe_native_off_pps(native);
	xe_native_off_note(&first_error, error);

	/* The PHY's PLL goes off, then the pipe's DMC, then the AUX channel and the pipe's power well. */
	xe_native_off_phy(native);

	/* The panel is dark, whatever stepped timed out. */
	native->lit = 0U;
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: the panel went dark\n");
	drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);

	/* Reports the first step that timed out. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: the panel is dark. */
	return 0;
}

/*
 * Turns the panel on from cold.
 *
 * The pipe A well and the AUX channel, the display buffer's box, the
 * pipe's DMC, the panel's power, the PHY's PLL, the transcoder's clock and
 * its DDI function; the sink's OUI and power and the link's training; the
 * transcoder's words, the scalers, the colors, the display buffer and
 * the watermarks; the variable refresh timing generator's timing (stopped:
 * the legacy timing generator makes the frames); the transcoder; the
 * first plane on the firmware's framebuffer; and the native display's
 * state as the firmware's.  A step that fails takes the power it has made
 * back, and the first error is returned.  The light is the caller's.  The
 * caller holds the lease mutex and the outputs' mutex.
 */
int
drv_xe_native_light_cold(
	struct xe_device *device)
{
	struct xe_native_link link;
	struct xe_native *native;
	int error;

	/* Without the native display the firmware's panel is lit and there is nothing to turn on. */
	native = device->native;
	if (native == NULL)
		return 0;

	/* A lit panel is on already. */
	if (native->lit != 0U)
		return 0;

	/* The link's PHY and PLL are made as the light goes on. */
	kern_memset(&link, 0, sizeof(link));
	link.native = native;

	/* The sink's OUI the last power on wrote, and when, belong to that power on and not to this one. */
	native->oui_written = 0U;
	native->oui_tick = 0U;

	/* The DC states stay off for the whole of the power on: the DMC must not touch the registers that are written. */
	drv_xe_de_dc_off_get(&native->de, XE_DC_PANEL);

	/* The sequencer the backlight's own controller names is the one that runs the panel. */
	xe_native_pps_choose(native);

	/* The pipe A well and the AUX channel come first: every register below is in the well. */
	error = drv_xe_de_well_on(&native->de, XE_DE_WELL_PIPE_A);
	if (error != 0) {
		kern_logf("xe: display: the pipe A well did not come on for the panel (%d)\n", error);
		drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);
		return error;
	}
	error = drv_xe_aux_init(&native->aux, &native->de, XE_AUX_A);
	if (error == 0)
		drv_xe_aux_power(&native->aux, 1);
	else
		kern_logf("xe: display: the panel's AUX channel is not available for the power on (%d)\n", error);

	/* The memory bus box, and the pipe's DMC with its flip queues in their reset state. */
	xe_native_on_dbox(native);
	xe_native_on_pipe_dmc(native);

	/* The panel's power, the delays first and the wait for the last power off. */
	error = xe_native_on_pps(native);
	if (error != 0) {
		xe_native_on_undo(native, 0);
		drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);
		return error;
	}

	/* The PHY's PLL, with the settings the firmware ran or the table's. */
	error = xe_native_on_pll(native, &link);
	if (error != 0) {
		xe_native_on_undo(native, 1);
		drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);
		return error;
	}

	/* The transcoder's clock is the port's, as the firmware had it. */
	drv_xe_de_write(&native->de, XE_NATIVE_CLOCK_SELECT, native->firmware.clock_select);

	/* The DDI function without its enable: the second word first, then the first as the firmware had it. */
	drv_xe_de_write(&native->de, XE_NATIVE_DDI_FUNCTION2, native->firmware.ddi2);
	drv_xe_pipe_transcoder_ddi_select(&native->de, 0U, native->firmware.ddi);

	/* The sink's OUI, its power state and its ALPM setting; the wait after the OUI is the light's. */
	xe_native_on_sink(native, &link);

	/* The link: the port's transport, the buffer and the training. */
	error = xe_native_on_link(native, &link);
	if (error != 0) {
		xe_native_on_undo_link(native, 0U);
		drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);
		return error;
	}

	/* The transcoder's words as the firmware had them, the pipe's source, the scalers, the colors, the display buffer and the watermarks. */
	xe_native_on_timing(native);
	xe_native_on_scalers(native);
	xe_native_on_color(native);
	xe_native_on_buffers(native);

	/* The DDI function with its enable, then the variable refresh timing generator's timing (its enable stays off). */
	drv_xe_pipe_transcoder_ddi_enable(&native->de, 0U, native->firmware.ddi);
	xe_native_on_vrr(native);

	/* The transcoder runs. */
	error = xe_native_on_transcoder(native);
	if (error != 0) {
		xe_native_on_undo_link(native, 1U);
		drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);
		return error;
	}

	/* The first plane shows the firmware's framebuffer, and the display's state is the firmware's. */
	xe_native_on_plane(native);
	xe_native_on_state(native);

	/* Succeeded: the panel is lit (its light is the caller's). */
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: the panel lit from cold\n");
	drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);
	return 0;
}

/*
 * Sets or clears the panel's BLC enable.
 *
 * The power sequencer's control is read, changed and written back; the
 * waits are the panel's own times, T8 after its power came on and T9
 * after the enable went.
 */
void
drv_xe_native_pps_light(
	struct xe_device *device,
	int on)
{
	struct xe_native *native;
	uint32_t base;
	unsigned index;
	unsigned delay_ms;

	/* Without the native display or with the panel dark there is no enable to change. */
	native = device->native;
	if (native == NULL)
		return;
	if (native->lit == 0U)
		return;

	/* The sequencer that runs the panel. */
	index = native->firmware.pps_index;
	base = xe_native_pps_at(native);

	/* The enable goes off at once and the wait for the panel follows it. */
	if (on == 0) {
		(void)drv_xe_de_rmw(&native->de, base + XE_NATIVE_PPS_CONTROL, XE_NATIVE_PPS_BLC, 0U);

		/* T9: the time the panel needs between the enable going and anything else. */
		delay_ms = xe_native_pps_delay_ms(native->firmware.pps[index][3], XE_NATIVE_PPS_T9_MS);
		xe_native_wait_since(clock_ticks(), delay_ms);
		return;
	}

	/* T8: the picture is solid only after the panel's power has been on for this long. */
	delay_ms = xe_native_pps_delay_ms(native->firmware.pps[index][2], XE_NATIVE_PPS_T8_MS);
	xe_native_wait_since(native->pps_on_tick, delay_ms);

	/* The enable comes back only when the firmware had it on. */
	if ((native->firmware.pps[index][1] & XE_NATIVE_PPS_BLC) != 0U)
		(void)drv_xe_de_rmw(&native->de, base + XE_NATIVE_PPS_CONTROL, 0U, XE_NATIVE_PPS_BLC);
}

/*
 * Waits for the source OUI's 30 ms.
 *
 * The time counts from the cold light's write of the OUI; with no write
 * there is nothing to wait for.
 */
void
drv_xe_native_oui_wait(
	struct xe_device *device)
{
	struct xe_native *native;

	/* Without the native display or without a write there is nothing to wait for. */
	native = device->native;
	if (native == NULL)
		return;
	if (native->oui_written == 0U)
		return;

	/* The sink needs this long after the OUI before it takes the TCON's control. */
	xe_native_wait_since(native->oui_tick, XE_NATIVE_OUI_WAIT_MS);
}

/* Sets or clears the light's bit of the dark set. */
void
drv_xe_native_dark_light(
	struct xe_device *device,
	int on)
{
	struct xe_native *native;

	/* Without the native display there is no power off to hold the light for. */
	native = device->native;
	if (native == NULL)
		return;

	/* The light's bit of the dark set, the other bits untouched. */
	if (on != 0)
		(void)__atomic_fetch_or(&native->dark, XE_HOLD_LIGHT, __ATOMIC_SEQ_CST);
	else
		(void)__atomic_fetch_and(&native->dark, ~(unsigned)XE_HOLD_LIGHT, __ATOMIC_SEQ_CST);
}

/* Rests the panel for a system sleep. */
void
drv_xe_native_sleep(
	struct xe_device *device)
{
	struct xe_native *native;
	unsigned long enabled;

	/* Without the native display, or after its core failed, there is nothing on to rest. */
	native = device->native;
	if (native == NULL || native->core_failed != 0U)
		return;

	/* The overlay's picture comes off before the cursor and the count are held (a failed native display shows copies). */
	if (native->failed == 0U)
		drv_xe_overlay_yield(device);

	/* The cursor's hold: taken under its lock, so a cursor operation that was under way has finished. */
	mutex_lock(&native->cursor_lock);
	(void)__atomic_fetch_or(&device->display_quiesced, XE_HOLD_CURSOR, __ATOMIC_SEQ_CST);
	mutex_unlock(&native->cursor_lock);

	/* The count's hold, under its lock. */
	enabled = spin_lock_irqsave(&native->count_lock);
	(void)__atomic_fetch_or(&device->display_quiesced, XE_HOLD_COUNT, __ATOMIC_SEQ_CST);
	spin_unlock_irqrestore(&native->count_lock, enabled);

	/* A dark panel keeps the record its power off began; a lit one's record starts from what it is now. */
	if (native->lit != 0U)
		xe_native_record(native);

	/* A lit panel whose power is wanted on is turned off, with the outputs held. */
	if (native->lit != 0U && native->power_on != 0U) {
		drv_xe_outputs_lock(device);
		(void)drv_xe_native_light_off_cold(device);
		drv_xe_outputs_unlock(device);
	}
}

/* Wakes the panel after a system sleep. */
int
drv_xe_native_wake(
	struct xe_device *device)
{
	struct xe_native *native;
	int first_error;
	int error;

	/* Without the native display there is nothing to wake. */
	native = device->native;
	if (native == NULL)
		return 0;
	first_error = 0;

	/* The core's state goes back first, whatever the panel's power is wanted: the external outputs are not lit yet. */
	if (native->core_cold != 0U) {
		if (native->core_failed == 0U)
			first_error = xe_native_core_restore(native);
		native->core_cold = 0U;
	}

	/* A core that failed has no panel to light; its holds move to the dark set, as a power off's do. */
	if (native->core_failed != 0U) {
		xe_native_dark_enter(native);
		drv_xe_overlay_wake(device);
		return first_error;
	}

	/* A panel whose power is wanted off stays dark. */
	if (native->power_on == 0U) {
		xe_native_dark_enter(native);
		drv_xe_overlay_wake(device);
		return first_error;
	}

	/* A dark panel is lit from cold, with the outputs held. */
	if (native->lit == 0U) {
		drv_xe_outputs_lock(device);
		error = drv_xe_native_light_cold(device);
		drv_xe_outputs_unlock(device);

		/* A light that failed leaves the panel dark as a power off does, its power still wanted: the first error is the answer. */
		if (error != 0) {
			if (first_error == 0)
				first_error = error;
			xe_native_dark_enter(native);
			drv_xe_overlay_wake(device);
			return first_error;
		}
	}

	/* The panel is lit: what the sleep recorded is played back, each family's hold cleared after its record, and the overlay is told. */
	xe_native_replay(native);
	drv_xe_overlay_wake(device);

	/* Succeeded: the first error, if the power demand's answer was one. */
	return first_error;
}

/*
 * Changes the panel's power for the display power request.
 *
 * Only a sleep's hold on the panel (the bit in the device's set, not the
 * power off's own in the dark set) makes the request a record: a power on
 * has to light a panel a power off made dark.
 */
int
drv_xe_native_power(
	struct xe_device *device,
	unsigned state)
{
	struct xe_native *native;
	unsigned held;
	int error;

	/* Without the native display there is no panel of ours; the caller turns the light. */
	native = device->native;
	if (native == NULL)
		return ENODEV;

	/* The states there are. */
	if (state != GPU_DISPLAY_POWER_ON && state != GPU_DISPLAY_POWER_OFF && state != GPU_DISPLAY_POWER_SUSPEND)
		return EINVAL;

	/* After the display core failed there is no panel to light, and one already dark stays so. */
	if (native->core_failed != 0U) {
		if (state == GPU_DISPLAY_POWER_ON)
			return EIO;
		return 0;
	}

	/* A sleeping panel only has the wanted power recorded; the wake follows it. */
	held = __atomic_load_n(&device->display_quiesced, __ATOMIC_SEQ_CST);
	if ((held & XE_HOLD_PANEL) != 0U) {
		native->power_on = 0U;
		if (state == GPU_DISPLAY_POWER_ON)
			native->power_on = 1U;
		return 0;
	}

	/* Off and suspend turn the panel off from cold. */
	if (state != GPU_DISPLAY_POWER_ON) {
		xe_native_power_off(native);
		return 0;
	}

	/* On lights it again. */
	error = xe_native_power_on(native);

	/* Reports a cold light that failed (the panel is dark and the next request tries again). */
	return error;
}

/* Reports whether the panel's power is wanted on. */
int
drv_xe_native_power_wanted(
	struct xe_device *device)
{
	struct xe_native *native;

	/* Without the native display the firmware's panel stays on. */
	native = device->native;
	if (native == NULL)
		return 1;

	/* The wanted power of the last request. */
	if (native->power_on == 0U)
		return 0;

	/* Succeeded: the panel's power is wanted on. */
	return 1;
}

/* Reports whether the device may enter a system sleep for its display. */
int
drv_xe_native_sleep_allowed(
	struct xe_device *device)
{
	struct xe_native *native;

	/* Without the native display the firmware's pipe cannot be put back. */
	native = device->native;
	if (native == NULL) {
		kern_logf("xe: display: the native display is not driven; the sleep is refused\n");
		return EBUSY;
	}

	/* After the display core failed there is no display to put back. */
	if (native->core_failed != 0U) {
		kern_logf("xe: display: the display core failed; the sleep is refused\n");
		return EBUSY;
	}

	/* A CD clock that cannot be raised again would leave the panel's mode without the clock it needs. */
	if (native->cdclk.rise_off != 0U) {
		kern_logf("xe: display: the CD clock cannot be raised again; the sleep is refused\n");
		return EBUSY;
	}

	/* Succeeded: the sleep may go on. */
	return 0;
}

/*
 * Powers the display core down for a system sleep.  Under the display
 * gate: a CD clock that cannot be raised again refuses it (nothing is
 * written, and the power up that follows has nothing to undo); else the
 * power demand is lowered, the core's first half goes down, the CD clock
 * stops, the second half goes down and DC9 is entered.  The first failure
 * stops it: a part way down core is put back by the power up, so a later
 * step on top of it would be of no use.
 */
int
drv_xe_native_core_down(
	struct xe_device *device)
{
	struct xe_native *native;
	struct mutex *gate;
	int error;

	/* Without the native display the sleep is refused before this is asked, and nothing of ours is on. */
	native = device->native;
	if (native == NULL)
		return 0;

	/* The display gate is held for the whole power down. */
	gate = drv_xe_de_gate(&native->de);
	if (gate != NULL)
		mutex_lock(gate);

	/* A clock that cannot be raised again would be left at the lowest row; nothing is written and the power up has nothing to undo. */
	if (native->cdclk.rise_off != 0U) {
		if (gate != NULL)
			mutex_unlock(gate);
		kern_logf("xe: display: the CD clock cannot be raised again; the sleep is refused\n");
		return EBUSY;
	}

	/* The power down has begun: the power up that follows it is to run. */
	native->core_down_ran = 1U;

	/* The power demand first, then each part of the core in order, the first failure stopping them. */
	xe_native_demand_lower_locked(native);
	error = drv_xe_de_core_down_a(&native->de);
	if (error == 0)
		error = drv_xe_cdclk_off(&native->de, &native->cdclk);
	if (error == 0)
		error = drv_xe_de_core_down_b(&native->de);
	if (error == 0)
		error = drv_xe_de_enter_dc9(&native->de);

	/* Succeeded or not: the first failure. */
	if (gate != NULL)
		mutex_unlock(gate);
	return error;
}

/*
 * Powers the display core up, after a system sleep or after a power down
 * that stopped part way.  Under the display gate: DC9 is left, the first
 * half comes up, the CD clock starts at the table's lowest row, the second
 * half comes up, the DMC's program is loaded again and the CD clock is
 * raised to its base.  Every step is tried.  A failure of the halves, the
 * clock's start or its raise leaves the core failed for good: no DC state
 * from then on, the flips failed and the panel dark.
 */
int
drv_xe_native_core_up(
	struct xe_device *device)
{
	struct xe_native *native;
	struct mutex *gate;
	int first;
	int error;

	/* Without the native display there is no core of ours. */
	native = device->native;
	if (native == NULL)
		return 0;

	/* The display gate is held for the whole power up. */
	gate = drv_xe_de_gate(&native->de);
	if (gate != NULL)
		mutex_lock(gate);

	/* A power down that never began (it refused before it wrote) left the core as it was. */
	if (native->core_down_ran == 0U) {
		if (gate != NULL)
			mutex_unlock(gate);
		return 0;
	}

	/* DC9 is left (nothing is written when it was not entered), and the core comes up, every step tried. */
	first = 0;
	(void)drv_xe_de_leave_dc9(&native->de);
	error = drv_xe_de_core_up_a(&native->de);
	if (error != 0)
		first = error;
	error = drv_xe_cdclk_on(&native->de, &native->cdclk);
	if (error != 0 && first == 0)
		first = error;
	error = drv_xe_de_core_up_b(&native->de);
	if (error != 0 && first == 0)
		first = error;

	/* The DMC's program again; one that does not load only keeps the DC states off, it is not the core's failure. */
	(void)drv_xe_dmc_reload(&native->dmc, &native->de);

	/* The CD clock goes up to its base when changes are allowed; one that does not leaves the panel's mode without the clock it needs. */
	if (native->cdclk.legal != 0U) {
		error = drv_xe_cdclk_set(&native->de, &native->cdclk, native->cdclk.base_khz);
		if (error != 0 && first == 0)
			first = error;
	}

	/* The wake puts the core's state back; the power down is over. */
	native->core_cold = 1U;
	native->core_down_ran = 0U;

	/* A failure of the core: no DC state from now on, taken under the gate. */
	if (first != 0)
		drv_xe_de_dc_off_get(&native->de, XE_DC_GONE);
	if (gate != NULL)
		mutex_unlock(gate);

	/* The flips fail and the core's failure is told, under the cursor lock (the cursor's registers are not touched: the cursor is held). */
	if (first != 0) {
		mutex_lock(&native->cursor_lock);
		native->core_failed = 1U;
		native->failed = 1U;
		mutex_unlock(&native->cursor_lock);
		kern_logf("xe: display: the display core did not come up (error %d); the panel stays dark until the next boot\n", first);
	}

	/* Succeeded or not: the first error. */
	return first;
}

/*
 * Lowers the power demand for the runtime sleep, with the outputs' mutex
 * held by the caller.  The DC states are held off for the writes: the
 * DMC may be in DC6 once no output is lit.
 */
void
drv_xe_native_demand_lower(
	struct xe_device *device)
{
	struct xe_native *native;
	struct mutex *gate;

	/* Without the native display, or after its core failed, there is no demand of ours to lower. */
	native = device->native;
	if (native == NULL || native->core_failed != 0U)
		return;

	/* The DC states off, then the gate, for the writes only. */
	drv_xe_de_dc_off_get(&native->de, XE_DC_PANEL);
	gate = drv_xe_de_gate(&native->de);
	if (gate != NULL)
		mutex_lock(gate);
	xe_native_demand_lower_locked(native);
	if (gate != NULL)
		mutex_unlock(gate);
	drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);
}

/*
 * Puts the power demand back after the runtime sleep, with the outputs'
 * mutex held by the caller, under the DC states held off as the lowering
 * is.  Returns 0, or ETIMEDOUT; the holder is let go all the same.
 */
int
drv_xe_native_demand_restore(
	struct xe_device *device)
{
	struct xe_native *native;
	struct mutex *gate;
	int error;

	/* Without the native display, or after its core failed, there is no demand of ours to put back. */
	native = device->native;
	if (native == NULL || native->core_failed != 0U)
		return 0;

	/* The DC states off, then the gate, for the writes only. */
	drv_xe_de_dc_off_get(&native->de, XE_DC_PANEL);
	gate = drv_xe_de_gate(&native->de);
	if (gate != NULL)
		mutex_lock(gate);
	error = xe_native_demand_restore_locked(native);
	if (gate != NULL)
		mutex_unlock(gate);
	drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);

	/* Succeeded or not: the request's answer. */
	return error;
}

/*
 * ==== The sleep and the power off (static steps) ====
 */

/* Reports the refresh the firmware runs the panel at: the list's first entry's, else the measured one. */
static uint32_t
xe_native_refresh_firmware_millihz(
	const struct xe_native *native)
{
	/* With a list, the firmware's entry. */
	if (native->refreshes.count >= 1U)
		return native->refreshes.modes[native->refreshes.firmware].refresh_millihz;

	/* Succeeded: the measured refresh. */
	return native->refresh_millihz;
}

/* Starts the record a sleep or a power off keeps from what the lit panel is now. */
static void
xe_native_record(
	struct xe_native *native)
{
	/* The lease, the pipe's extent and the refresh. */
	native->held_lease = native->lease;
	native->held_panel_mode = native->panel_mode;
	native->held_refresh_millihz = native->refresh_millihz;
	if (native->refreshes.count >= 1U)
		native->held_refresh_millihz = native->refresh_now;

	/* The frame the plane shows, when a lease flipped it. */
	native->held_frame_valid = 0U;
	if (native->lease != 0U && native->armed_valid != 0U) {
		native->held_frame_valid = 1U;
		native->held_surface = native->armed_surface;
		native->held_stride = native->armed_stride;
		native->held_format = native->armed_format;
		native->held_tile4 = native->armed_tile4;
		native->held_buffer = native->armed_buffer;
	}
	native->held_tick_valid = 0U;
}

/*
 * Turns the panel off from cold for a power off.  A lit panel has the
 * overlay's picture taken off, its state recorded and its families held
 * dark, and the panel goes off with the outputs' mutex held; a dark one (a
 * light that failed, or a second power off) keeps the record and the holds
 * it has.  The wanted power becomes off.  The caller holds the lease mutex.
 */
static void
xe_native_power_off(
	struct xe_native *native)
{
	struct xe_device *device;

	device = native->device;

	/* Only a lit panel has a state to record and a power to take. */
	if (native->lit != 0U) {
		/* The overlay's picture comes off first, before the families are held (its frame wait would run into the count's hold; a failed native display shows copies). */
		if (native->failed == 0U)
			drv_xe_overlay_yield(device);

		/* The record starts from what the panel is now, and the families are held dark. */
		xe_native_record(native);
		xe_native_dark_enter(native);

		/* The cold off, with the outputs held: it writes what the external outputs share. */
		drv_xe_outputs_lock(device);
		(void)drv_xe_native_light_off_cold(device);
		drv_xe_outputs_unlock(device);
	}

	/* The panel is wanted off whatever the cold off did. */
	native->power_on = 0U;
}

/*
 * Turns the panel on for a power on: a dark panel is lit from cold, with
 * the outputs held; then what the power off recorded is played back, the
 * light is turned on and the overlay is told.  A lit panel with nothing
 * held is left alone.  Returns 0, or the cold light's error (the panel
 * stays dark with its holds, and the next power on tries again).  The
 * caller holds the lease mutex.
 */
static int
xe_native_power_on(
	struct xe_native *native)
{
	struct xe_device *device;
	unsigned dark;
	int error;

	device = native->device;
	native->power_on = 1U;

	/* A lit panel with no hold left has nothing to turn on. */
	dark = __atomic_load_n(&native->dark, __ATOMIC_SEQ_CST);
	if (native->lit != 0U && dark == 0U)
		return 0;

	/* A dark panel is lit from cold. */
	if (native->lit == 0U) {
		drv_xe_outputs_lock(device);
		error = drv_xe_native_light_cold(device);
		drv_xe_outputs_unlock(device);
		if (error != 0)
			return error;
	}

	/* The record is played back (a lit panel's holds that were left go with it), then the light, then the overlay. */
	xe_native_replay(native);
	drv_xe_backlight_light(device);
	drv_xe_overlay_wake(device);

	/* Succeeded: the panel is lit and shows what it showed. */
	return 0;
}

/*
 * Records a frame presented while the panel is held: it is copied into the
 * buffer the plane does not show, which is shown when the panel is lit
 * again, and no register is written.
 */
static int
xe_native_present_held(
	struct xe_native *native,
	struct xe_user_object *frame,
	const struct xe_frame_layout *layout)
{
	unsigned index;

	/* Into the buffer the plane does not show. */
	index = native->back;
	xe_native_copy(native, frame, layout);

	/* The frame to show when lit, and the buffers' turn. */
	native->held_frame_valid = 1U;
	native->held_surface = (uint32_t)native->buffers[index].ggtt_address & XE_DE_PLANE_SURFACE_MASK;
	native->held_stride = native->buffer_stride;
	native->held_format = layout->format;
	native->held_tile4 = 0U;
	native->held_buffer = index;
	native->back ^= 1U;
	native->copied_frames++;

	/* The wait answers with the time of this frame. */
	native->held_tick = clock_ticks();
	native->held_tick_valid = 1U;

	/* Succeeded: the frame is recorded. */
	return 0;
}

/*
 * Moves the panel's holds from the sleep to the dark set: the cursor's and
 * the count's, each under its lock (the dark bit before the sleep's is
 * cleared, so the family is never unheld), and the panel's, which the
 * caller, holding the lease mutex, sets.  The light's is the backlight's.
 */
static void
xe_native_dark_enter(
	struct xe_native *native)
{
	struct xe_device *device;
	unsigned long enabled;

	device = native->device;

	/* The cursor's. */
	mutex_lock(&native->cursor_lock);
	(void)__atomic_fetch_or(&native->dark, XE_HOLD_CURSOR, __ATOMIC_SEQ_CST);
	(void)__atomic_fetch_and(&device->display_quiesced, ~(unsigned)XE_HOLD_CURSOR, __ATOMIC_SEQ_CST);
	mutex_unlock(&native->cursor_lock);

	/* The count's. */
	enabled = spin_lock_irqsave(&native->count_lock);
	(void)__atomic_fetch_or(&native->dark, XE_HOLD_COUNT, __ATOMIC_SEQ_CST);
	(void)__atomic_fetch_and(&device->display_quiesced, ~(unsigned)XE_HOLD_COUNT, __ATOMIC_SEQ_CST);
	spin_unlock_irqrestore(&native->count_lock, enabled);

	/* The panel's, under the lease mutex. */
	(void)__atomic_fetch_or(&native->dark, XE_HOLD_PANEL, __ATOMIC_SEQ_CST);
}

/*
 * Plays back what the sleep or the power off recorded, the panel lit, and
 * clears each family's holds after its record is played back, under its
 * lock: the cursor's, the count's, and the panel's dark bit (the sleep's
 * panel bit is the caller's, once the whole is back).  The caller holds
 * the lease mutex.
 */
static void
xe_native_replay(
	struct xe_native *native)
{
	struct xe_device *device;
	unsigned long enabled;
	unsigned buffer;
	unsigned found;

	device = native->device;

	/* The cursor: the plane written again for the recorded image and place, then the holds cleared. */
	mutex_lock(&native->cursor_lock);
	if (native->cursor_ready != 0U && native->failed == 0U)
		drv_xe_cursor_restore(&native->cursor);
	(void)__atomic_fetch_and(&device->display_quiesced, ~(unsigned)XE_HOLD_CURSOR, __ATOMIC_SEQ_CST);
	(void)__atomic_fetch_and(&native->dark, ~(unsigned)XE_HOLD_CURSOR, __ATOMIC_SEQ_CST);
	mutex_unlock(&native->cursor_lock);

	/* The count goes on from the counter as it is now (the power's loss started it again from 0), then the holds are cleared. */
	enabled = spin_lock_irqsave(&native->count_lock);
	native->counter_last = drv_xe_de_read(&native->de, XE_DE_FRAME_COUNT + native->plane_offset);
	(void)__atomic_fetch_and(&device->display_quiesced, ~(unsigned)XE_HOLD_COUNT, __ATOMIC_SEQ_CST);
	(void)__atomic_fetch_and(&native->dark, ~(unsigned)XE_HOLD_COUNT, __ATOMIC_SEQ_CST);
	spin_unlock_irqrestore(&native->count_lock, enabled);

	/* A failed native display shows the firmware's framebuffer by copies, which the bootfb display makes: nothing of the lease is played back. */
	if (native->failed != 0U) {
		(void)__atomic_fetch_and(&native->dark, ~(unsigned)XE_HOLD_PANEL, __ATOMIC_SEQ_CST);
		return;
	}

	/* No lease: the firmware's plane, and the generator a change stopped started again. */
	if (native->held_lease == 0U) {
		xe_native_restore(native);
		(void)__atomic_fetch_and(&native->dark, ~(unsigned)XE_HOLD_PANEL, __ATOMIC_SEQ_CST);
		return;
	}

	/* The pipe at the panel's extent, then the refresh, then the frame. */
	if (native->held_panel_mode != 0U && native->panel_mode == 0U)
		xe_native_enter_panel(native);
	else if (native->failed == 0U && native->panel.decision == XE_PANEL_SAME)
		xe_native_same_wm(native);
	if (native->failed == 0U && native->refreshes.count >= 2U && native->held_refresh_millihz != 0U) {
		if (xe_native_refresh_find(native, native->held_refresh_millihz, &found) == 0 && found != native->refresh_index)
			(void)xe_native_refresh_to(native, found);
	}
	if (native->failed == 0U && native->held_frame_valid != 0U && (native->held_tile4 == 0U || native->tile4_wm != 0U)) {
		xe_native_arm(native, native->held_surface, native->held_stride, native->held_format, (int)native->held_tile4);

		/* The buffer the plane does not show is the other one. */
		buffer = native->held_buffer;
		if (buffer < 2U)
			native->back = buffer ^ 1U;
	}

	/* The panel's dark bit goes once the whole is back. */
	(void)__atomic_fetch_and(&native->dark, ~(unsigned)XE_HOLD_PANEL, __ATOMIC_SEQ_CST);
}

/*
 * Lowers the power demand's pipe, PHY, DDI clock and PLL fields to those
 * of a display with no pipe lit (the voltage, the CD clock's MHz, the
 * display buffer slices and the rest are kept).  The caller holds the
 * display gate and the DC states off, and no pipe or output is on.  The
 * previous request's answer is waited for first; a request that cannot
 * be written or is not answered is a line, not a failure (the only cost
 * is power).
 */
static void
xe_native_demand_lower_locked(
	struct xe_native *native)
{
	uint32_t before0;
	uint32_t before1;
	uint32_t word0;
	uint32_t word1;
	uint32_t last;
	int error;

	/* The previous request's answer first. */
	error = drv_xe_cdclk_demand_idle(&native->de);
	if (error != 0) {
		kern_logf("xe: display: a power demand is still in flight; the power demand is not lowered\n");
		return;
	}

	/* The two words as they are, and as a display with no pipe lit has them. */
	before0 = drv_xe_de_read(&native->de, XE_NATIVE_PMDEMAND0);
	before1 = drv_xe_de_read(&native->de, XE_NATIVE_PMDEMAND1) & ~XE_NATIVE_PMDEMAND_ENABLE;
	word0 = before0;
	word1 = before1;
	drv_xe_pipe_pmdemand_idle_words(&word0, &word1);
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: power demand lowered (0x%08x 0x%08x -> 0x%08x 0x%08x)\n", (unsigned)before0, (unsigned)before1, (unsigned)word0, (unsigned)word1);

	/* Words that are the display's already are not written. */
	if (word0 == before0 && word1 == before1)
		return;

	/* The request, and the PUnit's answer. */
	drv_xe_de_write(&native->de, XE_NATIVE_PMDEMAND0, word0);
	drv_xe_de_write(&native->de, XE_NATIVE_PMDEMAND1, word1 | XE_NATIVE_PMDEMAND_ENABLE);
	error = drv_xe_de_wait(&native->de, XE_NATIVE_PMDEMAND1, XE_NATIVE_PMDEMAND_ENABLE, 0U, XE_NATIVE_PMDEMAND_US, &last);
	if (error != 0)
		kern_logf("xe: display: the PUnit did not answer the power demand (0x%08x 0x%08x)\n", (unsigned)word0, (unsigned)last);
}

/*
 * Puts the power demand's pipe and the other fields of the display the
 * takeover read back, after the core's power up.  The caller holds the
 * display gate; the XE_DC_PANEL holder is taken by the caller.  Returns 0,
 * or ETIMEDOUT (a line) when the previous request is not answered or this
 * one is not.
 */
static int
xe_native_demand_restore_locked(
	struct xe_native *native)
{
	uint32_t word0;
	uint32_t word1;
	uint32_t last;
	int error;

	/* The previous request's answer first. */
	error = drv_xe_cdclk_demand_idle(&native->de);
	if (error != 0) {
		kern_logf("xe: display: a power demand is still in flight; the power demand is not restored\n");
		return ETIMEDOUT;
	}

	/* The takeover's fields but the voltage, the CD clock's MHz and the display buffer slices, which the core's power up wrote. */
	word0 = drv_xe_de_read(&native->de, XE_NATIVE_PMDEMAND0);
	word1 = drv_xe_de_read(&native->de, XE_NATIVE_PMDEMAND1) & ~XE_NATIVE_PMDEMAND_ENABLE;
	drv_xe_pipe_pmdemand_display_words(native->cdclk.demand, &word0, &word1);

	/* The request, and the PUnit's answer. */
	drv_xe_de_write(&native->de, XE_NATIVE_PMDEMAND0, word0);
	drv_xe_de_write(&native->de, XE_NATIVE_PMDEMAND1, word1 | XE_NATIVE_PMDEMAND_ENABLE);
	error = drv_xe_de_wait(&native->de, XE_NATIVE_PMDEMAND1, XE_NATIVE_PMDEMAND_ENABLE, 0U, XE_NATIVE_PMDEMAND_US, &last);
	if (error != 0) {
		kern_logf("xe: display: the PUnit did not answer the power demand (0x%08x 0x%08x)\n", (unsigned)word0, (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the demand is the takeover's again. */
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: display: power demand restored (0x%08x 0x%08x)\n", (unsigned)word0, (unsigned)word1);
	return 0;
}

/*
 * Puts the display core's state back after its power up, with the
 * outputs held and the display gate taken: the power demand's fields, then
 * the memory bus's join, hash and pipe select as the takeover read them
 * (the throttle kept) and the trackers written again for the join.
 * Returns the power demand's error (the memory bus is written all the same).
 */
static int
xe_native_core_restore(
	struct xe_native *native)
{
	struct xe_device *device;
	struct mutex *gate;
	int error;

	device = native->device;

	/* The outputs first (the lease mutex is held), then the gate, under the panel's holder. */
	drv_xe_outputs_lock(device);
	drv_xe_de_dc_off_get(&native->de, XE_DC_PANEL);
	gate = drv_xe_de_gate(&native->de);
	if (gate != NULL)
		mutex_lock(gate);

	/* The power demand's fields, then the memory bus and the trackers. */
	error = xe_native_demand_restore_locked(native);
	(void)drv_xe_de_rmw(&native->de, XE_NATIVE_MBUS_CONTROL, XE_NATIVE_MBUS_RESTORED, native->cdclk.mbus & XE_NATIVE_MBUS_RESTORED);
	drv_xe_cdclk_ratio_update(&native->de, &native->cdclk);

	if (gate != NULL)
		mutex_unlock(gate);
	drv_xe_de_dc_off_put(&native->de, XE_DC_PANEL);
	drv_xe_outputs_unlock(device);

	/* Succeeded or not, the core is back. */
	return error;
}

/*
 * ==== The panel's cold power off (static steps) ====
 */

/* Waits until the time given has passed since a tick. */
static void
xe_native_wait_since(
	uint64_t since,
	unsigned milliseconds)
{
	uint64_t deadline;
	uint64_t now;

	/* The tick the wait ends at. */
	deadline = since + kern_ms_to_ticks(milliseconds);

	/* Sleeps until the tick has come. */
	for (;;) {
		now = clock_ticks();
		if (now >= deadline)
			break;

		sched_sleep(deadline);
	}
}

/*
 * Reports a power sequencer delay in milliseconds from the word that
 * holds it (100 microsecond units in the low 13 bits, rounded up), or the
 * fallback when the word holds none.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/
 * intel_pps.c (pps_units_to_msecs(), the defaults in
 * pps_init_delays_spec()).
 */
static unsigned
xe_native_pps_delay_ms(
	uint32_t word,
	unsigned fallback_ms)
{
	unsigned units;

	/* An unset delay is the standard's limit. */
	units = word & XE_NATIVE_PPS_DELAY_MASK;
	if (units == 0U)
		return fallback_ms;

	/* Succeeded: the delay in whole milliseconds, rounded up. */
	return (units + XE_NATIVE_PPS_UNITS_PER_MS - 1U) / XE_NATIVE_PPS_UNITS_PER_MS;
}

/* Reports the offset of the registers of the power sequencer that runs the panel. */
static uint32_t
xe_native_pps_at(
	const struct xe_native *native)
{
	/* The sequencers' registers are a fixed distance apart. */
	return XE_NATIVE_PPS_BASE + native->firmware.pps_index * XE_NATIVE_PPS_STRIDE;
}

/*
 * Makes the sequencer the backlight's controller names the one that runs
 * the panel.  The backlight's controller, when it knows one, wins over
 * the one the takeover found powered; it is read here, outside the
 * backlight's mutex, and not in the light's calls.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pps.c (pps_init_late(): the
 * backlight's controller is the sequencer of a panel when there are two).
 */
static void
xe_native_pps_choose(
	struct xe_native *native)
{
	int controller;

	/* The controller the backlight's table named, or none. */
	controller = drv_xe_backlight_controller(native->device);
	if (controller < 0)
		return;

	/* A controller there is no sequencer for is no answer. */
	if ((unsigned)controller >= XE_NATIVE_PPS_COUNT)
		return;

	/* The same one as the takeover found: nothing to say. */
	if ((unsigned)controller == native->firmware.pps_index)
		return;

	/* The backlight's controller wins, and the log says so once (the choice stays). */
	kern_logf("xe: display: the panel power sequencer is %d (the backlight's), not %u (the one found powered)\n",
	    controller,
	    native->firmware.pps_index);
	native->firmware.pps_index = (unsigned)controller;
}

/* Keeps the first step's error. */
static void
xe_native_off_note(
	int *first_error,
	int error)
{
	/* An earlier step's error is the one reported. */
	if (*first_error != 0)
		return;

	*first_error = error;
}

/*
 * Stops the variable refresh timing generator while the transcoder runs,
 * when it runs: the control without its enable and the generator's live
 * enable waited clear, then the push control 0.  *stopped says whether
 * the generator ran (and so needs its own words cleared afterwards).
 * Returns 0, or ETIMEDOUT when the live enable did not clear.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_disable(),
 * trans_vrr_ctl(): the control of a display after 13 keeps the flip line
 * and the guardband only).
 */
static int
xe_native_off_vrr_stop(
	struct xe_native *native,
	int *stopped)
{
	uint32_t control;
	uint32_t last;
	int error;

	/* A generator that is not enabled needs no stop. */
	*stopped = 0;
	control = drv_xe_de_read(&native->de, XE_DE_VRR_CONTROL);
	if ((control & XE_DE_VRR_ENABLE) == 0U)
		return 0;
	*stopped = 1;

	/* The control without its enable, its guardband kept from the takeover. */
	drv_xe_de_write(&native->de,
	    XE_DE_VRR_CONTROL,
	    XE_DE_VRR_FLIP_LINE_ENABLE | (native->firmware.vrr_control & XE_NATIVE_VRR_GUARDBAND_MASK));

	/* The generator is stopped when its live enable clears. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, XE_DE_VRR_STATUS, XE_DE_VRR_LIVE, 0U, XE_NATIVE_VRR_WAIT_US, &last);
	if (error != 0)
		kern_logf("xe: display: the variable refresh timing generator did not stop for the power off (status 0x%08x)\n", (unsigned)last);

	/* The push control goes. */
	drv_xe_de_write(&native->de, XE_DE_VRR_PUSH, 0U);

	/* Reports whether the generator stopped. */
	if (error != 0)
		return ETIMEDOUT;

	/* Succeeded: the generator is stopped. */
	return 0;
}

/*
 * Clears the variable refresh timing generator's control once the
 * transcoder is stopped, and waits for its live enable and the push
 * control.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_transcoder_disable()).
 */
static void
xe_native_off_vrr_end(
	struct xe_native *native,
	int *first_error)
{
	uint32_t last;
	int error;

	/* The control cleared. */
	drv_xe_de_write(&native->de, XE_DE_VRR_CONTROL, 0U);

	/* Its live enable clears. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, XE_DE_VRR_STATUS, XE_DE_VRR_LIVE, 0U, XE_NATIVE_VRR_WAIT_US, &last);
	if (error != 0) {
		kern_logf("xe: display: the variable refresh timing generator's live enable stayed set (status 0x%08x)\n", (unsigned)last);
		xe_native_off_note(first_error, ETIMEDOUT);
	}

	/* The push control goes. */
	drv_xe_de_write(&native->de, XE_DE_VRR_PUSH, 0U);
}

/*
 * Turns the universal planes and the cursor off and waits one frame for
 * the change to take: each plane's control 0 and its surface armed 0.
 * The cursor is written under its own lock (the cursor's entries only
 * record while the panel is held dark).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c
 * (intel_crtc_disable_planes()).
 */
static void
xe_native_off_planes(
	struct xe_native *native)
{
	uint32_t at;
	unsigned plane;

	/* Every plane of the pipe: the control first, the surface after. */
	for (plane = 1U;
	     plane <= XE_NATIVE_UNIVERSAL_PLANES;
	     plane++) {
		at = XE_DE_PLANE_AT(0U, plane);
		drv_xe_de_write(&native->de, XE_DE_PLANE_CONTROL + at, 0U);
		drv_xe_de_write(&native->de, XE_DE_PLANE_SURFACE + at, 0U);
	}

	/* The cursor plane, when the display made one. */
	if (native->cursor_ready != 0) {
		mutex_lock(&native->cursor_lock);

		drv_xe_de_write(&native->de, XE_DE_CURSOR_CONTROL, 0U);
		drv_xe_de_write(&native->de, XE_DE_CURSOR_BASE, 0U);

		mutex_unlock(&native->cursor_lock);
	}

	/* The changes take at the next vertical blank. */
	xe_native_wait_frames(native, 1U);
}

/*
 * Stops the transcoder and waits for its state to say so.  Returns 0, or
 * ETIMEDOUT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_disable_transcoder()).
 */
static int
xe_native_off_transcoder(
	struct xe_native *native)
{
	uint32_t last;
	int error;

	/* The enable goes. */
	(void)drv_xe_de_rmw(&native->de, XE_DE_TRANSCODER_CONFIG, XE_DE_TRANSCODER_ENABLE, 0U);

	/* The transcoder has stopped when its state clears. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, XE_DE_TRANSCODER_CONFIG, XE_NATIVE_TRANS_RUNNING, 0U, XE_NATIVE_TRANS_STOP_US, &last);
	if (error != 0) {
		kern_logf("xe: display: the transcoder did not stop for the power off (0x%08x)\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the transcoder is stopped. */
	return 0;
}

/*
 * Clears the transcoder's DDI function: the second word 0, the first
 * without its enable, port and mode (the other fields stay).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c
 * (intel_ddi_disable_transcoder_func()).
 */
static void
xe_native_off_ddi_function(
	struct xe_native *native)
{
	uint32_t function;

	/* The second function word first. */
	drv_xe_de_write(&native->de, XE_NATIVE_DDI_FUNCTION2, 0U);

	/* The first, with the fields that name the port and the mode cleared. */
	function = drv_xe_de_read(&native->de, XE_DE_DDI_FUNCTION);
	drv_xe_pipe_transcoder_ddi_select(&native->de, 0U, function & XE_NATIVE_DDI_FUNCTION_KEEP);
}

/*
 * Turns off the scalers the pipe uses (the enabled ones): the control,
 * the position and the size 0.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_scaler_disable() and
 * skl_detach_scaler()).
 */
static void
xe_native_off_scalers(
	struct xe_native *native)
{
	uint32_t control;
	uint32_t at;
	unsigned index;

	/* Each scaler of the pipe that runs. */
	for (index = 0U;
	     index < XE_NATIVE_SCALERS;
	     index++) {
		at = index * XE_DE_SCALER_STRIDE;
		control = drv_xe_de_read(&native->de, XE_DE_SCALER_CONTROL + at);
		if ((control & XE_DE_SCALER_ENABLE) == 0U)
			continue;

		drv_xe_de_write(&native->de, XE_DE_SCALER_CONTROL + at, 0U);
		drv_xe_de_write(&native->de, XE_DE_SCALER_POSITION + at, 0U);
		drv_xe_de_write(&native->de, XE_DE_SCALER_SIZE + at, 0U);
	}
}

/*
 * Puts the sink to D3 over the panel's AUX channel (its power is asked
 * for here and let go with the pipe's well).  A sink that does not answer
 * is logged and the power off goes on.  Returns 0, or ETIMEDOUT when the
 * channel timed out.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_set_power(): D3).
 */
static int
xe_native_off_sink(
	struct xe_native *native)
{
	uint8_t byte;
	int error;

	/* The channel's state (made at the start) is made again, so a failed start leaves nothing stale. */
	error = drv_xe_aux_init(&native->aux, &native->de, XE_AUX_A);
	if (error != 0) {
		kern_logf("xe: display: the panel's AUX channel is not available for the power off (%d)\n", error);
		return 0;
	}

	/* The channel's power, the sink's sleep. */
	drv_xe_aux_power(&native->aux, 1);
	byte = XE_NATIVE_DPCD_POWER_D3;
	error = drv_xe_aux_dpcd(&native->aux, 1, XE_NATIVE_DPCD_POWER, &byte, 1U);
	if (error != 0)
		kern_logf("xe: display: the sink did not take D3 (%d)\n", error);

	/* Only a channel that timed out counts as a timeout. */
	if (error == ETIMEDOUT)
		return ETIMEDOUT;

	/* Succeeded, or the sink refused and the power off goes on. */
	return 0;
}

/*
 * Turns the panel's power off: the sequencer's power, reset, VDD and
 * enable cleared, its status waited for, and the tick the power went kept
 * for the wait before it may come on again.  Returns 0, or ETIMEDOUT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pps.c (intel_pps_off_unlocked(),
 * wait_panel_off()).
 */
static int
xe_native_off_pps(
	struct xe_native *native)
{
	uint32_t base;
	uint32_t last;
	int error;

	/* The sequencer's control without the power, the reset, the VDD and the enable. */
	base = xe_native_pps_at(native);
	(void)drv_xe_de_rmw(&native->de,
	    base + XE_NATIVE_PPS_CONTROL,
	    XE_NATIVE_PPS_POWER_ON | XE_NATIVE_PPS_RESET | XE_NATIVE_PPS_FORCE_VDD | XE_NATIVE_PPS_BLC,
	    0U);

	/* The panel is off when the sequencer reports no power and no sequence running. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, base, XE_NATIVE_PPS_STATUS_ON | XE_NATIVE_PPS_STATUS_SEQUENCE, 0U, XE_NATIVE_PPS_STATUS_WAIT_US, &last);
	if (error != 0)
		kern_logf("xe: display: the panel's power did not go off (status 0x%08x)\n", (unsigned)last);

	/* The wait before the power may come on again counts from now. */
	native->pps_off_tick = clock_ticks();

	/* Reports whether the sequencer said off. */
	if (error != 0)
		return ETIMEDOUT;

	/* Succeeded: the panel's power is off. */
	return 0;
}

/*
 * Takes the PHY's PLL down: port A's PLL and the port clock's gate.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_cx0pll_disable()).
 */
static void
xe_native_off_pll(
	struct xe_native *native)
{
	struct xe_cx0 phy;
	unsigned reversal;
	int error;

	/* The PLL of port A's C10 PHY, with the lanes the takeover found. */
	reversal = 0U;
	if ((native->firmware.port_buf[0] & XE_NATIVE_PORT_REVERSAL) != 0U)
		reversal = 1U;
	error = drv_xe_cx0_init(&phy, &native->de, XE_PORT_A, XE_CX0_BOTH_LANES, reversal);
	if (error == 0)
		drv_xe_cx0_disable(&phy);
	else
		kern_logf("xe: display: the PHY is not available for the power off (%d)\n", error);
}

/*
 * Reports the bit of the pipe DMC's control word that enables a pipe's
 * DMC: the pipes' fields are four bits apart.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_dmc_regs.h lines 287 to 288 (PIPEDMC_ENABLE_MTL()).
 */
static uint32_t
xe_native_pipedmc_enable(
	unsigned pipe)
{
	/* A pipe beyond the word has no field. */
	if (pipe * XE_NATIVE_PIPEDMC_FIELD_BITS >= 32U)
		return 0U;

	/* Succeeded: the pipe's enable bit. */
	return XE_NATIVE_PIPEDMC_ENABLE << (pipe * XE_NATIVE_PIPEDMC_FIELD_BITS);
}

/*
 * Reports the enable bit the native display sets and clears for the
 * pipe's DMC, or 0 when it leaves the DMC alone: the firmware did not
 * have it enabled, or the pipe is not pipe A (the flip queue's and the
 * interrupt's registers it writes with the enable are pipe A's).
 */
static uint32_t
xe_native_pipedmc_bit(
	const struct xe_native *native)
{
	uint32_t bit;

	/* Only pipe A's DMC is handled. */
	if (native->firmware.pipe != 0U)
		return 0U;

	/* A DMC the firmware did not run is not run. */
	bit = xe_native_pipedmc_enable(native->firmware.pipe);
	if ((native->firmware.pipedmc & bit) == 0U)
		return 0U;

	/* Succeeded: the bit. */
	return bit;
}

/*
 * Takes the pipe's power away: the pipe's DMC when the takeover found it
 * enabled, the AUX channel's power and the pipe A well.  The second power
 * well stays, the display core's.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (intel_dmc_disable_pipe()).
 */
static void
xe_native_off_well(
	struct xe_native *native)
{
	uint32_t bit;

	/* The pipe's DMC, when the firmware had it enabled. */
	bit = xe_native_pipedmc_bit(native);
	if (bit != 0U)
		(void)drv_xe_de_rmw(&native->de, XE_NATIVE_PIPEDMC_CONTROL, bit, 0U);

	/* The AUX channel's power, then the pipe's well. */
	drv_xe_aux_power(&native->aux, 0);
	(void)drv_xe_de_well_off(&native->de, XE_DE_WELL_PIPE_A);
}

/*
 * Takes the PHY and the pipe's power away: the PLL, then the pipe's DMC,
 * the AUX channel and the pipe A well.
 */
static void
xe_native_off_phy(
	struct xe_native *native)
{
	/* The PLL first. */
	xe_native_off_pll(native);

	/* Then the pipe's own power. */
	xe_native_off_well(native);
}

/*
 * ==== The panel's cold power on (static steps) ====
 */

/*
 * Writes the display buffer's memory bus box control for pipe A: the
 * firmware's word while the bus is joined, else the word a split bus
 * gives pipe A.  Whether the bus is joined is read now (the join stays
 * in the display core's power gate whatever the panel's power did).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (intel_dbuf_mbus_pre_ddb_update(), pipe_mbus_dbox_ctl()).
 */
static void
xe_native_on_dbox(
	struct xe_native *native)
{
	uint32_t bus;
	uint32_t word;
	unsigned joined;

	/* Whether the memory bus is joined. */
	bus = drv_xe_de_read(&native->de, XE_NATIVE_MBUS_CONTROL);
	joined = 0U;
	if ((bus & XE_NATIVE_MBUS_JOIN) != 0U)
		joined = 1U;

	/* The pipe's box control for that bus. */
	word = drv_xe_pipe_dbox_word(joined, native->firmware.dbox);

	/* A split bus gives pipe A a bank of its own: the credits a display with them adds (a joined bus keeps the firmware's word). */
	if (joined == 0U)
		word |= drv_xe_pipe_dbox_bw(drv_xe_de_traits(&native->de), 0U, 0x1U);
	drv_xe_de_write(&native->de, XE_NATIVE_DBOX, word);
}

/*
 * Enables pipe A's DMC when the takeover found it enabled: its flip queues
 * and scanline compares in their reset state, its interrupts, then its
 * enable bit.  A display whose DMCs have no flip queue has none of the
 * first.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc.c (intel_dmc_enable_pipe(),
 * pipedmc_interrupt_mask()), intel_flipq.c (intel_flipq_reset());
 * Linux 7.2 drivers/gpu/drm/i915/display/intel_dmc.c lines 804 to 841
 * (the flip queue and the interrupts of a pipe DMC on display 20).
 */
static void
xe_native_on_pipe_dmc(
	struct xe_native *native)
{
	uint32_t bit;
	unsigned queue;

	/* A pipe DMC the firmware did not run, or one that is not pipe A's, is left alone. */
	bit = xe_native_pipedmc_bit(native);
	if (bit == 0U)
		return;

	/* A DMC with no flip queue has no queue to reset and no interrupt to take: only its enable. */
	if ((drv_xe_de_traits(&native->de) & XE_DISPLAY_NO_FLIPQ) != 0U) {
		(void)drv_xe_de_rmw(&native->de, XE_NATIVE_PIPEDMC_CONTROL, 0U, bit);
		return;
	}

	/* The flip queue's control and the scanline compares. */
	drv_xe_de_write(&native->de, XE_NATIVE_PIPEDMC_FQ_CONTROL, 0U);
	drv_xe_de_write(&native->de, XE_NATIVE_PIPEDMC_SCAN_LOWER, 0U);
	drv_xe_de_write(&native->de, XE_NATIVE_PIPEDMC_SCAN_UPPER, 0U);

	/* Each queue's head pointer and its clock head pointer. */
	for (queue = 0U;
	     queue < sizeof(xe_native_fpq_head) / sizeof(xe_native_fpq_head[0]);
	     queue++) {
		drv_xe_de_write(&native->de, xe_native_fpq_head[queue], 0U);
		drv_xe_de_write(&native->de, xe_native_fpq_head[queue] + XE_NATIVE_PIPEDMC_FPQ_CHP, 0U);
	}

	/* The atomic tail pointers. */
	drv_xe_de_write(&native->de, XE_NATIVE_PIPEDMC_FPQ_ATOMIC, 0U);

	/* The interrupts the driver takes, the rest masked. */
	drv_xe_de_write(&native->de, XE_NATIVE_PIPEDMC_INTERRUPT, XE_NATIVE_PIPEDMC_INT_BITS);
	drv_xe_de_write(&native->de, XE_NATIVE_PIPEDMC_INT_MASK, ~XE_NATIVE_PIPEDMC_INT_BITS);

	/* The DMC itself. */
	(void)drv_xe_de_rmw(&native->de, XE_NATIVE_PIPEDMC_CONTROL, 0U, bit);
}

/*
 * Reports the panel power cycle delay (T11 plus T12) in milliseconds from a
 * sequencer's control word: the field holds the delay plus one in 100
 * millisecond steps (0 means none), and no delay is the standard's limit.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/
 * intel_pps.c (intel_pps_readout_hw_state(), pps_init_delays()).
 */
static unsigned
xe_native_pps_cycle_ms(
	uint32_t control)
{
	unsigned field;
	unsigned milliseconds;

	/* The field's value; 0 is no delay and 1 is a delay of nothing. */
	field = (control & XE_NATIVE_PPS_CYCLE_MASK) >> XE_NATIVE_PPS_CYCLE_SHIFT;
	milliseconds = 0U;
	if (field != 0U)
		milliseconds = (field - 1U) * XE_NATIVE_PPS_CYCLE_STEP_MS;

	/* An unset delay is the standard's limit. */
	if (milliseconds == 0U)
		return XE_NATIVE_PPS_T12_MS;

	/* Succeeded: the delay. */
	return milliseconds;
}

/* Reports a delay field in 100 microsecond units, or the standard's limit in milliseconds as units when the field is 0. */
static uint32_t
xe_native_pps_units(
	uint32_t units,
	unsigned fallback_ms)
{
	/* A set delay is kept. */
	if (units != 0U)
		return units;

	/* An unset delay is the standard's limit. */
	return fallback_ms * XE_NATIVE_PPS_UNITS_PER_MS;
}

/*
 * Brings the panel's power up: the sequencer's delays and power cycle
 * delay as the takeover had them (the standard's limit for one that is
 * 0), the wait for the last power off's cycle, the power and the reset
 * set and the wait for the sequencer to say on.  The time the power came
 * on is kept for the wait before the light.  Returns 0, or ETIMEDOUT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pps.c (pps_init_registers(),
 * wait_panel_power_cycle(), intel_pps_on_unlocked(), wait_panel_on()).
 */
static int
xe_native_on_pps(
	struct xe_native *native)
{
	uint32_t base;
	uint32_t last;
	uint32_t on_delays;
	uint32_t off_delays;
	uint32_t units;
	unsigned index;
	unsigned cycle_ms;
	unsigned gated;
	int error;

	/* The sequencer that runs the panel and the words the takeover read of it. */
	index = native->firmware.pps_index;
	base = xe_native_pps_at(native);
	cycle_ms = xe_native_pps_cycle_ms(native->firmware.pps[index][1]);

	/* The power up and light on delays. */
	on_delays = xe_native_pps_units((native->firmware.pps[index][2] & XE_NATIVE_PPS_UP_MASK) >> XE_NATIVE_PPS_UP_SHIFT, XE_NATIVE_PPS_T1_T3_MS) << XE_NATIVE_PPS_UP_SHIFT;
	on_delays |= xe_native_pps_units(native->firmware.pps[index][2] & XE_NATIVE_PPS_DELAY_MASK, XE_NATIVE_PPS_T8_MS);
	drv_xe_de_write(&native->de, base + XE_NATIVE_PPS_ON_DELAYS, on_delays);

	/* The power down and light off delays. */
	off_delays = xe_native_pps_units((native->firmware.pps[index][3] & XE_NATIVE_PPS_UP_MASK) >> XE_NATIVE_PPS_UP_SHIFT, XE_NATIVE_PPS_T10_MS) << XE_NATIVE_PPS_UP_SHIFT;
	off_delays |= xe_native_pps_units(native->firmware.pps[index][3] & XE_NATIVE_PPS_DELAY_MASK, XE_NATIVE_PPS_T9_MS);
	drv_xe_de_write(&native->de, base + XE_NATIVE_PPS_OFF_DELAYS, off_delays);

	/* The power cycle delay, the delay plus one in 100 millisecond steps. */
	units = (cycle_ms * XE_NATIVE_PPS_UNITS_PER_MS + XE_NATIVE_PPS_UNITS_CYCLE - 1U) / XE_NATIVE_PPS_UNITS_CYCLE + 1U;
	(void)drv_xe_de_rmw(&native->de, base + XE_NATIVE_PPS_CONTROL, XE_NATIVE_PPS_CYCLE_MASK, units << XE_NATIVE_PPS_CYCLE_SHIFT);

	/* The power may come on only a power cycle after it went off. */
	xe_native_wait_since(native->pps_off_tick, cycle_ms);

	/* The sequencer's cycle delay is over when it reports no power, no sequence and the off state. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, base, XE_NATIVE_PPS_STATUS_ON | XE_NATIVE_PPS_STATUS_SEQUENCE | XE_NATIVE_PPS_STATUS_CYCLE | XE_NATIVE_PPS_STATUS_STATE, 0U, XE_NATIVE_PPS_STATUS_WAIT_US, &last);
	if (error != 0) {
		kern_logf("xe: display: the panel's power cycle did not end (status 0x%08x)\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/*
	 * The DPLS unit's clock gating is held off around the power sequence
	 * on a display that needs it.
	 *
	 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/
	 * intel_pps.c lines 988 to 1007.
	 */
	gated = (drv_xe_de_traits(&native->de) & XE_DISPLAY_DPLS_GATE) != 0U;
	if (gated)
		(void)drv_xe_de_rmw(&native->de, XE_DE_SOUTH_CLOCK_GATE, 0U, XE_DE_SOUTH_DPLS_GATE);

	/* The power and the reset. */
	(void)drv_xe_de_rmw(&native->de, base + XE_NATIVE_PPS_CONTROL, 0U, XE_NATIVE_PPS_POWER_ON | XE_NATIVE_PPS_RESET);

	/* The panel's power is on when the sequencer reports power, no sequence and the on state. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, base, XE_NATIVE_PPS_STATUS_ON | XE_NATIVE_PPS_STATUS_SEQUENCE | XE_NATIVE_PPS_STATUS_STATE, XE_NATIVE_PPS_STATUS_ON | XE_NATIVE_PPS_STATE_ON_IDLE, XE_NATIVE_PPS_STATUS_WAIT_US, &last);

	/* The gating is let go whether the wait succeeded or not. */
	if (gated)
		(void)drv_xe_de_rmw(&native->de, XE_DE_SOUTH_CLOCK_GATE, XE_DE_SOUTH_DPLS_GATE, 0U);
	if (error != 0) {
		kern_logf("xe: display: the panel's power did not come on (status 0x%08x)\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/* The wait before the light counts from now. */
	native->pps_on_tick = clock_ticks();

	/* Succeeded: the panel's power is on. */
	return 0;
}

/*
 * Reports the link's port clock in kHz that the sink's rate select
 * (the takeover's DPCD 0x115) names in its rate table (0x010 to 0x01F,
 * little-endian words in units of 200 kHz of the link rate, the clock a
 * tenth of it), or 0 when the DPCD was not read or names no rate.
 */
static uint32_t
xe_native_sink_clock(
	const struct xe_native *native)
{
	uint32_t rate;
	unsigned index;

	/* Without the sink's DPCD no rate is known. */
	if (native->firmware.dpcd_read == 0U)
		return 0U;

	/* A select the table does not have names no rate. */
	index = native->firmware.dpcd_rate_select;
	if (index >= XE_NATIVE_DPCD_RATE_COUNT)
		return 0U;

	/* The table's word. */
	rate = (uint32_t)native->firmware.dpcd_rates[2U * index];
	rate |= (uint32_t)native->firmware.dpcd_rates[2U * index + 1U] << 8;

	/* Succeeded: the port clock (0 for an empty entry). */
	return rate * XE_NATIVE_DPCD_RATE_KHZ;
}

/*
 * Turns port A's C10 PLL on: the registers the takeover read (with the
 * spread spectrum the port clock control had) at the rate the sink's rate
 * select names, or the table's PLL for the highest rate without spread
 * spectrum when they could not be read.  Returns 0, or the PLL's error.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_cx0pll_enable(),
 * intel_program_port_clock_ctl(), intel_c10pll_update_pll()).
 */
static int
xe_native_on_pll(
	struct xe_native *native,
	struct xe_native_link *link)
{
	uint32_t clock_khz;
	unsigned reversal;
	int error;

	/* The PHY, with the lanes the takeover found. */
	reversal = 0U;
	if ((native->firmware.port_buf[0] & XE_NATIVE_PORT_REVERSAL) != 0U)
		reversal = 1U;
	error = drv_xe_cx0_init(&link->phy, &native->de, XE_PORT_A, XE_CX0_BOTH_LANES, reversal);
	if (error != 0) {
		kern_logf("xe: display: the PHY is not available for the power on (%d)\n", error);
		return error;
	}

	/* The PLL's settings: the firmware's when they were read and the rate they run at is known. */
	clock_khz = xe_native_sink_clock(native);
	if (native->firmware.c10_read != 0U && clock_khz != 0U) {
		kern_memset(&link->pll, 0, sizeof(link->pll));
		link->pll.c10 = 1U;
		link->pll.signal = XE_CX0_DP;
		link->pll.clock_khz = clock_khz;
		link->pll.c10_pll = native->firmware.c10;
		link->pll.c10_pll.clock_khz = clock_khz;
		if ((native->firmware.port_clock & XE_NATIVE_PORT_SSC_PLLB) != 0U)
			link->pll.ssc = 1U;
	} else {
		kern_logf("xe: display: the firmware's PLL is not used (read %u, rate %u kHz): the table's for %u kHz without spread spectrum\n",
		    native->firmware.c10_read,
		    (unsigned)clock_khz,
		    (unsigned)XE_NATIVE_FALLBACK_CLOCK_KHZ);
		error = drv_xe_cx0_pll_find(1U, XE_CX0_DP, XE_NATIVE_FALLBACK_CLOCK_KHZ, &link->pll);
		if (error != 0)
			return error;
		link->pll.ssc = 0U;
	}

	/* The PLL on, on the four lanes of the panel's link. */
	error = drv_xe_cx0_enable(&link->phy, &link->pll, XE_NATIVE_LINK_LANES);
	if (error != 0)
		return error;

	/* Succeeded: the port clock runs. */
	return 0;
}

/*
 * Takes back what a failed power on made: the panel's power, the PLL when
 * its enable was tried, the pipe's DMC, the AUX channel and the pipe A
 * well.
 */
static void
xe_native_on_undo(
	struct xe_native *native,
	int pll_tried)
{
	/* The panel's power first, as in the power off. */
	(void)xe_native_off_pps(native);

	/* The PLL, when the enable was tried. */
	if (pll_tried != 0)
		xe_native_off_pll(native);

	/* The pipe's own power. */
	xe_native_off_well(native);
}

/*
 * ==== The panel's cold light, second half (static steps) ====
 */

/* Reads or writes the sink's DPCD over the panel's AUX channel (the link's dpcd). */
static int
xe_native_link_dpcd(
	void *context,
	int write,
	uint32_t address,
	uint8_t *data,
	unsigned count)
{
	struct xe_native_link *link;

	link = context;

	/* Succeeded or not, the transfer's answer. */
	return drv_xe_aux_dpcd(&link->native->aux, write, address, data, count);
}

/* Sets the pattern transcoder A sends (the link's pattern). */
static int
xe_native_link_pattern(
	void *context,
	unsigned pattern)
{
	struct xe_native_link *link;

	link = context;

	/* The pattern, with the sink's framing. */
	drv_xe_pipe_transcoder_dp_pattern(&link->native->de, 0U, pattern, link->enhanced);

	/* Succeeded: the port sends it. */
	return 0;
}

/* Sets each lane's swing and pre-emphasis on port A's PHY (the link's levels). */
static int
xe_native_link_levels(
	void *context,
	const uint8_t *lane_set,
	unsigned lanes)
{
	struct xe_native_link *link;

	link = context;

	/* Succeeded or not, the PHY's answer. */
	return drv_xe_cx0_levels(&link->phy, &link->pll, lane_set, lanes);
}

/* Waits at least a number of microseconds, in whole scheduler ticks (the link's delay_us). */
static void
xe_native_link_delay(
	void *context,
	unsigned microseconds)
{
	uint64_t ticks;

	UNUSED_PARAMETER(context);

	/* At least one tick. */
	ticks = kern_ms_to_ticks((microseconds + XE_NATIVE_US_PER_MS - 1U) / XE_NATIVE_US_PER_MS);
	if (ticks == 0U)
		ticks = 1U;
	sched_sleep(clock_ticks() + ticks);
}

/*
 * Waits for the sink to answer the AUX channel: reads its first DPCD byte
 * every millisecond for as long as the channel times out, up to
 * XE_NATIVE_SINK_WAKE_MS (the panel's power on delay, T3 of eDP, is at
 * most 200 ms; the controller answers the AUX only after it).  Any other
 * answer, the sink's own or a failure that is not a time out, ends the
 * wait: the transfers after it report what they find.  A sink that stays
 * silent is logged and the light goes on.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/display/drm_dp_helper.c (drm_dp_dpcd_access(): the
 * transfer tried again for as long as the sink times out).
 */
static void
xe_native_sink_wake(
	struct xe_native_link *link)
{
	uint64_t deadline;
	uint64_t now;
	uint8_t byte;
	int error;

	deadline = clock_ticks() + kern_ms_to_ticks(XE_NATIVE_SINK_WAKE_MS);
	for (;;) {
		/* Any answer but a time out ends the wait. */
		error = xe_native_link_dpcd(link, 0, XE_NATIVE_DPCD_CAPS, &byte, 1U);
		if (error != ETIMEDOUT)
			return;

		/* The time ran out. */
		now = clock_ticks();
		if (now >= deadline) {
			kern_logf("xe: display: the sink did not answer the AUX channel in %u ms\n", XE_NATIVE_SINK_WAKE_MS);
			return;
		}

		/* Sleeps a millisecond before reading again. */
		sched_sleep(now + kern_ms_to_ticks(XE_NATIVE_POLL_MS));
	}
}

/*
 * Wakes the sink and tells it what the firmware had told it: the source's
 * OUI first (the time it was written at is kept for the wait before the
 * light, which is not made here), then its power state D0, then its ALPM
 * setting.  A transfer that fails is logged and the light goes on: the
 * training finds a sink that does not answer.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_set_power(): the
 * source OUI before the sink's D0, intel_dp_init_source_oui()).
 */
static void
xe_native_on_sink(
	struct xe_native *native,
	struct xe_native_link *link)
{
	uint8_t alpm;
	unsigned written;
	int error;

	/* The panel's controller answers the AUX channel some time after its power came on. */
	xe_native_sink_wake(link);

	/* The OUI, written unless the sink holds it; the time of a write starts the wait before the light. */
	written = 0U;
	error = drv_xe_dp_source_oui(&xe_native_link_ops, link, &written);
	if (written != 0U) {
		native->oui_written = 1U;
		native->oui_tick = clock_ticks();
	}
	if (error != 0)
		kern_logf("xe: display: the sink's source OUI could not be written (%d)\n", error);

	/* The sink's power state D0, tried three times. */
	error = drv_xe_dp_sink_power(&xe_native_link_ops, link, 1);
	if (error != 0)
		kern_logf("xe: display: the sink did not take D0 (%d)\n", error);

	/* A sink the takeover did not read has no setting to give back. */
	if (native->firmware.dpcd_read == 0U)
		return;

	/* The ALPM setting the sink had. */
	alpm = native->firmware.dpcd_alpm;
	error = xe_native_link_dpcd(link, 1, XE_NATIVE_DPCD_ALPM, &alpm, 1U);
	if (error != 0)
		kern_logf("xe: display: the sink's ALPM setting could not be written (%d)\n", error);

	/* Display 14's ALPM serves the panel self refresh, which is not used. */
	if ((drv_xe_de_traits(&native->de) & XE_DISPLAY_NO_ALPM) != 0U)
		return;

	/* The transcoder's own ALPM control, only when the firmware had it enabled. */
	if ((native->firmware.alpm & XE_NATIVE_ALPM_ENABLE) != 0U)
		drv_xe_de_write(&native->de, XE_NATIVE_ALPM, native->firmware.alpm);
}

/*
 * Reports the word of port A's PHY buffer control for a link of a number
 * of lanes: the width field of the lanes (one 0, two 1, three 4, four 3)
 * and the lane reversal the firmware had.  The data width is the field's
 * 0, 10 bits.  The word is made as drv_xe_pipe_buffer_on() makes it, not
 * copied from the firmware's, whose width the firmware may have set for
 * another lane count.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (mtl_port_buf_ctl_program());
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_cx0_phy_regs.h lines 114 to 115 (XELPDP_PORT_WIDTH()).
 */
static uint32_t
xe_native_port_buffer(
	const struct xe_native *native,
	unsigned lanes)
{
	uint32_t width;
	uint32_t word;

	/* The lanes: one 0, two 1, three 4, four 3. */
	width = lanes - 1U;
	if (lanes == 3U)
		width = XE_NATIVE_PORT_WIDTH_THREE;
	word = width << XE_NATIVE_PORT_WIDTH_SHIFT;

	/* The reversal as the takeover read it from the buffer control. */
	if ((native->firmware.port_buf[0] & XE_NATIVE_PORT_REVERSAL) != 0U)
		word |= XE_NATIVE_PORT_REVERSAL;

	/* Succeeded: the word. */
	return word;
}

/*
 * Trains the panel's link at the rate and lanes the firmware used: the
 * transport on pattern 1, the lowest swing, the DDI buffer, then the
 * sink's link set (the rate by its table index, as the sink's own table
 * says), clock recovery and channel equalization, and the sink's training
 * ended.  Returns 0, EIO when the sink's DPCD was not read, names no such
 * rate or the training failed, or the error of a step.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_link_training.c
 * (intel_dp_start_link_train(), intel_dp_link_training_set_bw(): the
 * lanes, then the rate select of an eDP sink) and intel_ddi.c
 * (mtl_ddi_prepare_link_retrain(), intel_ddi_buf_enable()).
 */
static int
xe_native_on_link(
	struct xe_native *native,
	struct xe_native_link *link)
{
	struct xe_dp_sink sink;
	struct xe_dp_link plan;
	uint8_t lane_set[XE_DP_LANES_MAX];
	uint32_t clock_khz;
	unsigned index;
	int error;

	/* Without the sink's DPCD no rate or lane is known. */
	if (native->firmware.dpcd_read == 0U) {
		kern_logf("xe: display: the sink's DPCD was not read at the start; the link cannot be trained\n");
		return EIO;
	}

	/* The sink as the takeover read it. */
	error = drv_xe_dp_sink_parse_edp(native->firmware.dpcd_caps, native->firmware.dpcd_rates, &sink);
	if (error != 0) {
		kern_logf("xe: display: the sink's capabilities do not make sense (%d)\n", error);
		return error;
	}

	/* The framing the firmware set, which the training writes again. */
	sink.enhanced_framing = 0U;
	if ((native->firmware.dpcd_lanes & XE_NATIVE_DPCD_ENHANCED) != 0U)
		sink.enhanced_framing = 1U;
	link->enhanced = sink.enhanced_framing;

	/* The rate: the table's entry the firmware's rate select names, the one the PLL runs at. */
	index = native->firmware.dpcd_rate_select;
	clock_khz = xe_native_sink_clock(native);
	if (index >= sink.edp_rate_count || clock_khz == 0U || sink.edp_rates_khz[index] != clock_khz) {
		kern_logf("xe: display: the rate select %u names no rate the sink's table gives (%u entries)\n", index, sink.edp_rate_count);
		return EIO;
	}

	/* The link: the firmware's lanes, the rate by its index in the table plus one. */
	kern_memset(&plan, 0, sizeof(plan));
	plan.rate_khz = clock_khz;
	plan.lanes = native->firmware.dpcd_lanes & XE_NATIVE_DPCD_LANE_MASK;
	plan.rate_select = index + 1U;
	if (plan.lanes == 0U || plan.lanes > XE_DP_LANES_MAX) {
		kern_logf("xe: display: the sink's lane setting 0x%02x names no lanes\n", (unsigned)native->firmware.dpcd_lanes);
		return EIO;
	}

	/* The transport on pattern 1 and the lowest swing, then the DDI buffer as the firmware had it. */
	drv_xe_pipe_transcoder_dp_pattern(&native->de, 0U, XE_DP_PATTERN_1, link->enhanced);
	kern_memset(lane_set, 0, sizeof(lane_set));
	error = drv_xe_cx0_levels(&link->phy, &link->pll, lane_set, plan.lanes);
	if (error != 0)
		return error;
	error = drv_xe_pipe_ddi_buffer_on(&native->de, XE_PORT_A, xe_native_port_buffer(native, plan.lanes), native->firmware.ddi_buf);
	if (error != 0)
		return error;

	/* The training. */
	error = drv_xe_dp_train(&xe_native_link_ops, link, &sink, &plan, lane_set);
	if (error != 0) {
		kern_logf("xe: display: the link did not train (%d)\n", error);
		return error;
	}

	/* The stream's pixels in place of the pattern, and the sink's training ended. */
	error = drv_xe_dp_train_end(&xe_native_link_ops, link);
	if (error != 0)
		kern_logf("xe: display: the sink's training could not be ended (%d)\n", error);

	/* Succeeded: the link carries the stream. */
	return 0;
}

/*
 * Writes the words of the transcoder the firmware had that its power off
 * lost: the stream's MSA, the pipe's source and misc words, the data and
 * link M/N, the timing, and the transcoder's configuration without its
 * enable.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (hsw_crtc_enable(),
 * intel_set_transcoder_timings(), hsw_set_transconf(), intel_cpu_transcoder_set_m1_n1()).
 */
static void
xe_native_on_timing(
	struct xe_native *native)
{
	/* The stream's MSA. */
	drv_xe_de_write(&native->de, XE_NATIVE_MSA, native->firmware.msa);

	/* The pipe's source and its misc words. */
	drv_xe_de_write(&native->de, XE_DE_PIPE_SOURCE, native->firmware.source);
	drv_xe_de_write(&native->de, XE_NATIVE_PIPE_MISC, native->firmware.pipe_misc);
	drv_xe_de_write(&native->de, XE_NATIVE_PIPE_MISC2, native->firmware.pipe_misc2);

	/* The data M/N, then the link M/N (the transcoder has no second pair). */
	drv_xe_de_write(&native->de, XE_NATIVE_DATA_M, native->firmware.m_n[0]);
	drv_xe_de_write(&native->de, XE_NATIVE_DATA_N, native->firmware.m_n[1]);
	drv_xe_de_write(&native->de, XE_NATIVE_LINK_M, native->firmware.m_n[2]);
	drv_xe_de_write(&native->de, XE_NATIVE_LINK_N, native->firmware.m_n[3]);

	/* The horizontal timing, then the vertical. */
	drv_xe_de_write(&native->de, XE_DE_HORIZONTAL_TOTAL, native->firmware.horizontal);
	drv_xe_de_write(&native->de, XE_NATIVE_HBLANK, native->firmware.hblank);
	drv_xe_de_write(&native->de, XE_DE_HORIZONTAL_SYNC, native->firmware.hsync);
	drv_xe_de_write(&native->de, XE_DE_VERTICAL_TOTAL, native->firmware.vertical);
	drv_xe_de_write(&native->de, XE_DE_VERTICAL_BLANK, native->firmware.vblank);
	drv_xe_de_write(&native->de, XE_DE_VERTICAL_SYNC, native->firmware.vsync);

	/* The context latency, the multiplier and the transcoder's chicken bits. */
	drv_xe_de_write(&native->de, XE_DE_CONTEXT_LATENCY, native->firmware.context_latency);
	drv_xe_de_write(&native->de, XE_NATIVE_MULT, native->firmware.mult);
	drv_xe_de_write(&native->de, XE_DE_CHICKEN_TRANS(0U), native->firmware.chicken_trans);

	/* The transcoder's chicken bits the display's enable sets, over the firmware's word. */
	drv_xe_pipe_transcoder_chicken(&native->de, 0U);

	/* The transcoder's configuration without its enable and its state. */
	drv_xe_de_write(&native->de, XE_DE_TRANSCODER_CONFIG, native->firmware.transconf & ~(XE_DE_TRANSCODER_ENABLE | XE_NATIVE_TRANS_RUNNING));
}

/*
 * Writes the scalers the firmware had on: the phases, the position and
 * the control, then the size, which arms them.  A scaler that was off is
 * left as the power loss left it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_program_scaler()).
 */
static void
xe_native_on_scalers(
	struct xe_native *native)
{
	unsigned index;

	/* Each scaler the firmware had on. */
	for (index = 0U; index < XE_NATIVE_SCALERS; index++) {
		if ((native->firmware.scaler_control[index] & XE_DE_SCALER_ENABLE) == 0U)
			continue;
		drv_xe_de_write(&native->de, XE_DE_SCALER_VPHASE + xe_native_scaler_at(native, index), native->firmware.scaler_vphase[index]);
		drv_xe_de_write(&native->de, XE_DE_SCALER_HPHASE + xe_native_scaler_at(native, index), native->firmware.scaler_hphase[index]);
		drv_xe_de_write(&native->de, XE_DE_SCALER_POSITION + xe_native_scaler_at(native, index), native->firmware.scaler_position[index]);
		drv_xe_de_write(&native->de, XE_DE_SCALER_CONTROL + xe_native_scaler_at(native, index), native->firmware.scaler_control[index]);
		drv_xe_de_write(&native->de, XE_DE_SCALER_SIZE + xe_native_scaler_at(native, index), native->firmware.scaler_size[index]);
	}
}

/*
 * Writes the pipe's color words as the firmware had them: the gamma and
 * the CSC modes and the bottom color.  The look-up table's entries and the
 * CSC's coefficients are not kept; a firmware that ran either on would
 * need them.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_color.c (intel_color_modeset()).
 */
static void
xe_native_on_color(
	struct xe_native *native)
{
	/* The gamma mode, the CSC mode and the bottom color. */
	drv_xe_de_write(&native->de, XE_NATIVE_GAMMA_MODE, native->firmware.gamma_mode);
	drv_xe_de_write(&native->de, XE_NATIVE_CSC_MODE, native->firmware.csc_mode);
	drv_xe_de_write(&native->de, XE_NATIVE_BOTTOM_COLOR, native->firmware.bottom);
}

/*
 * Writes the line time, the pipe's chicken bits, the first plane's and
 * the cursor's part of the display buffer, and their watermarks, as the
 * start left them: the buffer ranges first, then the first plane's nine
 * watermark words, then the cursor's.  A joined memory bus takes the
 * words as they are.  A split bus (read now: the bus stays split after a
 * second pipe's light) takes the ranges the split plans in the pipe's
 * half, and the first plane's words turned off where its smaller part
 * cannot hold them.  The answer the words for either layout give for the
 * part (drv_xe_native_tile4_scanout()) is worked out again.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (skl_write_plane_wm()) and skl_watermark.c (skl_crtc_allocate_ddb()).
 */
static void
xe_native_on_buffers(
	struct xe_native *native)
{
	struct xe_dbuf_split split;
	uint32_t words[XE_NATIVE_WM_WORDS];
	uint32_t plane_buffer;
	uint32_t cursor_buffer;
	uint32_t blocks;
	unsigned index;
	int fit;
	int error;

	/* The line time and the pipe's chicken bits. */
	drv_xe_de_write(&native->de, XE_NATIVE_LINETIME, native->firmware.linetime);
	drv_xe_de_write(&native->de, XE_NATIVE_PIPE_CHICKEN, native->firmware.pipe_chicken);

	/* A joined bus keeps the start's ranges and words. */
	plane_buffer = native->rest.plane_buf;
	cursor_buffer = native->rest.cursor_buf;
	blocks = 0U;
	fit = 0;

	/* A split bus gives the pipe half: the ranges the split plans, and the first plane's words fitted to its part. */
	if ((drv_xe_de_read(&native->de, XE_NATIVE_MBUS_CONTROL) & XE_NATIVE_MBUS_JOIN) == 0U) {
		kern_memset(&split, 0, sizeof(split));
		split.plane_before = native->rest.plane_buf;
		split.cursor_before = native->rest.cursor_buf;
		error = drv_xe_pipe_split_plan(&split, XE_NATIVE_HALF_BLOCKS);
		if (error == 0) {
			plane_buffer = split.plane_after;
			cursor_buffer = split.cursor_after;
			blocks = ((plane_buffer & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT) + 1U - (plane_buffer & XE_DE_BUFFER_START_MASK);
			fit = 1;
		} else {
			kern_logf("xe: display: the planes do not fit half the display buffer (plane 0x%08x, cursor 0x%08x); the joined bus's ranges are written\n",
			    (unsigned)native->rest.plane_buf,
			    (unsigned)native->rest.cursor_buf);
		}
	}

	/* The ranges first: a watermark is meaningful for its range. */
	drv_xe_de_write(&native->de, XE_DE_PLANE_BUFFER + native->plane_offset, plane_buffer);
	drv_xe_de_write(&native->de, XE_DE_CURSOR_BUFFER + native->plane_offset, cursor_buffer);

	/* The joined bus's part, as the start left it (none when its end is before its start). */
	if (fit == 0 && ((plane_buffer & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT) >= (plane_buffer & XE_DE_BUFFER_START_MASK))
		blocks = ((plane_buffer & XE_DE_BUFFER_END_MASK) >> XE_DE_BUFFER_END_SHIFT) + 1U - (plane_buffer & XE_DE_BUFFER_START_MASK);

	/*
	 * The answer for the part, worked out again: the plane shows the
	 * firmware's framebuffer (linear rows) next on the start's words, and
	 * the replay of a lease writes the words for either layout.
	 */
	(void)xe_native_part_either(native, blocks, 0, words);

	/* The first plane's watermark words, each turned off when a split's smaller part cannot hold it. */
	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++) {
		if (fit != 0)
			drv_xe_de_write(&native->de, xe_native_wm_register(index) + native->plane_offset, drv_xe_wm_fit_word(native->rest.plane_wm[index], blocks));
		else
			drv_xe_de_write(&native->de, xe_native_wm_register(index) + native->plane_offset, native->rest.plane_wm[index]);
	}

	/* The cursor's watermark words. */
	for (index = 0U; index < XE_NATIVE_WM_WORDS; index++)
		drv_xe_de_write(&native->de, xe_native_cursor_wm_register(index) + native->plane_offset, native->rest.cursor_wm[index]);
}

/*
 * Writes the variable refresh timing generator's timing: the minimum,
 * the maximum and the flip line as the firmware had them, the control
 * with the flip line and the guardband (the enable, which Linux's
 * generator of a display after 13 does not keep in its control word's
 * other bits, stays off: the legacy timing generator makes the frames),
 * the vertical sync and the EMP's transmission line.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c
 * (intel_vrr_set_transcoder_timings(), trans_vrr_ctl()).
 */
static void
xe_native_on_vrr(
	struct xe_native *native)
{
	/* The minimum, the maximum and the flip line. */
	drv_xe_de_write(&native->de, XE_DE_VRR_VMIN, native->firmware.vrr_vmin);
	drv_xe_de_write(&native->de, XE_DE_VRR_VMAX, native->firmware.vrr_vmax);
	drv_xe_de_write(&native->de, XE_DE_VRR_FLIPLINE, native->firmware.vrr_flipline);

	/* The control: the flip line and the guardband, no enable and no other bit of the firmware's word. */
	drv_xe_de_write(&native->de, XE_DE_VRR_CONTROL, XE_DE_VRR_FLIP_LINE_ENABLE | (native->firmware.vrr_control & XE_NATIVE_VRR_GUARDBAND_MASK));

	/* The vertical sync. */
	drv_xe_de_write(&native->de, XE_NATIVE_VRR_VSYNC, native->firmware.vrr_vsync);

	/*
	 * The EMP's transmission line, on a display that has the line.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
	 * intel_vrr.c line 671.
	 */
	if ((drv_xe_de_traits(&native->de) & XE_DISPLAY_NO_EMP_SDP) == 0U)
		drv_xe_de_write(&native->de, XE_NATIVE_EMP_SDP, native->firmware.emp_sdp);
}

/*
 * Turns the transcoder on: its configuration as the firmware had it with
 * its enable, and the wait for its state to say it runs.  Returns 0, or
 * ETIMEDOUT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_enable_transcoder()).
 */
static int
xe_native_on_transcoder(
	struct xe_native *native)
{
	uint32_t last;
	int error;

	/* The configuration with its enable. */
	drv_xe_de_write(&native->de, XE_DE_TRANSCODER_CONFIG, (native->firmware.transconf & ~XE_NATIVE_TRANS_RUNNING) | XE_DE_TRANSCODER_ENABLE);

	/* The transcoder runs when its state is set. */
	last = 0U;
	error = drv_xe_de_wait(&native->de, XE_DE_TRANSCODER_CONFIG, XE_NATIVE_TRANS_RUNNING, XE_NATIVE_TRANS_RUNNING, XE_NATIVE_TRANS_START_US, &last);
	if (error != 0) {
		kern_logf("xe: display: the transcoder did not run (0x%08x)\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the transcoder runs. */
	return 0;
}

/*
 * Lets the pipe's universal planes use the display page table, on a
 * display whose planes have it turned off by default: the chicken
 * register of each plane but the cursor has its bit that turns the table
 * off cleared.  The registers fall back to their defaults when the pipe's
 * power goes, so this is written after the takeover and after every
 * power on, before a plane is given a surface through the table.  A
 * display whose planes use the table already is left alone.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_dpt.c lines 12 to 27 (intel_dpt_configure()) and intel_fb.c
 * lines 898 to 904.
 */
static void
xe_native_dpt_on(
	struct xe_native *native)
{
	unsigned plane;

	/* A display whose planes have the table on already has nothing to clear. */
	if ((drv_xe_de_traits(&native->de) & XE_DISPLAY_DPT_CHICKEN) == 0U)
		return;

	/* Each universal plane of the pipe: the cursor has no table. */
	for (plane = 1U; plane <= XE_NATIVE_UNIVERSAL_PLANES; plane++)
		(void)drv_xe_de_rmw(&native->de, XE_DE_PLANE_CHICKEN + XE_DE_PLANE_AT(native->firmware.pipe, plane), XE_DE_PLANE_CHICKEN_NO_DPT, 0U);
}

/*
 * Turns the first plane on over the firmware's framebuffer: its position,
 * size, offset and color control, then the layout and the surface that
 * the end of a lease writes, and a wait for the surface to be scanned
 * out.  A surface that does not latch is logged: the pipe runs and the
 * next frame shows it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_noarm(), icl_plane_update_arm()).
 */
static void
xe_native_on_plane(
	struct xe_native *native)
{
	int error;

	/* The planes use the display page table again after the pipe's power loss. */
	xe_native_dpt_on(native);

	/* The plane's place, size, offset and color control. */
	drv_xe_de_write(&native->de, XE_DE_PLANE_POSITION + native->plane_offset, native->firmware.position);
	drv_xe_de_write(&native->de, XE_DE_PLANE_SIZE + native->plane_offset, native->firmware.size);
	drv_xe_de_write(&native->de, XE_DE_PLANE_OFFSET + native->plane_offset, native->firmware.offset);
	drv_xe_de_write(&native->de, XE_DE_PLANE_COLOR + native->plane_offset, native->firmware.plane_color);

	/* The firmware's layout and surface, the surface last. */
	xe_native_restore_plane(native);

	/* The surface is scanned out at the next frame. */
	error = xe_native_wait_latch(native, XE_NATIVE_LATCH_MS);
	if (error != 0)
		kern_logf("xe: display: the first plane's surface did not latch (%d)\n", error);
}

/*
 * Makes the native display's state the firmware's, as after the firmware's
 * timing was put back: its refresh, the pipe unswitched, no underrun watch
 * pending, the generator off when the firmware ran it at one fixed refresh
 * (the legacy timing generator makes the frames), and the panel lit.
 */
static void
xe_native_on_state(
	struct xe_native *native)
{
	/* The firmware's refresh and the windows' vertical total, when the panel has a list of refreshes (without one nothing could have changed them). */
	if (native->refreshes.count != 0U)
		xe_native_refresh_firmware(native);

	/* The pipe shows the firmware's source. */
	native->panel_mode = 0U;

	/* The generator stays off only when the firmware ran it at one fixed refresh: the end of the lease starts it again. */
	native->vrr_off = 0U;
	if (native->vrr_fixed != 0)
		native->vrr_off = 1U;

	/* No watch for an underrun is pending: it begins with the next operation. */
	native->underrun_pending = 0U;

	/* The pipe, the port and the panel's power are on. */
	native->lit = 1U;
}

/*
 * Takes back what a failed power on made after the link's buffer: the
 * transcoder when it was enabled, the DDI function, the buffer and the
 * transport, the clock select, and then what the first half made.
 */
static void
xe_native_on_undo_link(
	struct xe_native *native,
	unsigned running)
{
	/* The transcoder first, when its enable was written. */
	if (running != 0U)
		(void)xe_native_off_transcoder(native);

	/* The DDI function, then the buffer and the transport and the clock select, as in the power off. */
	xe_native_off_ddi_function(native);
	drv_xe_pipe_transcoder_buffer_off(&native->de, 0U, XE_PORT_A);
	drv_xe_pipe_transcoder_clock(&native->de, 0U, XE_PORT_A, 0);

	/* The panel's power, the PLL, the pipe's DMC, the channel and the well. */
	xe_native_on_undo(native, 1);
}
