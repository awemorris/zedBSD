/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The native display of an xe node (native.c): the firmware's panel
 * taken over and its plane flipped by the driver.
 *
 * The boot framebuffer display (bootfb.c) owns the node's display
 * operations.  When the display version is driven natively and what the
 * firmware left can be taken over, it hands its presentations, waits and
 * refresh boundaries to this file, which flips the firmware's plane to
 * frames of its own: no copy into the firmware's framebuffer, no tearing,
 * and real refresh boundaries.  When a flip fails the presentations go
 * back to the copies for the rest of the boot.
 *
 * The panel may also run at other refreshes its EDID names at the
 * firmware's pixel clock, line and active height: those differ from the
 * firmware's timing only in the transcoder's vertical total, blank and
 * sync, which a lease's presentation changes between frames, without
 * touching the link, the clocks or the watermarks.  A firmware that runs
 * the panel on the variable refresh timing generator at one fixed refresh
 * has that generator stopped before the first change, for the rest of
 * the lease.  The list is made once at the start
 * (drv_xe_native_refresh_init()); a change that does not take puts the
 * firmware's timing back and leaves its refresh the only one listed until
 * the next boot.  Without a lease the panel always runs the firmware's
 * timing on the firmware's timing generator.
 *
 * The overlay (overlay.h) may move the desktop to another universal plane
 * of the pipe (plane 2 while a picture is shown under it) through a plane
 * update; presentations then flip that plane, and the end of a lease and a
 * failure put the desktop back on the first plane.  The cursor plane has a
 * lock of its own (drv_xe_native_cursor_lock()), so the cursor operations
 * run beside presentations without waiting for their flips.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_NATIVE_H
#define DRIVERS_GPU_XE_DISPLAY_NATIVE_H

#include <stdbool.h>
#include <stdint.h>

#include "../xe.h"
#include "cursor.h"
#include "cx0.h"
#include "planes.h"

struct gpu_display_cursor_image;
struct gpu_display_present;
struct gpu_edid;
struct xe_bootfb_layout;
struct xe_de;
struct xe_device;
struct xe_frame_layout;
struct xe_panel_sink;
struct xe_user_object;

/* What a firmware's plane must be for the driver to take it over (drv_xe_native_check()). */
#define XE_NATIVE_TAKEN			0
#define XE_NATIVE_NO_PIPE		1
#define XE_NATIVE_PIPE_OFF		2
#define XE_NATIVE_PLANE_OFF		3
#define XE_NATIVE_PLANE_FORMAT		4
#define XE_NATIVE_PLANE_TILED		5
#define XE_NATIVE_PLANE_ROTATED		6
#define XE_NATIVE_PLANE_ASYNC		7
#define XE_NATIVE_PLANE_OFFSET		8
#define XE_NATIVE_PLANE_SIZE		9
#define XE_NATIVE_FRAMEBUFFER		10
#define XE_NATIVE_SELF_REFRESH		11
#define XE_NATIVE_STRIDE		12

/*
 * What the firmware's pipe needs to show frames of the panel's own extent
 * (drv_xe_native_panel_plan()): nothing (its source is the panel's extent
 * already), or turning its pipe scalers off so a source of the panel's
 * extent reaches the panel unscaled; otherwise why the pipe keeps the
 * firmware's source.  The last three are the native display's own: the
 * plane's part of the display buffer cannot hold the panel's watermarks,
 * the buffers of the panel's extent could not be made, or the timings
 * leave no window to switch in (drv_xe_native_evade_plan()).
 */
#define XE_PANEL_SAME			0
#define XE_PANEL_SWITCH			1
#define XE_PANEL_PLANE_SCALER		2
#define XE_PANEL_DOWNSCALE		3
#define XE_PANEL_NO_SCALER		4
#define XE_PANEL_TOO_LARGE		5
#define XE_PANEL_FILTER			6
#define XE_PANEL_COMPRESSED		7
#define XE_PANEL_NO_ROOM		8
#define XE_PANEL_NO_MEMORY		9
#define XE_PANEL_NO_WINDOW		10

/* The scalers of a pipe on display 20. */
#define XE_NATIVE_SCALERS		2U

/*
 * The largest panel extent a plane shows, in pixels.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_sdr_plane_max_width(), icl_hdr_plane_max_width() for a packed
 * format: 5120; icl_plane_max_height(): 4320).
 */
#define XE_NATIVE_PANEL_MAX_WIDTH	5120U
#define XE_NATIVE_PANEL_MAX_HEIGHT	4320U

/* The largest frame of the panel's extent, in bytes: the largest frame the display reports. */
#define XE_NATIVE_PANEL_MAX_BYTES	(64U * 1024U * 1024U)

/*
 * How long before the delayed vertical blank the panel's switch does not
 * start its writes, in microseconds, and how many times the scanline is
 * read for a line outside that window before the switch gives up.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_crtc.h (VBLANK_EVASION_TIME_US).
 */
#define XE_NATIVE_EVADE_US		100U
#define XE_NATIVE_EVADE_READS		100000U

/*
 * The first plane's watermark words in the order the panel's switch
 * writes them: the levels 0 to 5, the transition, the SAGV level and the
 * SAGV level's transition.
 */
#define XE_NATIVE_WM_TRANS		6U
#define XE_NATIVE_WM_SAGV		7U
#define XE_NATIVE_WM_SAGV_TRANS		8U
#define XE_NATIVE_WM_WORDS		9U

/*
 * The panel's refreshes: the most listed (the firmware's and three
 * others), and how long the frame counter is watched after a change to
 * measure the refresh it gives, in milliseconds (a change is taken when
 * the measure is within an eighth of the listed refresh).
 */
#define XE_NATIVE_REFRESHES		4U
#define XE_NATIVE_REFRESH_MEASURE_MS	200U

/*
 * How long a refresh change waits for the variable refresh timing
 * generator to stop, and the end of a lease for it to run again, in
 * microseconds.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_disable(): 1000 ms
 * for the live enable to clear).
 */
#define XE_NATIVE_VRR_WAIT_US		1000000U

/*
 * Why the panel's list holds no refresh but the firmware's
 * (drv_xe_native_refresh_list()): another is offered; the EDID could not
 * be read or names no timing; the firmware's timing is none of the
 * EDID's; the firmware runs variable refresh in a form other than the one
 * fixed refresh drv_xe_native_vrr_fixed() accepts; the sink cannot ignore
 * the stream's timing parameters (DPCD 0x007 bit 6 clear, or the DPCD not
 * read); the EDID has no range a sink takes any timing inside of (none,
 * not "range limits only", or not continuous frequency in EDID 1.4), or
 * the firmware's refresh is outside it; the EDID names no other timing at
 * the same clock, line and active height; there were such timings, but
 * none has a vertical blank that holds the watermarks' latencies and a
 * window to change in.  The last is not the function's: the boot command
 * line's xe.safe=1, a development switch that is temporary and goes
 * without notice, which leaves the list unmade.
 */
#define XE_REFRESH_OFFERED		0
#define XE_REFRESH_NO_EDID		1
#define XE_REFRESH_NO_MATCH		2
#define XE_REFRESH_VRR			3
#define XE_REFRESH_MSA			4
#define XE_REFRESH_NO_RANGE		5
#define XE_REFRESH_ONE			6
#define XE_REFRESH_VBLANK		7
#define XE_REFRESH_SAFE			8

/* How many frames scanned out where they lie stay bound for one plane. */
#define XE_DIRECT_SLOTS			4U

/*
 * One frame a plane scans out where it lies: the pages' owner the slot
 * holds, the frame's place in it and whether it is in Tile4, the GGTT
 * address the plane is given (the frame's own range, or a Tile4 frame's
 * display page table), the table, and when it was last flipped to.
 */
struct xe_direct_slot {
	struct xe_user_object *owner;
	uint64_t offset;
	uint32_t stride;
	int tile4;
	uint64_t ggtt_address;
	struct xe_object dpt;
	uint64_t used;
};

/*
 * The frames one plane scans out where they lie (the panel's, or pipe
 * B's for an external output), and the clock of their uses.  Kept by
 * the plane's owner and used under its lock.
 */
struct xe_direct {
	struct xe_device *device;
	struct xe_direct_slot slots[XE_DIRECT_SLOTS];
	uint64_t use_clock;
};

/*
 * The registers of the firmware's pipe and plane, as read before the
 * driver writes any: what drv_xe_native_check() decides on.  The
 * transcoder's timing words (its horizontal total and sync, its vertical
 * total, blank and sync, in the de-regs.h layouts) and its variable
 * refresh timing generator's control, minimum and maximum vertical
 * totals, flip line and push control (as their registers hold them) are
 * what the panel's refreshes are decided from and what the end of a lease
 * puts back.
 *
 * The fields from dbox on are what the panel's cold light writes back
 * after its power was off (its power well, panel power and PLL lose
 * them); each is the register's word as read, unless said otherwise.
 * Read with the probe's registers (no DC state held off): dbox (pipe A's
 * memory bus box control), clock_select (transcoder A's clock select),
 * dp_tp (its DisplayPort transport control), ddi2 (its second DDI
 * function word), msa (its main stream attribute word), m_n (data M and
 * N, link M and N), hblank, mult, chicken_trans, transconf, pipe_misc,
 * pipe_misc2, pipe_chicken, bottom (the pipe's bottom colour), gamma_mode,
 * csc_mode, linetime (the pipe's line time watermark), vrr_vsync,
 * emp_sdp (the adaptive sync SDP's transmission line) and plane_color
 * (the first plane's colour control).  Read once the display engine's
 * start holds the DC states off: pps (the two panel power sequencers'
 * status, control, on delays and off delays) and pps_index (the one
 * whose control has the panel's power on, else the one whose control
 * forces the VDD, else 0; the cold power off and light replace it with
 * the backlight's controller when that names another), pipedmc (the pipe DMC control's pipe A bits),
 * c10 and c10_read (the C10 PHY's PLL of port A, and nonzero when it
 * could be read), port_clock (port A's clock control, its spread
 * spectrum bit included), port_buf (port A's three PHY buffer controls,
 * the lane reversal and width in the first), ddi_buf and ddi_valfreq
 * (DDI A's buffer control and clock valid frequency), alpm (transcoder
 * A's ALPM control), and the sink's DPCD over the panel's AUX:
 * dpcd_caps (0x000 to 0x00F), dpcd_rates (0x010 to 0x01F), dpcd_lanes
 * (0x101), dpcd_spread (0x107), dpcd_coding (0x108), dpcd_rate_select
 * (0x115), dpcd_alpm (0x116), and dpcd_read nonzero when they were read
 * (0 with every DPCD field 0 when the AUX did not answer).
 */
struct xe_native_firmware {
	unsigned pipe;
	uint32_t transcoder;
	uint32_t ddi;
	uint32_t source;
	uint32_t control;
	uint32_t stride;
	uint32_t position;
	uint32_t size;
	uint32_t surface;
	uint32_t offset;
	uint32_t psr1;
	uint32_t psr2;
	uint32_t dp2;
	uint32_t horizontal;
	uint32_t hsync;
	uint32_t vertical;
	uint32_t vblank;
	uint32_t vsync;
	uint32_t vrr_control;
	uint32_t vrr_vmin;
	uint32_t vrr_vmax;
	uint32_t vrr_flipline;
	uint32_t vrr_push;
	uint32_t context_latency;
	uint32_t fbc_control;
	uint32_t scaler_control[XE_NATIVE_SCALERS];
	uint32_t scaler_position[XE_NATIVE_SCALERS];
	uint32_t scaler_size[XE_NATIVE_SCALERS];
	uint32_t scaler_vphase[XE_NATIVE_SCALERS];
	uint32_t scaler_hphase[XE_NATIVE_SCALERS];
	uint32_t dbox;
	uint32_t clock_select;
	uint32_t dp_tp;
	uint32_t ddi2;
	uint32_t msa;
	uint32_t m_n[4];
	uint32_t hblank;
	uint32_t mult;
	uint32_t chicken_trans;
	uint32_t transconf;
	uint32_t pipe_misc;
	uint32_t pipe_misc2;
	uint32_t pipe_chicken;
	uint32_t bottom;
	uint32_t gamma_mode;
	uint32_t csc_mode;
	uint32_t linetime;
	uint32_t vrr_vsync;
	uint32_t emp_sdp;
	uint32_t plane_color;
	uint32_t pps[2][4];
	unsigned pps_index;
	uint32_t pipedmc;
	struct xe_c10_pll c10;
	unsigned c10_read;
	uint32_t port_clock;
	uint32_t port_buf[3];
	uint32_t ddi_buf;
	uint32_t ddi_valfreq;
	uint32_t alpm;
	uint8_t dpcd_caps[16];
	uint8_t dpcd_rates[16];
	uint8_t dpcd_lanes;
	uint8_t dpcd_spread;
	uint8_t dpcd_coding;
	uint8_t dpcd_rate_select;
	uint8_t dpcd_alpm;
	unsigned dpcd_read;
};

/*
 * Pipe A's display buffer and watermarks as the native display's start
 * left them (read at the end of drv_xe_native_init(), after the cursor's
 * part was planned), which the panel's cold light writes back when the
 * memory bus is joined: the first plane's nine watermark words (levels 0
 * to 5, then the transition, SAGV and SAGV transition words) and its
 * buffer range, the cursor's nine words and its range.
 */
struct xe_native_rest {
	uint32_t plane_wm[XE_NATIVE_WM_WORDS];
	uint32_t plane_buf;
	uint32_t cursor_wm[XE_NATIVE_WM_WORDS];
	uint32_t cursor_buf;
};

/*
 * What drv_xe_native_panel_plan() decided: the decision (XE_PANEL_*),
 * the extent frames are shown at (the transcoder's active extent for
 * XE_PANEL_SWITCH, else the firmware's pipe source), the pipe source and
 * plane size words of that extent, and the scalers (bit 0 the first) the
 * switch turns off.
 */
struct xe_native_panel {
	int decision;
	uint32_t width;
	uint32_t height;
	uint32_t source;
	uint32_t plane_size;
	unsigned scalers;
};

/*
 * The scanlines the panel's switch does not start its writes on
 * (drv_xe_native_evade_plan()): min to max, inclusive, the lines just
 * before the delayed vertical blank, of a frame of vtotal lines.
 */
struct xe_native_evade {
	uint32_t vtotal;
	uint32_t min;
	uint32_t max;
};

/*
 * One refresh the panel can run at without touching the link or the
 * clocks: its refresh in millihertz (the EDID timing's), the transcoder's
 * vertical total, vertical blank and vertical sync words, the lines of
 * its vertical blank after the delayed vertical blank starts, and the
 * lines a timing change is not started on while it runs
 * (drv_xe_native_evade_plan() with no context latency: min to max are
 * the lines just before the undelayed vertical blank).
 *
 * A value: copied, never shared.
 */
struct xe_native_refresh {
	uint32_t refresh_millihz;
	uint32_t vertical;
	uint32_t vblank;
	uint32_t vsync;
	uint32_t vblank_lines;
	struct xe_native_evade timing_evade;
};

/*
 * The panel's refreshes: count (0 when the firmware's timing was not
 * found in the EDID: the measured refresh alone is offered), the index
 * of the firmware's, why no other is offered (XE_REFRESH_*), and the
 * refreshes, the default first (the EDID's preferred timing when listed,
 * else the firmware's), the rest by refresh, highest first.  Made once at
 * the start; read-only afterwards.
 */
struct xe_native_refreshes {
	unsigned count;
	unsigned firmware;
	int why;
	struct xe_native_refresh modes[XE_NATIVE_REFRESHES];
};

/*
 * What drv_xe_native_refresh_list() decides from: the firmware's
 * registers, the panel's EDID decode with its DisplayID timings (NULL
 * when it could not be read), whether the sink can ignore the stream's
 * timing parameters (DPCD 0x007 bit 6 read: nonzero), the pipe's
 * watermark inputs (latencies and SAGV block time; the function works on
 * its own copy, whose pixel_rate_khz and htotal it sets from the EDID
 * timing the firmware runs, so the caller's need not hold them), the
 * plane's width, the highest watermark level the plane's and the
 * cursor's words enable (0 to 5), whether either's SAGV word is enabled,
 * and whether a pipe scaler stays on while the refresh changes.
 *
 * The caller owns it and what it points to; the function only reads them.
 */
struct xe_native_refresh_input {
	const struct xe_native_firmware *firmware;
	const struct gpu_edid *edid;
	int msa_ignored;
	struct xe_wm_pipe wm;
	uint32_t plane_width;
	unsigned highest_level;
	int sagv_enabled;
	int scalers_on;
};

/*
 * ==== The device (bootfb.c and device.c call these) ====
 */

/*
 * Reports whether the device's display is to be driven natively: its
 * display version is one the driver flips the plane of, and xe.native=off
 * did not keep the copies.  Reads only the device's description and its
 * boot setting.
 */
int
drv_xe_native_wanted(
	const struct xe_device *device);

/*
 * Takes the firmware's display over when the display version is driven
 * natively: reads what the firmware left, starts the display engine's
 * power and its DMC, measures the refresh, and makes the two buffers.
 * Returns 0 with the native display ready, or the reason the copies stay.
 */
int
drv_xe_native_init(
	struct xe_device *device,
	const struct xe_bootfb_layout *layout);

/* Reports nonzero while the native display flips the presentations. */
int
drv_xe_native_ready(
	const struct xe_device *device);

/*
 * Reports whether the panel's first plane scans a Tile4 frame out where it
 * lies on watermarks made for it: true while the native display flips the
 * presentations (drv_xe_native_ready()) and the watermark words a lease
 * gives the first plane are those for either layout (drv_xe_planes_wm()
 * with XE_PLANES_EITHER: field by field the larger of linear rows' and
 * Tile4's, at the extent the lease shows frames at), and they fit the
 * first plane's part of the display buffer as the firmware left it, less
 * the cursor's part: level 0 is held, and the SAGV level is held while
 * the pipe has a SAGV block time.  Otherwise false.
 *
 * The answer is the one the latest computation of the words made, of five
 * kinds: the takeover's (drv_xe_native_init()), each lease start's, the
 * replay of a lease after a power off (the panel's switch again, or the
 * firmware's own source's words written again), the display buffer's split
 * for a second pipe (drv_xe_native_split_words()), and the writes that give
 * the plane its part again (the end of a lease putting the overlay's planes
 * back, the cold light's ranges: these two work the answer out alone, as
 * the firmware's framebuffer in linear rows follows them); each counts the
 * plane's part as it is then.  A lease gets the words only on the panel's switch
 * (the pipe's source and the plane's size are the panel's) or on the
 * firmware's own source (the same extent as the panel's, no scaler); the
 * firmware's source under a pipe scaler or a plane scaler keeps the
 * firmware's words, and the answer is false.  Words for either layout that
 * do not fit leave the first plane on words for linear rows alone (the
 * switch's own, or the firmware's), log one line, and make the answer
 * false until a computation fits.  While it is false a Tile4 frame is
 * copied by the CPU instead of scanned out where it lies.  The answer is
 * about the words a lease gives the plane: between leases the plane shows
 * the firmware's framebuffer on the words the last lease gave it (the
 * firmware's own before the first), which suit linear rows too, and the
 * answer still says what the next lease gives it.  The overlay's plans (overlay.h) give
 * the desktop's plane words for either layout of their own and do not
 * change the answer.
 *
 * Touches no register, takes no lock and does not sleep; any context.
 * It is a plain read of what those computations write under the display's
 * lease mutex (as drv_xe_native_ready() reads the
 * failure), so an answer may be one computation old.  While the device
 * sleeps (a system sleep, the runtime sleep in D3hot, its runtime PM
 * state SUSPENDED, or the panel's power off) the kept answer is read:
 * nothing is woken and no runtime PM reference is taken for it.  The
 * caller keeps the device, as for drv_xe_native_ready().  Without the
 * native display, or after its flips failed, false.
 */
bool
drv_xe_native_tile4_scanout(
	struct xe_device *device);

/*
 * Reports the display engine the native display took over (the external
 * outputs share it), or NULL without the native display.
 */
struct xe_de *
drv_xe_native_de(
	struct xe_device *device);

/*
 * Reports the extent the panel shows the lease holder's frames at: the
 * panel's own when the switch is planned (drv_xe_native_panel_plan()), else
 * the firmware's.  Without the native display, or after the flips failed,
 * both are 0 and the caller uses the firmware's framebuffer's extent.
 */
void
drv_xe_native_extent(
	const struct xe_device *device,
	uint32_t *width,
	uint32_t *height);

/*
 * Reports the refresh the panel runs at now, in millihertz: with a list of
 * refreshes (drv_xe_native_refresh_count() of 1 or more), the listed
 * refresh the panel was last changed to (the firmware's when none was);
 * without one, the refresh measured at the start.  The refresh measured at
 * the start stays what the watermarks' and the cursor's pixel rate is
 * made from.  The caller holds the display's lease mutex when a list may
 * change the answer.
 */
uint32_t
drv_xe_native_refresh_millihz(
	const struct xe_device *device);

/*
 * Makes the panel's list of refreshes, once, at the start of the native
 * display (after drv_xe_native_init() succeeded, before the panel's light
 * is taken and before any lease).
 *
 * With xe.safe=1 on the boot command line (a development switch,
 * temporary: it goes without notice) the list is not made and the sink is
 * not looked at (count 0, XE_REFRESH_SAFE, a log line): the way back when
 * a refresh kept from an earlier boot leaves the panel dark, since the
 * frame counter that measures a change runs whether the panel shows a
 * picture or not.  Otherwise the sink's EDID (sink NULL, or fewer than
 * 128 bytes of it: none) is decoded (its DisplayID timings included), the
 * pipe's watermark latencies and SAGV block time, and the plane's and the
 * cursor's enabled watermark words are read, and
 * drv_xe_native_refresh_list() decides; msa_ignored is the sink's DPCD
 * 0x007 bit 6 when the DPCD was read.  When the refresh
 * measured at the start differs from the firmware's listed one by more
 * than a quarter of it, the list is dropped (count 0): a coarse check
 * only, since that measure counts whole frames over about 100 ms (one
 * frame more or less is about 10 Hz).  The decision, the sink's bytes and
 * every listed refresh are logged.
 *
 * sink may be NULL (it could not be read or allocated); it is only read.
 * Without the native display, or after its flips failed, nothing is done.
 * May sleep (allocates).
 */
void
drv_xe_native_refresh_init(
	struct xe_device *device,
	const struct xe_panel_sink *sink);

/*
 * Reports how many refreshes the panel's display lists: the list's count,
 * 1 once a change failed (the firmware's alone), 0 without a list or
 * without the native display.  The caller holds the display's lease mutex.
 */
unsigned
drv_xe_native_refresh_count(
	const struct xe_device *device);

/*
 * Reports the refresh in millihertz at index of the list, in the order of
 * struct xe_native_refreshes (the default first); once a change failed,
 * index 0 is the firmware's refresh.  0 for an index at or past
 * drv_xe_native_refresh_count().  The caller holds the display's lease
 * mutex.
 */
uint32_t
drv_xe_native_refresh_at(
	const struct xe_device *device,
	unsigned index);

/*
 * Changes the panel to a listed refresh before a frame is shown.  When
 * the firmware runs the variable refresh timing generator at one fixed
 * refresh (drv_xe_native_vrr_fixed()) and it runs still, it is stopped
 * first, outside any window: its control without the enable, a wait of
 * up to XE_NATIVE_VRR_WAIT_US for the live enable to clear, then the push
 * control 0; it stays stopped, at any listed refresh, until the lease
 * ends.  Then the transcoder's vertical sync, vertical blank and vertical
 * total (the total last) are written in the active lines before the
 * undelayed vertical blank, two frames are waited for, and the refresh
 * is measured over XE_NATIVE_REFRESH_MEASURE_MS.
 *
 * refresh_millihz must be the same rate (gpu_display_timing_same_rate())
 * as a listed one.  The caller holds the display's lease mutex, in a
 * lease; may sleep for about XE_NATIVE_REFRESH_MEASURE_MS and a few
 * frames, and up to XE_NATIVE_VRR_WAIT_US more the first time.
 *
 * Returns 0 when the panel runs at it (already, or after the change), or:
 *   EINVAL  it is not listed, the list holds fewer than 2, or a change
 *           failed earlier in the boot (nothing written);
 *   ENODEV  without the native display, or after its flips failed;
 *   ESTALE  the change failed (the variable refresh timing generator did
 *           not stop, no window to write in, or the measure is off by
 *           more than an eighth): the firmware's timing is written back
 *           (and the control of a generator that did not stop), and the
 *           list holds the firmware's refresh alone until the next boot,
 *           so the caller moves the display's generation on.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_disable() of a
 * display before 30) and intel_display.c (intel_pre_plane_update(): the
 * variable refresh stopped before a change of the vertical timing).
 */
int
drv_xe_native_refresh_set(
	struct xe_device *device,
	uint32_t refresh_millihz);

/*
 * Holds and lets go the first plane of the panel's pipe: its watermarks,
 * its size and its surface are written by one holder at a time (the
 * panel's switch and its way back, and the display buffer's split for a
 * second pipe).  May sleep.  Without the native display both do nothing.
 */
void
drv_xe_native_plane_hold(
	struct xe_device *device);
void
drv_xe_native_plane_release(
	struct xe_device *device);

/*
 * Readies the panel's first plane for the display buffer's split for a
 * second pipe (drv_xe_pipe_dbuf_begin()), which halves its part when the
 * memory bus is joined.  For the part the split plans (from the plane's
 * and the cursor's ranges as the registers hold them now), the words for
 * either layout are worked out again, as drv_xe_native_tile4_scanout()
 * tells, on the panel's switch and on the firmware's own source.  They
 * are given to the split when they fit the part and the plane shows
 * frames at the extent they are made for (the panel's switch is on, or
 * the firmware's own source); then the answer stays true.  Otherwise the
 * split turns the plane's words off where the part cannot hold them for
 * linear rows, and a Tile4 frame the plane scans out where it lies is
 * first copied by the CPU into the buffer the plane does not show,
 * flipped to, and waited for (while the words still hold both layouts),
 * so no Tile4 frame is read on words for linear rows; the answer is false
 * when the words for either layout do not fit (one line in the log), and
 * the presentations copy Tile4 frames from then on.
 *
 * Returns nonzero with the words (XE_NATIVE_WM_WORDS of them, in the order
 * of drv_xe_pipe_dbuf_begin()'s), or 0 when the split is to fit the words
 * the plane has: no native display, flips or the display core failed, the
 * panel held or dark, the firmware's pipe is not pipe A, the bus is not
 * joined (the part does not move), or the planes do not fit the half (the
 * split refuses).  The caller holds the bootfb display's lease mutex
 * (no presentation, lease change or plane update runs meanwhile) and the
 * outputs' mutex, not the plane lock, which it takes after this for the
 * split.  May sleep (the copy's latch).
 */
int
drv_xe_native_split_words(
	struct xe_device *device,
	uint32_t *words);

/*
 * Starts a lease: both buffers are cleared, and when the switch is
 * planned the pipe goes to the panel's extent (scalers off) showing the
 * black front buffer.  A switch whose flip does not latch fails the
 * flips (the firmware's pipe and plane are put back).
 */
void
drv_xe_native_lease_start(
	struct xe_device *device);

/*
 * Shows a frame, laid out in its object as layout says (linear rows or
 * Tile4), by flipping the plane (the caller holds the display's lease
 * lock).  Returns 0 once the flip is armed (and, for a frame scanned out
 * where it lies, latched), or EIO when the flips failed and the caller
 * copies instead.
 */
int
drv_xe_native_present(
	struct xe_device *device,
	struct xe_user_object *frame,
	const struct gpu_display_present *request,
	const struct xe_frame_layout *layout);

/*
 * Waits until the newest flip has latched, for at most timeout_ns.
 * Returns 0 with the tick it was seen latched at, ETIMEDOUT, or EIO when
 * the flips failed.
 */
int
drv_xe_native_wait(
	struct xe_device *device,
	uint64_t timeout_ns,
	uint64_t *latched_tick);

/*
 * Ends a lease: the transcoder goes back to the firmware's vertical
 * timing first (when another refresh runs), and the firmware's variable
 * refresh timing generator runs again when a refresh change stopped it
 * (the push control, then the control, as the firmware left them, and a
 * wait of up to XE_NATIVE_VRR_WAIT_US for the live enable); then the pipe
 * goes back to the firmware's source and scalers and the plane to the
 * firmware's framebuffer, so its picture is on the screen again, and
 * every frame scanned out where it lay is given back.  A failed flip and
 * the stop put the firmware's timing and timing generator back the same
 * way.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_enable(): the push
 * control before the control).
 */
void
drv_xe_native_lease_end(
	struct xe_device *device);

/*
 * Reports nonzero when the panel's plane shows the firmware's framebuffer:
 * without the native display (the plane was never moved), or when the
 * plane's live surface, control and stride, the pipe's source and the
 * scalers' controls are the ones the firmware left, and, with a list of
 * refreshes, the transcoder's vertical total and the enable of its
 * variable refresh control are the firmware's.
 * The live registers are read, not the surface last armed, which a failed
 * flip back also sets to the firmware's.  The caller holds the display's
 * lease mutex.
 */
int
drv_xe_native_shows_firmware(
	struct xe_device *device);

/*
 * Reports the panel's refresh boundaries: the frame count, waiting for one
 * above cursor (nonzero) for at most timeout_ns.  Returns 0, ETIMEDOUT,
 * or EIO when the flips failed.
 */
int
drv_xe_native_refresh(
	struct xe_device *device,
	uint64_t cursor,
	uint64_t timeout_ns,
	uint64_t *sequence);

/* Reports nonzero while the native display offers its cursor plane (any context, no lock). */
int
drv_xe_native_cursor_ready(
	const struct xe_device *device);

/*
 * Takes and lets go the cursor lock: the mutex that serializes the cursor
 * plane (cursor.c) between the cursor operations, which run outside the
 * panel's lease mutex, and the native display's own uses of the cursor
 * (the end of a lease and a failure hide it).  The panel's lease mutex is
 * taken before it when both are held; nothing under it takes the lease
 * mutex, the overlay's lock or the plane lock, and nothing under it waits
 * for a latch.  The boot framebuffer display keeps under it the copy of the
 * panel's lease (holder, value, generation) a cursor operation checks.
 * Without the native display both do nothing.  May sleep.
 */
void
drv_xe_native_cursor_lock(
	struct xe_device *device);
void
drv_xe_native_cursor_unlock(
	struct xe_device *device);

/*
 * Sets the cursor's image from an object of the lease holder's session
 * (the core bounded the request's rows by it).  The caller holds the
 * cursor lock, not the lease mutex.  Returns 0, EOPNOTSUPP without the
 * cursor plane or after the flips failed, or EBUSY for a moment
 * (cursor.h).
 */
int
drv_xe_native_cursor_set(
	struct xe_device *device,
	const struct xe_user_object *object,
	const struct gpu_display_cursor_image *request);

/*
 * Shows the cursor at (x, y).  The caller holds the cursor lock.  Returns
 * 0, EOPNOTSUPP without the cursor plane or after the flips failed, or
 * EINVAL without an image.
 */
int
drv_xe_native_cursor_move(
	struct xe_device *device,
	int32_t x,
	int32_t y);

/*
 * Hides the cursor.  The caller holds the cursor lock.  Returns 0, or
 * EOPNOTSUPP without the cursor plane or after the flips failed.
 */
int
drv_xe_native_cursor_hide(
	struct xe_device *device);

/*
 * Finds or makes the binding of a shared frame a plane of the given
 * extent reads where it lies (linear, or Tile4 through a display page
 * table), keeping the one the plane shows (armed_surface).  Returns 0
 * with the surface's GGTT address, or the reason the frame is copied
 * instead, with a phrase for the log in *refusal.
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
	const char **refusal);

/* Frees every direct frame of a plane that reads none of them any more. */
void
drv_xe_direct_free(
	struct xe_direct *direct);

/* Gives the display back to the firmware's timing and framebuffer and frees everything; nothing may use it any more. */
void
drv_xe_native_fini(
	struct xe_device *device);

/*
 * ==== The overlay (overlay.c calls these; the lease mutex and the overlay's lock held) ====
 */

/*
 * Reports the panel's pipe as a plan of its planes needs it (planes.h):
 * the watermark inputs (latencies, SAGV block time, the pixel rate made
 * from the measured refresh, the line total), the extent frames are shown
 * at, the blocks of the display buffer the universal planes share (from
 * the first plane's start, as the firmware or the cursor's plan left it,
 * to the cursor's start), the scalers that are off (the panel's switch
 * turns the firmware's off), the CD clock (0 while not known), and
 * whether isochronous priority control is on.  Returns 0, or ENODEV
 * without the native display or after its flips failed (*pipe zeroed).
 */
int
drv_xe_native_planes_pipe(
	struct xe_device *device,
	struct xe_planes_pipe *pipe);

/*
 * ==== The CD clock (overlay.c and outputs.c call these) ====
 *
 * The native display keeps the CD clock's state (cdclk.h) from its start:
 * the clock the firmware left (the base, below which no change goes) and
 * whether changes are allowed.  The overlay raises the clock before it
 * writes planes that need more, and lets it settle back to the base once
 * no plane reads a shrunk picture; nothing else changes it.  A change is
 * made under the device's display gate (xe.h), so no AUX or GMBUS transfer
 * runs while the clock moves, and the pipe is watched for an underrun
 * after it.  The caller of the ceiling, the raise, the raised test and
 * the settle holds the display's lease mutex and the overlay's lock (the
 * stop calls them itself); the floor needs no lock.
 */

/*
 * Reports the highest CD clock (kHz) a plan may count on: the table's
 * highest while changes are allowed and no rise failed, else the clock
 * running now; 0 without the native display or when the clock could not
 * be read (the plan then checks nothing).
 */
uint32_t
drv_xe_native_cdclk_ceiling(
	struct xe_device *device);

/*
 * Raises the CD clock to the lowest clock of the table that is at least
 * both the base and need_khz (the planes' need at two pixels a clock).
 * Writes nothing and returns 0 when the clock could not be read (the
 * ceiling is 0: nothing is checked) or already runs at need_khz or above.
 * Returns 0; ENOSPC when the native display failed, no clock of the table
 * is that high, or changes are not allowed or rises were stopped; or the
 * change's error (cdclk.h: EINVAL, ETIMEDOUT), after which the clock is
 * what the registers say and is not raised again this boot.  Logs a change
 * and a failure.
 */
int
drv_xe_native_cdclk_raise(
	struct xe_device *device,
	uint32_t need_khz);

/*
 * Reports nonzero while the CD clock runs above the base and can be
 * lowered to it (changes allowed, the native display not failed).
 */
int
drv_xe_native_cdclk_raised(
	const struct xe_device *device);

/*
 * Lowers the CD clock to the base.  Call only when no plane reads a
 * picture that needs more (the overlay's planes are off, or hidden and
 * latched).  Does nothing when the clock is not raised, changes are not
 * allowed or the native display failed.  A failure is logged and leaves
 * the clock where the registers say (the cost is power only).
 */
void
drv_xe_native_cdclk_settle(
	struct xe_device *device);

/*
 * Reports the CD clock (kHz) the external outputs' modes are limited by,
 * decided once at the start: the base when changes are allowed (the clock
 * never runs below it), else the clock read then; 0 without the native
 * display.  Needs no lock.
 */
uint32_t
drv_xe_native_cdclk_floor(
	struct xe_device *device);

/*
 * The desktop's frame of a commit, made ready for the desktop's plane
 * without arming it: the surface's GGTT address, the stride in bytes, the
 * pixel format (GPU_PIXEL_BGRA8888 or _RGBA8888) and whether it is Tile4.
 */
struct xe_native_desktop {
	uint32_t surface;
	uint32_t stride;
	uint32_t format;
	int tile4;
};

/*
 * Makes a commit's primary frame ready, as a presentation would show it but
 * without arming the plane: waits for the flip or update before it to
 * latch, then binds a shared frame (blob nonzero) the plane reads where it
 * lies, or copies any other frame into the buffer the plane does not show
 * (and makes that buffer the next one).  Returns 0 with *desktop, or EIO
 * when the flips failed or the flip before did not latch (the flips then
 * fail for the boot, as for a presentation).
 */
int
drv_xe_native_desktop_surface(
	struct xe_device *device,
	struct xe_user_object *frame,
	const struct xe_frame_layout *layout,
	int blob,
	struct xe_native_desktop *desktop);

/* The most register writes one part of a plane update holds. */
#define XE_NATIVE_UPDATE_WRITES		64U

/* One register write of a plane update: the register's offset in the display engine and the value. */
struct xe_native_write {
	uint32_t offset;
	uint32_t value;
};

/*
 * A change of the pipe's planes the overlay made: the writes made before
 * the window, in order (the words that do not arm a plane and that no
 * frame before the change reads: a plane that is off now, the scaler's
 * phases), the writes made in one window before the vertical blank, in
 * order (each plane's words, its surface last, which arms it; a plane's
 * part of the display buffer is written so that no plane's new part
 * overlaps a part another plane still has), the plane the desktop is on
 * from now on (1 to 5; presentations flip it), and the plane and surface
 * whose live surface tells the update latched (the last surface written in
 * the window).
 *
 * Owned by the caller; read only.
 */
struct xe_native_plane_update {
	unsigned before_count;
	struct xe_native_write before[XE_NATIVE_UPDATE_WRITES];
	unsigned window_count;
	struct xe_native_write window[XE_NATIVE_UPDATE_WRITES];
	unsigned desktop_plane;
	unsigned latch_plane;
	uint32_t latch_surface;
};

/*
 * Writes a plane update: the flip or update before it latched first, the
 * writes before the window, then the window's writes inside the window
 * the panel's switch uses (drv_xe_native_evade_plan()), with the pipe
 * watched for a FIFO underrun over the next two frames (logged).  From
 * then on the armed surface is latch_surface on latch_plane (what
 * drv_xe_native_wait() and the next presentation wait for), and
 * presentations flip desktop_plane.  Does not wait for the update to
 * latch.
 *
 * Returns 0 once armed, or (nothing written in the window): EINVAL for a
 * count above XE_NATIVE_UPDATE_WRITES or a plane outside 1 to 5;
 * ETIMEDOUT when no window was found; EIO when the flips failed or the
 * flip before did not latch (the flips then fail for the boot).
 */
int
drv_xe_native_plane_update(
	struct xe_device *device,
	const struct xe_native_plane_update *update);

/*
 * ==== The sleep and the panel's power ====
 *
 * The panel's display is held -- its entries touch no register -- while
 * it sleeps (a system sleep) and while its power is off (the display
 * power request OFF or SUSPEND, or a cold light that failed).  Each
 * family of entries has a hold bit and its own lock, under which the bit
 * is set and cleared (so an entry that runs when the bit is set has
 * finished): the panel (presentations, waits, refresh changes, leases,
 * claims, commits, the console's surface; the lease mutex), the cursor
 * (the cursor lock), the refresh count (the count lock), the light (the
 * backlight's mutex) and the external outputs (the outputs' mutex).  A
 * sleep's bits are in the device's display_quiesced; a power off's are
 * the native display's own (its "dark" set).  The sleep's bits are set
 * before the state is turned off and cleared after it was put back.
 */

/* The families of the display's entries a sleep or a power off holds (bits of display_quiesced and of the panel's dark set). */
#define XE_HOLD_PANEL			0x01U
#define XE_HOLD_CURSOR			0x02U
#define XE_HOLD_COUNT			0x04U
#define XE_HOLD_LIGHT			0x08U
#define XE_HOLD_OUTPUTS			0x10U

/*
 * Reports nonzero while a family's entries are held: its bit is set in
 * the device's display_quiesced (a sleep) or in the native display's dark
 * set (a power off).  bit is one XE_HOLD_*; another value is 0.  The
 * caller holds the family's lock for an answer that stays true.  The
 * panel's power entries and the end of a lease look at the sleep's bit
 * alone (display_quiesced), not at this.  Without the native display only
 * display_quiesced is looked at.
 */
int
drv_xe_display_held(
	const struct xe_device *device,
	unsigned bit);

/*
 * Reports nonzero while the panel is lit (its pipe, port and panel power
 * on, as the firmware left them or as a cold light made them), 0 once a
 * cold power off or a failed cold light left it dark.  Without the native
 * display 1 (the firmware's panel is lit).  Takes no lock: the lease
 * mutex's holder writes it, and readers that act on it hold that mutex or
 * the outputs' mutex (taken under it by the cold power off and on).
 */
int
drv_xe_native_lit(
	struct xe_device *device);

/*
 * Turns the panel off as a cold power off: the underrun watch ended, the
 * light off (drv_xe_backlight_dark()), the variable refresh timing
 * generator stopped while the transcoder runs, the planes, the
 * transcoder, the pipe and the scalers off, the sink to D3, the DDI
 * buffer, the clock select, the PLL, the panel power sequencer off (its
 * time kept for T12), the pipe DMC's bits and pipe A's power well and
 * AUX A's power off.  The whole under the XE_DC_PANEL holder.
 *
 * Preconditions: the caller holds the lease mutex and the outputs' mutex
 * (drv_xe_outputs_lock()); the overlay yielded.
 *
 * Output: lit 0 on success, and also after a step timed out (every later
 * step is still tried).  When lit is 0 already nothing is written.
 *
 * Returns 0, or the first ETIMEDOUT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (the eDP disable),
 * intel_pps.c (intel_pps_off_unlocked()), intel_vrr.c (intel_vrr_disable())
 * and intel_display.c (intel_pre_plane_update()).
 */
int
drv_xe_native_light_off_cold(
	struct xe_device *device);

/*
 * Turns the panel on from cold with the registers the takeover read
 * (struct xe_native_firmware, struct xe_native_rest): the power well and
 * AUX A, the memory bus box control for the bus's join now, the pipe DMC,
 * the panel power sequencer after T12, the C10 PLL (the recorded bytes
 * and spread when c10_read, else the table's and none, a line), the clock
 * select, the DDI function without its enable, the source OUI and the
 * sink's D0, the link training (the recorded rate select, lanes and
 * enhanced framing), the transcoder's timings and words, the pipe and its
 * scalers and colour, the display buffer and watermarks (the recorded
 * ones while the bus is joined, else the split's), the DDI function's
 * enable, the variable refresh timing generator's words (its control
 * without the enable), the transcoder, the first plane on the firmware's
 * framebuffer, and the native display's own state.  The light is not
 * turned on.  The power demand, the memory bus control and the trackers
 * are not written.  The whole under the XE_DC_PANEL holder.
 *
 * Preconditions: as drv_xe_native_light_off_cold(); the display core is
 * up.
 *
 * Output: lit 1 on success.  On a failure the panel power sequencer and
 * the well are turned off again and lit stays 0.
 *
 * Returns 0, EIO (the link did not train), or ETIMEDOUT (the panel power
 * sequencer, the PLL or the transcoder did not come).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (hsw_crtc_enable(),
 * mtl_ddi_pre_enable_dp()), intel_pps.c (intel_pps_on_unlocked()),
 * intel_dp_link_training.c and intel_display.c
 * (intel_enable_transcoder()).
 */
int
drv_xe_native_light_cold(
	struct xe_device *device);

/*
 * Sets (on nonzero) or clears the panel's BLC enable in the chosen panel
 * power sequencer's control (a read-modify-write): on waits first until
 * T8 has passed since the panel power came on, and sets the bit only when
 * the takeover found it set; off clears it, keeps the time and waits T9.
 * Nothing is done when the panel is not lit.  The only writer of the
 * power sequencer's control besides the cold power off and on.
 *
 * Preconditions: the caller holds the backlight's mutex (the light's
 * dark and light call it); takes no lock.
 */
void
drv_xe_native_pps_light(
	struct xe_device *device,
	int on);

/*
 * Waits until 30 ms have passed since the cold light wrote the source OUI
 * (nothing when it did not write it), before the light's TCON is written.
 * Takes no lock.
 *
 * Value referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_dp.c
 * (intel_dp_wait_source_oui(): 30 ms).
 */
void
drv_xe_native_oui_wait(
	struct xe_device *device);

/*
 * Sets (on nonzero) or clears the light's bit (XE_HOLD_LIGHT) in the
 * native display's dark set (the power off's holds), atomically.  The
 * backlight calls it for the light's cold power off and on and for a wake
 * that finds the panel not lit.
 *
 * Preconditions: the caller holds the backlight's mutex (the family's
 * lock, under which the bit is set and cleared); takes no lock.  Without
 * the native display nothing is done.
 */
void
drv_xe_native_dark_light(
	struct xe_device *device,
	int on);

/*
 * Rests the panel for a system sleep: the overlay yields
 * (drv_xe_overlay_yield()), the cursor's and the count's sleep holds are
 * set (each under its lock), the panel's state is recorded when it is lit
 * (its lease's panel mode, refresh and frame; a panel already dark keeps
 * the record its power off began), and a lit panel whose power is wanted
 * on is turned off cold (drv_xe_native_light_off_cold(), the outputs
 * held).  A failed native display skips the overlay; a native display
 * whose core failed does nothing.
 *
 * Preconditions: the caller holds the lease mutex and set the panel's
 * sleep hold (drv_xe_bootfb_sleep()).  Without the native display nothing
 * is done.
 */
void
drv_xe_native_sleep(
	struct xe_device *device);

/*
 * Wakes the panel after a system sleep.  First the core's state:
 * when the display core came up (its core_cold mark), the power demand's
 * pipe fields and the memory bus's join, hash and pipe select are put
 * back as the takeover read them and the trackers written again, under
 * the outputs' mutex and the display gate, whatever the wanted power
 * (after a core failure they are skipped).  Then one of: the panel's power
 * is wanted on, so it is lit cold and the recorded state played back (the
 * cursor restored, the count read again, the lease's panel mode, refresh
 * and frame, each family's holds cleared under its lock) and the overlay
 * told; or it is wanted off (or the core failed), so the cursor's and
 * count's holds move to the dark set and the panel's dark bit is set and
 * the overlay told; or the cold light failed, so the panel is dark as for
 * a power off (lit 0, the wanted power kept).
 *
 * Preconditions: the caller holds the lease mutex; the panel's sleep hold
 * is cleared by the caller after this returns.  Without the native
 * display 0.
 *
 * Returns the first error: ETIMEDOUT of the power demand's answer, then
 * the cold light's EIO or ETIMEDOUT; else 0.
 */
int
drv_xe_native_wake(
	struct xe_device *device);

/*
 * Changes the panel's power for the display power request (the panel
 * alone; external outputs are not touched).  state is the request's
 * state (GPU_DISPLAY_POWER_ON, _OFF or _SUSPEND).  While the panel sleeps
 * (its sleep hold) the wanted power is recorded and 0 returned.  OFF and
 * SUSPEND: a lit panel's state is recorded, its families held dark, the
 * overlay yields and it is turned off cold; the wanted power becomes off.
 * ON: the wanted power becomes on; a dark panel is lit cold, then the
 * recorded state is played back, the light turned on and the overlay
 * told; a lit panel with nothing held changes nothing.
 *
 * Preconditions: the caller holds the lease mutex.
 *
 * Returns 0, EIO for ON after the display core failed (OFF is 0 then),
 * EINVAL for another state, or the cold light's EIO or ETIMEDOUT (the
 * panel stays dark and the next ON tries again).  Without the native
 * display ENODEV.
 */
int
drv_xe_native_power(
	struct xe_device *device,
	unsigned state);

/*
 * Reports whether the panel's power is wanted on: the power the last
 * display power request (or a wake) left, which holds the device awake
 * (the display's user of the runtime power management) while it is on.
 * It is 1 at the start, and without the native display, where the
 * firmware's panel is never turned off.  Takes no lock; the caller holds
 * the lease mutex, under which the wanted power changes.
 */
int
drv_xe_native_power_wanted(
	struct xe_device *device);

/*
 * Reports whether the device may enter a system sleep for its display:
 * 0, or EBUSY (a line) without the native display, after the display
 * core failed, or once rises of the CD clock are stopped (its rise_off,
 * whether changes are allowed or not).  Takes no lock.
 */
int
drv_xe_native_sleep_allowed(
	struct xe_device *device);

/*
 * Powers the display core down for a system sleep, under the display
 * gate: rises of the CD clock found stopped (rise_off) first refuse with
 * EBUSY and a line, writing nothing; else the core's power down is marked
 * begun (a mark of the native display that drv_xe_native_core_up() looks
 * at), the power demand lowered for a display with no pipe lit, the
 * core's first half down (drv_xe_de_core_down_a()), the CD clock stopped
 * (drv_xe_cdclk_off()), the second half down and DC9 entered.  The first
 * failure stops it.
 *
 * Preconditions: the panel and every external output are off and the
 * XE_DC_SLEEP holder holds the DC states off.  Without the native display
 * 0.
 *
 * Returns 0, EBUSY (rises stopped, or DC9 refused), or ETIMEDOUT (the CD
 * clock's PLL, or DC9's read back).
 */
int
drv_xe_native_core_down(
	struct xe_device *device);

/*
 * Powers the display core up after a system sleep or after a
 * drv_xe_native_core_down() that failed, under the display gate.  When
 * the core's power down was not marked begun (it refused before writing,
 * or it never ran) nothing is written and 0 is returned.  Else: DC9 left,
 * the core's first half up, the CD clock started at the table's lowest
 * row, the second half up, the DMC loaded again, the CD clock raised to
 * its base when changes are allowed, the core_cold mark set for the wake,
 * and the begun mark cleared.  Every step is tried.  A failure of the
 * first half, the second half, the CD clock's start or its raise is the
 * core's failure: XE_DC_GONE is taken (no DC state from then on), and,
 * after the gate is let go, the native display is marked failed and its
 * core failed under the cursor lock, and a line is logged; the panel is
 * not lit again until the next boot.  A DMC that does not load only
 * keeps the DC states off.
 *
 * Preconditions: the XE_DC_SLEEP holder holds the DC states off.
 * Without the native display 0.
 *
 * Returns 0, or the first error.
 */
int
drv_xe_native_core_up(
	struct xe_device *device);

/*
 * Lowers the power demand's pipe, PHY, DDI clock and PLL fields to those
 * of a display with no pipe lit, for the runtime sleep: under the
 * XE_DC_PANEL holder and the display gate, the previous request's answer
 * waited for, the two words read and logged, and the lowered words
 * written when they differ and their answer waited for (10 ms); a request
 * not answered is a line.  Without the native display, or after the core
 * failed, nothing is done.
 *
 * Preconditions: the caller holds the outputs' mutex; the panel and every
 * external output are off.
 */
void
drv_xe_native_demand_lower(
	struct xe_device *device);

/*
 * Puts the power demand's pipe, PHY, DDI clock, PLL, scaler and QGV
 * fields back as the takeover read them (the voltage, MHz and display
 * buffer slices kept), under the XE_DC_PANEL holder and the display gate,
 * the previous request's answer waited for first.  Without the native
 * display, or after the core failed, nothing is done and 0 returned.
 *
 * Preconditions: the caller holds the outputs' mutex.
 *
 * Returns 0, or ETIMEDOUT (the request could not be written or was not
 * answered; the holder is let go all the same).
 */
int
drv_xe_native_demand_restore(
	struct xe_device *device);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Decides whether the firmware's pipe and plane can be taken over for a
 * framebuffer of the given extent at the given GGTT address.  Returns
 * XE_NATIVE_TAKEN or the reason.
 */
int
drv_xe_native_check(
	const struct xe_native_firmware *firmware,
	uint32_t width,
	uint32_t height,
	uint64_t ggtt_address);

/*
 * Decides how the firmware's pipe shows frames of the panel's own extent
 * (the transcoder's active extent): see XE_PANEL_* and struct
 * xe_native_panel.  Returns the decision, which is also in *panel.
 */
int
drv_xe_native_panel_plan(
	const struct xe_native_firmware *firmware,
	struct xe_native_panel *panel);

/*
 * Computes the first plane's watermark words (XE_NATIVE_WM_WORDS, in the
 * order of XE_NATIVE_WM_*) for a linear 32-bit surface of the given width
 * on the pipe, each turned off when the plane's part of plane_blocks
 * blocks cannot hold it.  Returns 0, or ENOSPC when the part cannot hold
 * level 0, or the SAGV level while the pipe has a SAGV block time (the
 * words are written either way).
 */
int
drv_xe_native_panel_wm(
	const struct xe_wm_pipe *pipe,
	uint32_t width,
	uint32_t plane_blocks,
	uint32_t *words);

/*
 * Works out the scanlines the panel's switch does not start on from the
 * firmware's transcoder (its vertical total, its active height and its set
 * context latency) and the pixel rate in kHz.  Returns 0, or EINVAL for
 * timings it cannot place the window in (a pixel rate or a total of 0, or
 * the delayed vertical blank past the total).
 */
int
drv_xe_native_evade_plan(
	const struct xe_native_firmware *firmware,
	uint32_t pixel_rate_khz,
	struct xe_native_evade *evade);

/*
 * Reports nonzero when the scanline register's value is a line the
 * switch may start its writes on (outside the evade window).
 */
int
drv_xe_native_evade_clear(
	const struct xe_native_evade *evade,
	uint32_t scanline);

/*
 * Reports nonzero when the firmware runs the panel on the variable
 * refresh timing generator at one fixed refresh, the form a refresh
 * change may stop for the rest of a lease: in vrr_control the enable and
 * the flip line enable set and the CMRR enable clear, the push control's
 * enable set, and the minimum vertical total (bits 15:0), the maximum
 * vertical total and the flip line (bits 19:0), each held less one, all
 * equal to the vertical total less one in bits 31:16 of the vertical
 * word.  0 when the generator is off, or runs any other form (a variable
 * refresh between two totals, or CMRR).  Pure; firmware must not be NULL.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vrr.c (intel_vrr_is_fixed_rr(),
 * intel_vrr_get_config(), intel_vrr_flipline_offset(): no offset on
 * display 13 and later).
 */
int
drv_xe_native_vrr_fixed(
	const struct xe_native_firmware *firmware);

/*
 * Decides the refreshes the panel can run at from input, into *list
 * (which is zeroed first): pure, and it only reads input.
 *
 *  1. The firmware's timing: the horizontal active and total, sync start
 *     and end from its horizontal and hsync words, the vertical ones from
 *     its vertical and vsync words (each field plus one).
 *  2. No EDID, or one with no timing: count 0, XE_REFRESH_NO_EDID.
 *  3. The firmware's EDID timing t is the first of edid->timings, with a
 *     nonzero refresh, whose horizontal and vertical active, active plus
 *     front porch, plus sync, and total all equal the firmware's; none:
 *     count 0, XE_REFRESH_NO_MATCH.
 *  4. The firmware's entry: t's refresh, and the firmware's vertical,
 *     vblank and vsync words as they are (not computed), its vblank_lines
 *     the vertical total less the active height and the context latency
 *     (bits 15:0 of its register; 0 when they are at least the total),
 *     its window as in 8 (when none can be made its timing_evade is
 *     zeroed).  count 1.
 *  5. In this order, count 1 with the reason: the VRR enable set in
 *     vrr_control while drv_xe_native_vrr_fixed() is 0 (variable refresh
 *     in another form than one fixed refresh), XE_REFRESH_VRR;
 *     msa_ignored zero, XE_REFRESH_MSA; no range in the EDID, a range
 *     that is not range_limits_only, an EDID that is not continuous, or
 *     t's refresh outside the range, XE_REFRESH_NO_RANGE.
 *     A refresh is inside the range when v_min_hz * 1000 <= refresh + 50
 *     and refresh <= v_max_hz * 1000 + 50 (in millihertz).
 *  6. The candidates, in the EDID's order: every other timing u with t's
 *     pixel clock, horizontal active, front porch, sync and back porch,
 *     vertical active and flags, a vertical total other than t's and at
 *     most 65536, a refresh of at least GPU_MODES_RATE_MIN_MHZ inside the
 *     range, and not the same rate (gpu_display_timing_same_rate()) as
 *     one listed already.
 *  7. A candidate's entry: vertical ((vtotal - 1) << 16) | the firmware's
 *     vertical bits 15:0, vblank ((vtotal - 1) << 16) | the firmware's
 *     vblank bits 15:0, vsync ((vactive + vfront + vsync - 1) << 16) |
 *     (vactive + vfront - 1), vblank_lines as in 4.  It is dropped when
 *     the active height plus the context latency is at least its total
 *     (compared, not subtracted, so nothing wraps), when its window or
 *     the firmware's entry's window cannot be made, or
 *     drv_xe_native_vblank_fits() (the watermark inputs with t's pixel
 *     clock and the firmware's horizontal total, plane_width,
 *     vblank_lines, highest_level, sagv_enabled, scalers_on) says no;
 *     else it is listed, up to XE_NATIVE_REFRESHES in all.
 *  8. An entry's window: drv_xe_native_evade_plan() of a copy of the
 *     firmware's registers whose vertical word is the entry's and whose
 *     context latency is 0, at t's pixel clock; its EINVAL means no window.
 *  9. One or more listed: XE_REFRESH_OFFERED.  Candidates, all dropped in
 *     7: XE_REFRESH_VBLANK.  No candidate: XE_REFRESH_ONE.
 * 10. The order: the entry made from the EDID's preferred timing (when
 *     edid->has_preferred, equal to it in clock and every horizontal and
 *     vertical field, and at least 50000 mHz) first, else the firmware's;
 *     the rest by refresh, highest first.  list->firmware is the
 *     firmware's entry's index.
 *
 * The decision is also in list->why.  input, input->firmware and list
 * must not be NULL.  The EDID is untrusted: the arithmetic is done in 64
 * bits where a product may exceed 32, and the function always ends.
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
	struct xe_native_refreshes *list);

/*
 * Reports nonzero when a vertical blank of vblank_lines lines holds every
 * enabled watermark level's latency, as the display's start-of-frame
 * fetch needs: with lines(us) the lines us microseconds take at the
 * pipe's pixel rate and line, rounded up (in 64 bits), wm0 the larger of
 * the level 0 lines (drv_xe_wm_level() at latency_us[0]) of a plane of
 * width pixels and of a cursor of XE_CURSOR_SIDE pixels, and prefill
 * lines(4 * the line's time in microseconds, rounded up) when scalers_on
 * (else 0), it is 0 when, for a level L from 0 to highest_level whose
 * latency_us[L] is not 0, 1 + lines(L == 0 ? 0 : latency_us[L]) +
 * prefill + wm0 exceeds vblank_lines, or, when sagv_enabled and the SAGV
 * block time is not 0, 1 + lines(sagv_block_us) + prefill + wm0 does.
 * The 1 is the frame start's delay.  0 for a pipe with no horizontal
 * total or pixel rate.  A highest_level past XE_WM_LEVELS - 1 is taken
 * as XE_WM_LEVELS - 1.  pipe must not be NULL.
 *
 * A linear plane without compression is assumed (no DSC prefill, at most
 * one scaler).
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
	int scalers_on);

/*
 * Reports nonzero when the scanline register's value is a line a
 * refresh change may start its writes on: the line being scanned (the
 * register's line plus one, modulo evade->vtotal) is before evade->min,
 * that is in the active lines before the window just ahead of the
 * undelayed vertical blank, so the vertical total latches at that
 * frame's end.  0 inside the window, in the blank, or for a vtotal of 0.
 * evade must not be NULL.
 */
int
drv_xe_native_timing_clear(
	const struct xe_native_evade *evade,
	uint32_t scanline);

/* Reports the plane's stride field for a stride in bytes, linear or in Tile4 (0 for one the plane cannot take). */
uint32_t
drv_xe_native_stride_field(
	uint32_t stride_bytes,
	int tile4);

/*
 * Reports nonzero when a frame can be scanned out where it lies: linear,
 * at least the plane's extent, its rows a whole number of 64-byte units
 * the plane can take, starting on a page, every row inside its object.
 */
int
drv_xe_native_direct_fits(
	uint32_t plane_width,
	uint32_t plane_height,
	uint64_t object_bytes,
	uint64_t offset,
	uint32_t stride,
	uint32_t width,
	uint32_t height);

/*
 * Reports nonzero when a Tile4 frame can be scanned out where it lies
 * through a display page table: at least the plane's extent, its rows of
 * tiles whole tiles across that the plane takes, starting on a tile,
 * every row of tiles inside its object.
 */
int
drv_xe_native_tile4_fits(
	uint32_t plane_width,
	uint32_t plane_height,
	uint64_t object_bytes,
	uint64_t offset,
	uint32_t stride,
	uint32_t width,
	uint32_t height);

/* Reports the bytes of the display page table that maps the pages of an image of the given bytes in order, whole pages (a Tile4 frame's table is drv_xe_dpt_tile4_bytes()). */
uint64_t
drv_xe_native_dpt_bytes(
	uint64_t image_bytes);

/*
 * Fills a display page table in page order: one GGTT-format entry per page of the
 * image's bytes, from the bus address of its first page, with a page
 * attribute index.  Returns 0, or the encoding's EINVAL.
 */
int
drv_xe_native_dpt_fill(
	uint64_t *table,
	uint64_t bus_address,
	uint64_t image_bytes,
	unsigned pat_index);

/* Works out the refresh in millihertz from frames counted over a time in microseconds (0 when nothing was counted). */
uint32_t
drv_xe_native_refresh_from(
	uint32_t frames,
	uint64_t elapsed_us);

/* Extends the 32-bit frame counter to 64 bits after the last extended value. */
uint64_t
drv_xe_native_count_extend(
	uint64_t last,
	uint32_t counter);

#endif /* DRIVERS_GPU_XE_DISPLAY_NATIVE_H */
