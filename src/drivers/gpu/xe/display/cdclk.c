/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CD clock of display 20 and 14 (see cdclk.h).
 *
 * The order of a change, as the overlay's commit runs it:
 *
 *   rise  DC states off; the power demand's voltage and clock to the
 *         largest of the old clock, every step and the new one (after the
 *         previous request was answered), answered by the PUnit; the
 *         audio clock's time stamp off; each step (squash and, when the PLL
 *         differs, crawl); the memory bus clock ratio; the audio clock's
 *         time stamp on; DC states back.
 *   fall  DC states off; the same demand (no change when it is held); the
 *         audio stamp off; the ratio; each step; the audio stamp on; the
 *         power demand's new, lower words (never below what the firmware
 *         left); DC states back.
 *
 * A PUnit that does not answer stops the change before any clock
 * register is written, and stops every later rise (the clock may still
 * fall).  A PLL that does not acknowledge a crawl stops the change at that
 * step (nothing written after it that depends on it), the registers are
 * read again to learn where the clock is, the ratio and the audio stamp
 * are written for it, and no later rise is made.
 *
 * Procedure and values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c (xe2lpd_cdclk_table,
 * bxt_set_cdclk(), _bxt_set_cdclk(), adlp_cdclk_pll_crawl(),
 * dg2_cdclk_squash_program(), cdclk_compute_crawl_and_squash_midpoint(),
 * rplu_calc_voltage_level(), intel_update_max_cdclk(),
 * xe2lpd_mdclk_cdclk_ratio_program()), intel_pmdemand.c
 * (intel_pmdemand_program_params(), intel_pmdemand_poll()),
 * skl_watermark.c (intel_dbuf_mdclk_cdclk_ratio_update()) and
 * intel_display_regs.h (CDCLK_CTL, CDCLK_SQUASH_CTL, BXT_DE_PLL_ENABLE,
 * XELPDP_PMDEMAND_*).
 *
 * Display 14 (XE_DISPLAY_CDCLK_MTL) runs the same steps over its own table:
 * the memory bus clock is the CD2X clock (a ratio of 2, no throttle), the
 * control word carries the decimal clock and a waveform of zero leaves the
 * clock unsquashed.
 *
 * Procedure and values referenced: Linux 7.2
 * drivers/gpu/drm/i915/display/intel_cdclk.c (mtl_cdclk_table,
 * skl_cdclk_decimal(), bxt_cdclk_ctl(), dg2_cdclk_squash_program(),
 * intel_mdclk_cdclk_ratio(), cdclk_compute_crawl_and_squash_midpoint()) and
 * skl_watermark.c (intel_dbuf_mdclk_cdclk_ratio_update()).
 */

#include "cdclk.h"
#include "pipe.h"
#include "power-well.h"
#include "../platform.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>

/* Marks a parameter the function receives but does not need. */
#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/*
 * The registers: the control (bits 25 the memory bus clock from the PLL,
 * 21:19 the pipe the CD2X clock follows, 23:22 the divider), the squash
 * (31 on, 27:24 the window less one, 15:0 the waveform), the PLL (31 on,
 * 30 locked, 23 the change request, 22 its acknowledge, 7:0 the ratio),
 * the straps (31:29 the reference), the power demand's two words (voltage
 * in 14:12 of the first; the CD clock in MHz in 30:20 and the request in
 * 31 of the second), the memory bus control (15:13 the translation
 * throttle, 31 joined) and the display buffer slices' controls (18:16 the
 * tracker's service).
 */
#define XE_CD_STRAPS			0x51004U
#define XE_CD_STRAPS_REFERENCE_MASK	0xe0000000U
#define XE_CD_STRAPS_REFERENCE_SHIFT	29U
#define XE_CD_CONTROL			0x46000U
#define XE_CD_CONTROL_MDCLK_PLL		0x02000000U
#define XE_CD_CONTROL_PIPE_MASK		0x00380000U
#define XE_CD_CONTROL_DIVIDER_MASK	0x00c00000U
#define XE_CD_CONTROL_DECIMAL_MASK	0x000007ffU
#define XE_CD_SQUASH			0x46008U
#define XE_CD_SQUASH_ON			0x80000000U
#define XE_CD_SQUASH_WINDOW_MASK	0x0f000000U
#define XE_CD_SQUASH_WINDOW_SHIFT	24U
#define XE_CD_SQUASH_WINDOW_16		0x0f000000U
#define XE_CD_SQUASH_WAVE_MASK		0x0000ffffU
#define XE_CD_PLL			0x46070U
#define XE_CD_PLL_ON			0x80000000U
#define XE_CD_PLL_LOCKED		0x40000000U
#define XE_CD_PLL_REQUEST		0x00800000U
#define XE_CD_PLL_ACKNOWLEDGE		0x00400000U
#define XE_CD_PLL_RATIO_MASK		0x000000ffU
#define XE_CD_PMDEMAND_WORD0		0x45230U
#define XE_CD_PMDEMAND_WORD1		0x45234U
#define XE_CD_PMDEMAND_VOLTAGE_MASK	0x00007000U
#define XE_CD_PMDEMAND_VOLTAGE_SHIFT	12U
#define XE_CD_PMDEMAND_CDCLK_MASK	0x7ff00000U
#define XE_CD_PMDEMAND_CDCLK_SHIFT	20U
#define XE_CD_PMDEMAND_ENABLE		0x80000000U
#define XE_CD_MBUS_CONTROL		0x4438cU
#define XE_CD_MBUS_JOIN			0x80000000U
#define XE_CD_MBUS_THROTTLE_MASK	0x0000e000U
#define XE_CD_MBUS_THROTTLE_SHIFT	13U
#define XE_CD_DBUF_TRACKER_MASK		0x00070000U
#define XE_CD_DBUF_TRACKER_SHIFT	16U
#define XE_CD_DBUF_STATE		0x40000000U
#define XE_CD_DCPR_STATUS		0x46440U
#define XE_CD_DCPR_INFLIGHT		0x04000000U
#define XE_CD_AUD_TS_M			0x65ea0U
#define XE_CD_AUD_TS_N			0x65ea4U
#define XE_CD_AUD_TS_M_EN		0x80000000U
#define XE_CD_AUD_TS_M_VALUE		60U
#define XE_CD_AUD_TS_KHZ_PER_N		400U

/* The display versions, times 100, this driver changes the CD clock of: display 20 and display 14. */
#define XE_CD_VERSION_XE2		2000U
#define XE_CD_VERSION_XE_LPDP		1400U

/* The reference of the CD clock's PLL in kHz that display 20 runs from. */
#define XE_CD_REFERENCE_KHZ		38400U

/* The reference the CD clock runs from when the PLL is off (the bypass), in kHz. */
#define XE_CD_BYPASS_KHZ		19200U

/* The waits: the PUnit's answer to a power demand (10 ms) and the PLL's acknowledge of a crawl (1 ms), in microseconds. */
#define XE_CD_PMDEMAND_US		10000U
#define XE_CD_CRAWL_US			1000U
#define XE_CD_PLL_LOCK_US		1000U

/* The number of display buffer slices. */
#define XE_CD_DBUF_SLICES		4U

/*
 * The table of CD clocks the driver sets, lowest first: the clock in kHz,
 * the PLL ratio and the squash waveform.
 *
 * Linux 6.18.67 intel_cdclk.c xe2lpd_cdclk_table.  Each clock is the PLL
 * (ratio times 38.4 MHz) times the waveform's set bits over 32 (the
 * waveform has sixteen cycles and the CD2X divider is 1, so the clock is
 * half the CD2X clock).  The table's end is the last row: 652.8 MHz.
 */
static const struct xe_cdclk_row xe_cdclk_table_xe2[] = {
	{ 153600U, 16U, 0xaaaaU },
	{ 172800U, 16U, 0xad5aU },
	{ 192000U, 16U, 0xb6b6U },
	{ 211200U, 16U, 0xdbb6U },
	{ 230400U, 16U, 0xeeeeU },
	{ 249600U, 16U, 0xf7deU },
	{ 268800U, 16U, 0xfefeU },
	{ 288000U, 16U, 0xfffeU },
	{ 307200U, 16U, 0xffffU },
	{ 330000U, 25U, 0xdbb6U },
	{ 360000U, 25U, 0xeeeeU },
	{ 390000U, 25U, 0xf7deU },
	{ 420000U, 25U, 0xfefeU },
	{ 450000U, 25U, 0xfffeU },
	{ 480000U, 25U, 0xffffU },
	{ 487200U, 29U, 0xfefeU },
	{ 522000U, 29U, 0xfffeU },
	{ 556800U, 29U, 0xffffU },
	{ 571200U, 34U, 0xfefeU },
	{ 612000U, 34U, 0xfffeU },
	{ 652800U, 34U, 0xffffU }
};

/*
 * The Meteor Lake table: the clock in kHz, the PLL ratio and the squash
 * waveform, lowest first.  A waveform of zero runs the clock unsquashed (the
 * squash register is zero).
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_cdclk.c
 * lines 1473 to 1481 (mtl_cdclk_table).
 */
static const struct xe_cdclk_row xe_cdclk_table_mtl[] = {
	{ 172800U, 16U, 0xad5aU },
	{ 192000U, 16U, 0xb6b6U },
	{ 307200U, 16U, 0x0000U },
	{ 480000U, 25U, 0x0000U },
	{ 556800U, 29U, 0x0000U },
	{ 652800U, 34U, 0x0000U }
};

/* Forward declarations. */
static unsigned xe_cdclk_popcount(unsigned value);
static unsigned xe_cdclk_cycles(unsigned waveform);
static uint32_t xe_cdclk_decimal(uint32_t cdclk_khz);
static unsigned xe_cdclk_version(uint32_t traits);
static const struct xe_cdclk_row *xe_cdclk_rows(uint32_t traits, unsigned *count);
static const struct xe_cdclk_row *xe_cdclk_find(uint32_t traits, uint32_t khz);
static const struct xe_cdclk_row *xe_cdclk_find_wave(uint32_t traits, unsigned ratio, unsigned waveform);
static uint32_t xe_cdclk_reference(uint32_t straps);
static int xe_cdclk_demand(struct xe_de *de, unsigned voltage, uint32_t mhz, int exact);
static int xe_cdclk_stage_valid(uint32_t traits, const struct xe_cdclk_stage *stage, uint32_t low_khz);
static void xe_cdclk_audio_pre(struct xe_de *de);
static void xe_cdclk_audio_post(struct xe_de *de, uint32_t cdclk_khz);
static void xe_cdclk_recover(struct xe_de *de, struct xe_cdclk *cdclk);
static void xe_cdclk_ratio_program(struct xe_de *de, uint32_t traits, uint32_t vco_khz, uint32_t cdclk_khz);
static int xe_cdclk_crawl(struct xe_de *de, uint32_t traits, unsigned ratio);
static int xe_cdclk_stage_run(struct xe_de *de, struct xe_cdclk *cdclk, const struct xe_cdclk_stage *stage);
static void xe_cdclk_reread(struct xe_de *de, struct xe_cdclk *cdclk);
static int xe_cdclk_pll_start(struct xe_de *de, uint32_t traits, unsigned ratio);
static int xe_cdclk_demand_words(struct xe_de *de, uint32_t word0, uint32_t word1);
static int xe_cdclk_on_firmware(struct xe_de *de, struct xe_cdclk *cdclk);

/*
 * Reads the registers and decides whether changes are allowed.
 */
int
drv_xe_cdclk_init(
	struct xe_de *de,
	unsigned version_x100,
	struct xe_cdclk *cdclk)
{
	static const uint32_t slices[XE_CD_DBUF_SLICES] = { 0x45008U, 0x44fe8U, 0x44300U, 0x44304U };
	uint32_t dbuf[XE_CD_DBUF_SLICES];
	uint32_t straps;
	uint32_t pll;
	uint32_t control;
	uint32_t squash;
	uint32_t word0;
	uint32_t word1;
	uint32_t mbus;
	unsigned index;
	int error;

	/* The four registers. */
	straps = drv_xe_de_read(de, XE_CD_STRAPS);
	pll = drv_xe_de_read(de, XE_CD_PLL);
	control = drv_xe_de_read(de, XE_CD_CONTROL);
	squash = drv_xe_de_read(de, XE_CD_SQUASH);

	/* What they describe. */
	error = drv_xe_cdclk_check(drv_xe_de_traits(de), version_x100, straps, pll, control, squash, cdclk);

	/*
	 * The power demand, the memory bus control and the display buffer
	 * slices as the firmware left them, kept before any return so that
	 * putting the firmware's state back has them also when changes are off.
	 */
	word0 = drv_xe_de_read(de, XE_CD_PMDEMAND_WORD0);
	word1 = drv_xe_de_read(de, XE_CD_PMDEMAND_WORD1);
	mbus = drv_xe_de_read(de, XE_CD_MBUS_CONTROL);
	for (index = 0U; index < XE_CD_DBUF_SLICES; index++)
		dbuf[index] = drv_xe_de_read(de, slices[index]);
	cdclk->demand[0] = word0;
	cdclk->demand[1] = word1;
	cdclk->mbus = mbus;
	for (index = 0U; index < XE_CD_DBUF_SLICES; index++)
		cdclk->dbuf[index] = dbuf[index];

	/* A state the table does not describe: changes off, the raw values logged. */
	if (error != 0) {
		kern_logf("xe: cdclk: CD clock %u kHz is not a state the driver changes (version %u, straps 0x%08x, PLL 0x%08x, squash 0x%08x, control 0x%08x): changes off\n",
		    (unsigned)cdclk->cdclk_khz,
		    version_x100,
		    (unsigned)straps,
		    (unsigned)pll,
		    (unsigned)squash,
		    (unsigned)control);
		return error;
	}

	/* A power demand still in flight: nothing is asked of the PUnit while it is, so changes off. */
	error = drv_xe_cdclk_demand_idle(de);
	if (error != 0) {
		cdclk->legal = 0U;
		kern_logf("xe: cdclk: the PUnit has a power demand in flight at the start (CD clock %u kHz): changes off\n", (unsigned)cdclk->cdclk_khz);
		return EINVAL;
	}

	/* The power demand the firmware left: the floor the driver never lowers it under. */
	cdclk->base_voltage = (word0 & XE_CD_PMDEMAND_VOLTAGE_MASK) >> XE_CD_PMDEMAND_VOLTAGE_SHIFT;
	cdclk->base_mhz = (word1 & XE_CD_PMDEMAND_CDCLK_MASK) >> XE_CD_PMDEMAND_CDCLK_SHIFT;

	/* The memory bus clock ratio the firmware left must be the one this clock calls for. */
	error = drv_xe_cdclk_check_ratio(cdclk->traits, mbus, dbuf, cdclk->vco_khz, cdclk->cdclk_khz);
	if (error != 0) {
		cdclk->legal = 0U;
		kern_logf("xe: cdclk: the memory bus clock ratio does not fit the CD clock %u kHz (MBUS 0x%08x, DBUF 0x%08x 0x%08x 0x%08x 0x%08x): changes off\n",
		    (unsigned)cdclk->cdclk_khz,
		    (unsigned)mbus,
		    (unsigned)dbuf[0],
		    (unsigned)dbuf[1],
		    (unsigned)dbuf[2],
		    (unsigned)dbuf[3]);
		return EINVAL;
	}

	/* A state the table describes: changes on. */
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: cdclk: CD clock %u kHz (PLL 0x%08x, squash 0x%08x, control 0x%08x, ref %u, demand 0x%08x 0x%08x, MBUS 0x%08x, DBUF 0x%08x): changes on, up to %u kHz\n",
			(unsigned)cdclk->cdclk_khz,
			(unsigned)pll,
			(unsigned)squash,
			(unsigned)control,
			(unsigned)xe_cdclk_reference(straps),
			(unsigned)word0,
			(unsigned)word1,
			(unsigned)mbus,
			(unsigned)dbuf[0],
			(unsigned)XE_CDCLK_MAX_KHZ);
	return 0;
}

/*
 * Sets the CD clock to a row of the table.
 */
int
drv_xe_cdclk_set(
	struct xe_de *de,
	struct xe_cdclk *cdclk,
	uint32_t target_khz)
{
	struct xe_cdclk_stage stages[XE_CDCLK_STAGES_MAX];
	const struct xe_cdclk_row *target;
	uint32_t larger_khz;
	uint32_t fall_mhz;
	unsigned fall_voltage;
	unsigned count;
	unsigned index;
	unsigned rising;
	int error;

	/* Refuses a state the table does not describe and a clock it does not hold. */
	if (cdclk->legal == 0U)
		return EINVAL;
	target = xe_cdclk_find(cdclk->traits, target_khz);
	if (target == NULL)
		return EINVAL;

	/* Nothing to do at the present clock. */
	if (target_khz == cdclk->cdclk_khz)
		return 0;

	/* A rise is refused once the PUnit or the PLL failed to answer; a fall is not. */
	rising = 0U;
	if (target_khz > cdclk->cdclk_khz)
		rising = 1U;
	if (rising != 0U && cdclk->rise_off != 0U)
		return EINVAL;

	/* The steps from here to there. */
	error = drv_xe_cdclk_plan(cdclk->traits, cdclk->cdclk_khz, target_khz, stages, &count);
	if (error != 0)
		return error;

	/* The DC states stay off for the whole change. */
	drv_xe_de_dc_off_get(de, XE_DC_CDCLK);

	/* The largest clock on the way: the old one, every step and the new one. */
	larger_khz = cdclk->cdclk_khz;
	if (target_khz > larger_khz)
		larger_khz = target_khz;
	for (index = 0U; index < count; index++) {
		if (stages[index].khz > larger_khz)
			larger_khz = stages[index].khz;
	}

	/* Tells the PUnit that clock (voltage and MHz) before any of it changes. */
	error = xe_cdclk_demand(de, drv_xe_cdclk_voltage(cdclk->traits, larger_khz), drv_xe_cdclk_demand_mhz(cdclk->traits, larger_khz), 0);
	if (error != 0) {
		/* The PUnit is silent or still busy: no clock register was written, and no rise again this boot. */
		cdclk->rise_off = 1U;
		drv_xe_de_dc_off_put(de, XE_DC_CDCLK);
		return error;
	}

	/* The audio clock's time stamp off while the clock moves. */
	xe_cdclk_audio_pre(de);

	/* A fall moves the memory bus clock ratio first. */
	if (rising == 0U)
		xe_cdclk_ratio_program(de, cdclk->traits, target->ratio * XE_CD_REFERENCE_KHZ, target_khz);

	/* The steps, one after the other. */
	for (index = 0U; index < count; index++) {
		error = xe_cdclk_stage_run(de, cdclk, &stages[index]);
		if (error != 0) {
			/* The PLL did not acknowledge: where the clock is, from the registers, and the ratio and stamp for it. */
			xe_cdclk_recover(de, cdclk);
			drv_xe_de_dc_off_put(de, XE_DC_CDCLK);
			return error;
		}
	}

	/* A rise moves the memory bus clock ratio after the clock. */
	if (rising != 0U)
		xe_cdclk_ratio_program(de, cdclk->traits, target->ratio * XE_CD_REFERENCE_KHZ, target_khz);

	/* The audio clock's time stamp for the new clock. */
	xe_cdclk_audio_post(de, target_khz);

	/* A fall tells the PUnit the lower clock last, never under what the firmware left. */
	if (rising == 0U) {
		fall_voltage = drv_xe_cdclk_voltage(cdclk->traits, target_khz);
		if (cdclk->base_voltage > fall_voltage)
			fall_voltage = cdclk->base_voltage;
		fall_mhz = drv_xe_cdclk_demand_mhz(cdclk->traits, target_khz);
		if (cdclk->base_mhz > fall_mhz)
			fall_mhz = cdclk->base_mhz;
		error = xe_cdclk_demand(de, fall_voltage, fall_mhz, 1);
		if (error != 0) {
			/* The clock fell; the PUnit's old demand stays and no rise again this boot. */
			cdclk->rise_off = 1U;
			drv_xe_de_dc_off_put(de, XE_DC_CDCLK);
			return error;
		}
	}

	/* Succeeded: the DC states may come back. */
	drv_xe_de_dc_off_put(de, XE_DC_CDCLK);
	return 0;
}

/*
 * Waits until the PUnit has answered the last power demand and none is in
 * flight: the request bit of the second word and the in-flight bit of the
 * status.
 */
int
drv_xe_cdclk_demand_idle(
	struct xe_de *de)
{
	uint32_t last;
	int error;

	/* The request of the second word answered. */
	error = drv_xe_de_wait(de, XE_CD_PMDEMAND_WORD1, XE_CD_PMDEMAND_ENABLE, 0U, XE_CD_PMDEMAND_US, &last);
	if (error != 0) {
		kern_logf("xe: cdclk: the previous power demand was not answered (0x%08x)\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/* No transaction in flight. */
	error = drv_xe_de_wait(de, XE_CD_DCPR_STATUS, XE_CD_DCPR_INFLIGHT, 0U, XE_CD_PMDEMAND_US, &last);
	if (error != 0) {
		kern_logf("xe: cdclk: a power demand is still in flight (0x%08x)\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: nothing is pending. */
	return 0;
}

/*
 * Reports the row of an index.
 */
const struct xe_cdclk_row *
drv_xe_cdclk_row(
	uint32_t traits,
	unsigned index)
{
	const struct xe_cdclk_row *rows;
	unsigned count;

	/* Past the table's end. */
	rows = xe_cdclk_rows(traits, &count);
	if (index >= count)
		return NULL;

	/* Succeeded: the row. */
	return &rows[index];
}

/*
 * Reports the lowest clock of the table that is at least the given one.
 */
uint32_t
drv_xe_cdclk_lowest(
	uint32_t traits,
	uint32_t min_khz)
{
	const struct xe_cdclk_row *rows;
	unsigned count;
	unsigned index;

	/* The first row, lowest first, that is high enough. */
	rows = xe_cdclk_rows(traits, &count);
	for (index = 0U; index < count; index++) {
		if (rows[index].khz >= min_khz)
			return rows[index].khz;
	}

	/* Above the highest row. */
	return 0U;
}

/*
 * Reports the voltage level a clock needs.
 *
 * Procedure referenced: Linux 6.18.67 intel_cdclk.c
 * (rplu_calc_voltage_level()).
 */
unsigned
drv_xe_cdclk_voltage(
	uint32_t traits,
	uint32_t cdclk_khz)
{
	/* The same levels on every display version the driver drives. */
	(void)traits;

	/* Up to 312 MHz. */
	if (cdclk_khz <= 312000U)
		return 0U;

	/* Up to 480 MHz. */
	if (cdclk_khz <= 480000U)
		return 1U;

	/* Up to 556.8 MHz. */
	if (cdclk_khz <= 556800U)
		return 2U;

	/* Above. */
	return 3U;
}

/*
 * Reports the ratio of the PLL to the clock, rounded up; 2 on a display
 * whose memory bus clock is the CD2X clock.
 *
 * Procedure referenced: Linux 7.2 intel_cdclk.c (intel_mdclk_cdclk_ratio()
 * lines 2059 to 2080).
 */
unsigned
drv_xe_cdclk_ratio(
	uint32_t traits,
	uint32_t vco_khz,
	uint32_t cdclk_khz)
{
	/* A clock of zero has no ratio. */
	if (cdclk_khz == 0U)
		return 0U;

	/* The memory bus clock is the CD2X clock: a fixed ratio of 2. */
	if ((traits & XE_DISPLAY_CDCLK_MTL) != 0U)
		return 2U;

	/* Succeeded: rounded up. */
	return (unsigned)((vco_khz + cdclk_khz - 1U) / cdclk_khz);
}

/*
 * Reports the tracker field for a ratio.
 */
unsigned
drv_xe_cdclk_tracker(
	uint32_t traits,
	unsigned ratio,
	unsigned joined)
{
	/* The same field on every display version the driver drives. */
	(void)traits;

	/* A ratio of zero has no field. */
	if (ratio == 0U)
		return 0U;

	/* Joined: the bus's two halves count twice. */
	if (joined != 0U)
		return 2U * ratio - 1U;

	/* Not joined. */
	return ratio - 1U;
}

/*
 * Reports the clock in MHz the power demand carries.
 */
uint32_t
drv_xe_cdclk_demand_mhz(
	uint32_t traits,
	uint32_t cdclk_khz)
{
	/* The same on every display version the driver drives. */
	(void)traits;

	/* Rounded up to a whole MHz. */
	return (cdclk_khz + 999U) / 1000U;
}

/*
 * Works out the steps from one row to another.
 */
int
drv_xe_cdclk_plan(
	uint32_t traits,
	uint32_t from_khz,
	uint32_t to_khz,
	struct xe_cdclk_stage *stages,
	unsigned *count)
{
	const struct xe_cdclk_row *from;
	const struct xe_cdclk_row *to;
	const struct xe_cdclk_row *mid;
	unsigned mid_ratio;
	unsigned mid_waveform;
	unsigned from_cycles;
	unsigned to_cycles;
	uint32_t low_khz;
	unsigned one_step;

	/* Both ends are rows. */
	*count = 0U;
	from = xe_cdclk_find(traits, from_khz);
	if (from == NULL)
		return EINVAL;
	to = xe_cdclk_find(traits, to_khz);
	if (to == NULL)
		return EINVAL;

	/* The same row: no step. */
	if (from == to)
		return 0;

	/* The same PLL, or the same waveform: the one register that differs, in one step. */
	one_step = 0U;
	if (from->ratio == to->ratio)
		one_step = 1U;
	if (from->waveform == to->waveform)
		one_step = 1U;
	if (one_step != 0U) {
		stages[0].khz = to->khz;
		stages[0].vco_khz = to->ratio * XE_CD_REFERENCE_KHZ;
		stages[0].ratio = to->ratio;
		stages[0].waveform = to->waveform;
		*count = 1U;
		return 0;
	}

	/*
	 * Both differ.  Linux's middle point: a new waveform that lets more
	 * cycles through squashes first, at the old PLL; otherwise the PLL
	 * crawls first and the waveform stays the old one (a waveform of zero
	 * lets all sixteen cycles through).
	 *
	 * Procedure referenced: Linux 7.2 intel_cdclk.c
	 * (cdclk_compute_crawl_and_squash_midpoint() lines 2090 to 2160,
	 * cdclk_squash_divider() lines 1586 to 1589).
	 */
	from_cycles = xe_cdclk_cycles(from->waveform);
	to_cycles = xe_cdclk_cycles(to->waveform);
	if (to_cycles > from_cycles) {
		mid_ratio = from->ratio;
		mid_waveform = to->waveform;
	} else {
		mid_ratio = to->ratio;
		mid_waveform = from->waveform;
	}

	/* The middle point must be a row of the table, or the change is refused. */
	mid = xe_cdclk_find_wave(traits, mid_ratio, mid_waveform);
	if (mid == NULL)
		return EINVAL;

	/* It must not be lower than the lower end, nor above the highest clock. */
	low_khz = from->khz;
	if (to->khz < low_khz)
		low_khz = to->khz;
	if (mid->khz < low_khz)
		return EINVAL;
	if (mid->khz > XE_CDCLK_MAX_KHZ)
		return EINVAL;

	/* The middle point (a row of the table). */
	stages[0].khz = mid->khz;
	stages[0].vco_khz = mid->ratio * XE_CD_REFERENCE_KHZ;
	stages[0].ratio = mid->ratio;
	stages[0].waveform = mid->waveform;

	/* The target. */
	stages[1].khz = to->khz;
	stages[1].vco_khz = to->ratio * XE_CD_REFERENCE_KHZ;
	stages[1].ratio = to->ratio;
	stages[1].waveform = to->waveform;

	/* Each step holds the invariants of a step, or the change is refused. */
	if (!xe_cdclk_stage_valid(traits, &stages[0], low_khz))
		return EINVAL;
	if (!xe_cdclk_stage_valid(traits, &stages[1], low_khz))
		return EINVAL;

	/* Succeeded: two steps. */
	*count = 2U;
	return 0;
}

/*
 * Works out the squash word for a waveform; a waveform of zero on a display
 * with the Meteor Lake table is the register's zero.
 *
 * Procedure referenced: Linux 7.2 intel_cdclk.c
 * (dg2_cdclk_squash_program() lines 2037 to 2057).
 */
uint32_t
drv_xe_cdclk_squash_word(
	uint32_t traits,
	unsigned waveform)
{
	/* No squash: the register is zero. */
	if ((traits & XE_DISPLAY_CDCLK_MTL) != 0U && waveform == 0U)
		return 0U;

	/* On, a window of 16, the waveform. */
	return XE_CD_SQUASH_ON | XE_CD_SQUASH_WINDOW_16 | ((uint32_t)waveform & XE_CD_SQUASH_WAVE_MASK);
}

/*
 * Works out the PLL word for a ratio.
 */
uint32_t
drv_xe_cdclk_pll_word(
	uint32_t traits,
	unsigned ratio)
{
	/* The same word on every display version the driver drives. */
	(void)traits;

	/* On, the ratio. */
	return XE_CD_PLL_ON | ((uint32_t)ratio & XE_CD_PLL_RATIO_MASK);
}

/*
 * Reports the control word every step writes.
 *
 * Procedure referenced: Linux 7.2 intel_cdclk.c (bxt_cdclk_ctl() lines
 * 2171 to 2209, skl_cdclk_decimal() lines 1068 to 1072).
 */
uint32_t
drv_xe_cdclk_control_word(
	uint32_t traits,
	uint32_t cdclk_khz)
{
	/* No pipe, divider 1, and the clock's decimal. */
	if ((traits & XE_DISPLAY_CDCLK_MTL) != 0U)
		return XE_CD_CONTROL_PIPE_MASK | xe_cdclk_decimal(cdclk_khz);

	/* The memory bus clock from the PLL; the CD2X clock follows no pipe (all three bits); divider 1. */
	return XE_CD_CONTROL_MDCLK_PLL | XE_CD_CONTROL_PIPE_MASK;
}

/*
 * Decides from the four registers whether changes are allowed.  The traits
 * are kept in the structure: the structure is cleared first, so every start
 * and every read again of the state goes through here.
 */
int
drv_xe_cdclk_check(
	uint32_t traits,
	unsigned version_x100,
	uint32_t straps,
	uint32_t pll,
	uint32_t control,
	uint32_t squash,
	struct xe_cdclk *cdclk)
{
	const struct xe_cdclk_row *row;
	unsigned ratio;

	/* The registers kept for the log, and the clock as they read (also when not allowed). */
	kern_memset(cdclk, 0, sizeof(*cdclk));
	cdclk->traits = traits;
	cdclk->straps = straps;
	cdclk->pll = pll;
	cdclk->control = control;
	cdclk->squash = squash;
	cdclk->cdclk_khz = drv_xe_pipe_cdclk_from(straps, pll, control, squash);
	ratio = (unsigned)(pll & XE_CD_PLL_RATIO_MASK);
	cdclk->ratio = ratio;
	cdclk->vco_khz = ratio * xe_cdclk_reference(straps);
	cdclk->waveform = (unsigned)(squash & XE_CD_SQUASH_WAVE_MASK);

	/* The display is version 20 or 14, and its traits are the version's. */
	if (version_x100 != XE_CD_VERSION_XE2 && version_x100 != XE_CD_VERSION_XE_LPDP)
		return EINVAL;
	if ((version_x100 == XE_CD_VERSION_XE_LPDP) != ((traits & XE_DISPLAY_CDCLK_MTL) != 0U))
		return EINVAL;

	/* The reference is 38.4 MHz. */
	if (xe_cdclk_reference(straps) != XE_CD_REFERENCE_KHZ)
		return EINVAL;

	/* The PLL is on and locked, and no change of its ratio is requested or acknowledged. */
	if ((pll & (XE_CD_PLL_ON | XE_CD_PLL_LOCKED)) != (XE_CD_PLL_ON | XE_CD_PLL_LOCKED))
		return EINVAL;
	if ((pll & (XE_CD_PLL_REQUEST | XE_CD_PLL_ACKNOWLEDGE)) != 0U)
		return EINVAL;

	/* Display 20: the control is the memory bus clock from the PLL and divider 1, whatever pipe the CD2X clock follows. */
	if ((traits & XE_DISPLAY_CDCLK_MTL) == 0U) {
		if ((control & ~XE_CD_CONTROL_PIPE_MASK) != XE_CD_CONTROL_MDCLK_PLL)
			return EINVAL;
	}

	/*
	 * The squash is on in a window of 16, or off (every cycle passes: the
	 * waveform 0xffff on display 20, the waveform 0 of the Meteor Lake
	 * table, whose squash register is zero).  A squash on with no
	 * waveform would stop the clock.
	 */
	if ((squash & XE_CD_SQUASH_ON) == 0U) {
		cdclk->waveform = 0xffffU;
		if ((traits & XE_DISPLAY_CDCLK_MTL) != 0U)
			cdclk->waveform = 0U;
	} else {
		if ((squash & XE_CD_SQUASH_WINDOW_MASK) != XE_CD_SQUASH_WINDOW_16)
			return EINVAL;
		if ((traits & XE_DISPLAY_CDCLK_MTL) != 0U && cdclk->waveform == 0U)
			return EINVAL;
	}

	/* The ratio and the waveform are the pair of a row of the table. */
	row = xe_cdclk_find_wave(traits, ratio, cdclk->waveform);
	if (row == NULL)
		return EINVAL;

	/*
	 * Display 14: the control is no memory bus clock from the PLL, the CD2X
	 * divider is 1 and the decimal is the row's clock; whatever pipe the
	 * CD2X clock follows.
	 *
	 * Procedure referenced: Linux 7.2 intel_cdclk.c (bxt_cdclk_ctl() lines
	 * 2171 to 2209, skl_cdclk_decimal() lines 1068 to 1072).
	 */
	if ((traits & XE_DISPLAY_CDCLK_MTL) != 0U) {
		if ((control & XE_CD_CONTROL_MDCLK_PLL) != 0U)
			return EINVAL;
		if ((control & XE_CD_CONTROL_DIVIDER_MASK) != 0U)
			return EINVAL;
		if ((control & XE_CD_CONTROL_DECIMAL_MASK) != xe_cdclk_decimal(row->khz))
			return EINVAL;
	}

	/* Succeeded: the state is the row's. */
	cdclk->legal = 1U;
	cdclk->base_khz = row->khz;
	cdclk->cdclk_khz = row->khz;
	return 0;
}

/*
 * Decides whether the memory bus clock ratio in the registers is the one
 * a clock calls for: the bus's translation throttle is the ratio less one
 * (not checked on display 14), and every powered slice's tracker is the
 * tracker for the ratio and the join.
 *
 * Procedure referenced: Linux 7.2 skl_watermark.c
 * (intel_dbuf_mdclk_cdclk_ratio_update() lines 3484 to 3510).
 */
int
drv_xe_cdclk_check_ratio(
	uint32_t traits,
	uint32_t mbus,
	const uint32_t *dbuf,
	uint32_t vco_khz,
	uint32_t cdclk_khz)
{
	unsigned ratio;
	unsigned joined;
	unsigned tracker;
	unsigned index;
	uint32_t field;

	/* The ratio, and whether the bus is joined. */
	ratio = drv_xe_cdclk_ratio(traits, vco_khz, cdclk_khz);
	if (ratio == 0U)
		return EINVAL;
	joined = 0U;
	if ((mbus & XE_CD_MBUS_JOIN) != 0U)
		joined = 1U;

	/* The bus's translation throttle (the memory bus clock is the CD2X clock on display 14: no throttle). */
	field = (mbus & XE_CD_MBUS_THROTTLE_MASK) >> XE_CD_MBUS_THROTTLE_SHIFT;
	if ((traits & XE_DISPLAY_CDCLK_MTL) == 0U && field != ratio - 1U)
		return EINVAL;

	/* The tracker of each slice that is powered. */
	tracker = drv_xe_cdclk_tracker(traits, ratio, joined);
	for (index = 0U; index < XE_CD_DBUF_SLICES; index++) {
		if ((dbuf[index] & XE_CD_DBUF_STATE) == 0U)
			continue;
		field = (dbuf[index] & XE_CD_DBUF_TRACKER_MASK) >> XE_CD_DBUF_TRACKER_SHIFT;
		if (field != tracker)
			return EINVAL;
	}

	/* Succeeded: the ratio fits. */
	return 0;
}

/*
 * Reports the highest clock a plan may count on.
 */
uint32_t
drv_xe_cdclk_ceiling(
	const struct xe_cdclk *cdclk)
{
	/* Rises allowed: the highest row. */
	if (cdclk->legal != 0U && cdclk->rise_off == 0U)
		return XE_CDCLK_MAX_KHZ;

	/* Not allowed: the clock as it is. */
	return cdclk->cdclk_khz;
}

/* Counts the set bits of a value. */
static unsigned
xe_cdclk_popcount(
	unsigned value)
{
	unsigned count;

	/* One bit at a time. */
	count = 0U;
	while (value != 0U) {
		count += value & 1U;
		value >>= 1U;
	}

	/* Succeeded: the count. */
	return count;
}

/* Reports the table of a display's traits and how many rows it has. */
static const struct xe_cdclk_row *
xe_cdclk_rows(
	uint32_t traits,
	unsigned *count)
{
	/* The Meteor Lake table. */
	if ((traits & XE_DISPLAY_CDCLK_MTL) != 0U) {
		*count = (unsigned)(sizeof(xe_cdclk_table_mtl) / sizeof(xe_cdclk_table_mtl[0]));
		return xe_cdclk_table_mtl;
	}

	/* The table of display 20. */
	*count = (unsigned)(sizeof(xe_cdclk_table_xe2) / sizeof(xe_cdclk_table_xe2[0]));
	return xe_cdclk_table_xe2;
}

/* Counts the cycles of a waveform that pass: a waveform of zero passes all sixteen. */
static unsigned
xe_cdclk_cycles(
	unsigned waveform)
{
	/* Zero is no squash. */
	if (waveform == 0U)
		return 16U;

	/* Succeeded: the set bits. */
	return xe_cdclk_popcount(waveform);
}

/* Works out the decimal of the control word: the clock above 1 MHz in half MHz, rounded to the nearest. */
static uint32_t
xe_cdclk_decimal(
	uint32_t cdclk_khz)
{
	/* A clock under 1 MHz has no decimal. */
	if (cdclk_khz < 1000U)
		return 0U;

	/* Succeeded: rounded to the nearest. */
	return ((cdclk_khz - 1000U + 250U) / 500U) & XE_CD_CONTROL_DECIMAL_MASK;
}

/* Reports the display version, times 100, of a display's traits (the start passed the version gate with them). */
static unsigned
xe_cdclk_version(
	uint32_t traits)
{
	/* Display 14. */
	if ((traits & XE_DISPLAY_CDCLK_MTL) != 0U)
		return XE_CD_VERSION_XE_LPDP;

	/* Display 20. */
	return XE_CD_VERSION_XE2;
}

/* Finds the row of a clock, or NULL. */
static const struct xe_cdclk_row *
xe_cdclk_find(
	uint32_t traits,
	uint32_t khz)
{
	const struct xe_cdclk_row *rows;
	unsigned count;
	unsigned index;

	/* The row whose clock is the given one. */
	rows = xe_cdclk_rows(traits, &count);
	for (index = 0U; index < count; index++) {
		if (rows[index].khz == khz)
			return &rows[index];
	}

	/* No such row. */
	return NULL;
}

/* Finds the row of a PLL ratio and a waveform, or NULL. */
static const struct xe_cdclk_row *
xe_cdclk_find_wave(
	uint32_t traits,
	unsigned ratio,
	unsigned waveform)
{
	const struct xe_cdclk_row *rows;
	unsigned count;
	unsigned index;

	/* The row with both. */
	rows = xe_cdclk_rows(traits, &count);
	for (index = 0U; index < count; index++) {
		if (rows[index].ratio != ratio)
			continue;
		if (rows[index].waveform != waveform)
			continue;
		return &rows[index];
	}

	/* No such row. */
	return NULL;
}

/* Reports the reference the straps name in kHz: 19.2 or 38.4 MHz, else 24. */
static uint32_t
xe_cdclk_reference(
	uint32_t straps)
{
	/* The field's value. */
	switch ((straps & XE_CD_STRAPS_REFERENCE_MASK) >> XE_CD_STRAPS_REFERENCE_SHIFT) {
	case 1U:
		return 19200U;
	case 2U:
		return 38400U;
	default:
		return 24000U;
	}
}

/*
 * Raises the power demand's voltage and CD clock to at least the given
 * ones (exact: sets them, to fall), and waits for the PUnit.  Nothing is
 * written when the words already hold them, nor when the previous request
 * was not answered.  Returns 0, or ETIMEDOUT.
 */
static int
xe_cdclk_demand(
	struct xe_de *de,
	unsigned voltage,
	uint32_t mhz,
	int exact)
{
	uint32_t word0;
	uint32_t word1;
	uint32_t new0;
	uint32_t new1;
	uint32_t held_voltage;
	uint32_t held_mhz;
	uint32_t last;
	int error;

	/* The words as they are. */
	word0 = drv_xe_de_read(de, XE_CD_PMDEMAND_WORD0);
	word1 = drv_xe_de_read(de, XE_CD_PMDEMAND_WORD1) & ~XE_CD_PMDEMAND_ENABLE;

	/* The fields they hold. */
	held_voltage = (word0 & XE_CD_PMDEMAND_VOLTAGE_MASK) >> XE_CD_PMDEMAND_VOLTAGE_SHIFT;
	held_mhz = (word1 & XE_CD_PMDEMAND_CDCLK_MASK) >> XE_CD_PMDEMAND_CDCLK_SHIFT;

	/* A rise keeps what is higher already. */
	if (exact == 0) {
		if (held_voltage > voltage)
			voltage = held_voltage;
		if (held_mhz > mhz)
			mhz = held_mhz;
	}

	/* The words with the two fields. */
	new0 = (word0 & ~XE_CD_PMDEMAND_VOLTAGE_MASK) | (voltage << XE_CD_PMDEMAND_VOLTAGE_SHIFT);
	new1 = (word1 & ~XE_CD_PMDEMAND_CDCLK_MASK) | (mhz << XE_CD_PMDEMAND_CDCLK_SHIFT);

	/* Nothing to ask when nothing changes. */
	if (new0 == word0 && new1 == word1)
		return 0;

	/* The previous request answered first; nothing is written when it was not. */
	error = drv_xe_cdclk_demand_idle(de);
	if (error != 0)
		return ETIMEDOUT;

	/* The request, and the PUnit's answer. */
	drv_xe_de_write(de, XE_CD_PMDEMAND_WORD0, new0);
	drv_xe_de_write(de, XE_CD_PMDEMAND_WORD1, new1 | XE_CD_PMDEMAND_ENABLE);
	error = drv_xe_de_wait(de, XE_CD_PMDEMAND_WORD1, XE_CD_PMDEMAND_ENABLE, 0U, XE_CD_PMDEMAND_US, &last);
	if (error != 0) {
		kern_logf("xe: cdclk: the PUnit did not answer the power demand (0x%08x 0x%08x)\n", (unsigned)new0, (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the PUnit grants it. */
	return 0;
}

/*
 * Writes the memory bus clock ratio for a clock: the bus's translation
 * throttle (display 20 only) and each display buffer slice's tracker, the
 * tracker doubled while the bus is joined.  The join is read now so that the
 * pipe split (pipe.c) and this agree.
 *
 * Procedure referenced: Linux 7.2 skl_watermark.c
 * (intel_dbuf_mdclk_cdclk_ratio_update() lines 3484 to 3510).
 */
static void
xe_cdclk_ratio_program(
	struct xe_de *de,
	uint32_t traits,
	uint32_t vco_khz,
	uint32_t cdclk_khz)
{
	static const uint32_t slices[XE_CD_DBUF_SLICES] = { 0x45008U, 0x44fe8U, 0x44300U, 0x44304U };
	uint32_t mbus;
	unsigned ratio;
	unsigned joined;
	unsigned tracker;
	unsigned index;

	/* The ratio, and whether the bus is joined. */
	ratio = drv_xe_cdclk_ratio(traits, vco_khz, cdclk_khz);
	mbus = drv_xe_de_read(de, XE_CD_MBUS_CONTROL);
	joined = 0U;
	if ((mbus & XE_CD_MBUS_JOIN) != 0U)
		joined = 1U;

	/* The bus's translation throttle; on display 14 the memory bus clock is the CD2X clock and the throttle is not written. */
	if ((traits & XE_DISPLAY_CDCLK_MTL) == 0U)
		(void)drv_xe_de_rmw(de, XE_CD_MBUS_CONTROL, XE_CD_MBUS_THROTTLE_MASK, (uint32_t)(ratio - 1U) << XE_CD_MBUS_THROTTLE_SHIFT);

	/* Each slice's tracker. */
	tracker = drv_xe_cdclk_tracker(traits, ratio, joined);
	for (index = 0U; index < XE_CD_DBUF_SLICES; index++)
		(void)drv_xe_de_rmw(de, slices[index], XE_CD_DBUF_TRACKER_MASK, (uint32_t)tracker << XE_CD_DBUF_TRACKER_SHIFT);
}

/*
 * Changes the PLL's ratio in place: the new ratio with the PLL on, the
 * change request, the PLL's lock and acknowledge, the request taken
 * back.  The request is taken back also when the PLL does not answer.
 * Returns 0, or ETIMEDOUT.
 */
static int
xe_cdclk_crawl(
	struct xe_de *de,
	uint32_t traits,
	unsigned ratio)
{
	uint32_t word;
	uint32_t last;
	int error;

	/* The new ratio, then the request. */
	word = drv_xe_cdclk_pll_word(traits, ratio);
	drv_xe_de_write(de, XE_CD_PLL, word);
	drv_xe_de_write(de, XE_CD_PLL, word | XE_CD_PLL_REQUEST);

	/* The PLL's answer. */
	error = drv_xe_de_wait(de, XE_CD_PLL, XE_CD_PLL_LOCKED | XE_CD_PLL_ACKNOWLEDGE, XE_CD_PLL_LOCKED | XE_CD_PLL_ACKNOWLEDGE, XE_CD_CRAWL_US, &last);

	/* The request taken back, answered or not. */
	drv_xe_de_write(de, XE_CD_PLL, word);
	if (error != 0) {
		kern_logf("xe: cdclk: the PLL did not acknowledge a crawl to ratio %u (0x%08x)\n", ratio, (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the PLL runs at the new ratio. */
	return 0;
}

/*
 * Runs one step: the crawl when the PLL differs, then the squash word, then
 * the control word.  The state follows the step.  Returns 0, or ETIMEDOUT
 * with the squash and the control not written.
 */
static int
xe_cdclk_stage_run(
	struct xe_de *de,
	struct xe_cdclk *cdclk,
	const struct xe_cdclk_stage *stage)
{
	int error;

	/* The PLL crawls when its ratio differs. */
	if (stage->ratio != cdclk->ratio) {
		error = xe_cdclk_crawl(de, cdclk->traits, stage->ratio);
		if (error != 0)
			return error;
	}

	/* The waveform, then the control. */
	drv_xe_de_write(de, XE_CD_SQUASH, drv_xe_cdclk_squash_word(cdclk->traits, stage->waveform));
	drv_xe_de_write(de, XE_CD_CONTROL, drv_xe_cdclk_control_word(cdclk->traits, stage->khz));

	/* Succeeded: the clock is the step's. */
	cdclk->cdclk_khz = stage->khz;
	cdclk->vco_khz = stage->vco_khz;
	cdclk->ratio = stage->ratio;
	cdclk->waveform = stage->waveform;
	return 0;
}

/*
 * Reads the registers again (after a step failed, or after the CD clock was
 * started): the clock they hold, and changes off when they are no state of
 * the table.  What the start decided is kept: the base, the rises stopped,
 * and the raw values of the power demand, the memory bus and the display
 * buffer slices.
 */
static void
xe_cdclk_reread(
	struct xe_de *de,
	struct xe_cdclk *cdclk)
{
	uint32_t demand[2];
	uint32_t mbus;
	uint32_t dbuf[XE_CD_DBUF_SLICES];
	uint32_t base_khz;
	uint32_t base_mhz;
	unsigned base_voltage;
	unsigned rise_off;
	uint32_t straps;
	uint32_t pll;
	uint32_t control;
	uint32_t squash;
	unsigned index;
	int error;

	/* The registers as they are. */
	straps = drv_xe_de_read(de, XE_CD_STRAPS);
	pll = drv_xe_de_read(de, XE_CD_PLL);
	control = drv_xe_de_read(de, XE_CD_CONTROL);
	squash = drv_xe_de_read(de, XE_CD_SQUASH);

	/* What they describe; what the start decided (the firmware's clock, demand and raw values, the rises stopped) is kept. */
	base_khz = cdclk->base_khz;
	base_mhz = cdclk->base_mhz;
	base_voltage = cdclk->base_voltage;
	rise_off = cdclk->rise_off;
	demand[0] = cdclk->demand[0];
	demand[1] = cdclk->demand[1];
	mbus = cdclk->mbus;
	for (index = 0U; index < XE_CD_DBUF_SLICES; index++)
		dbuf[index] = cdclk->dbuf[index];
	error = drv_xe_cdclk_check(cdclk->traits, xe_cdclk_version(cdclk->traits), straps, pll, control, squash, cdclk);
	cdclk->base_khz = base_khz;
	cdclk->base_mhz = base_mhz;
	cdclk->base_voltage = base_voltage;
	cdclk->rise_off = rise_off;
	cdclk->demand[0] = demand[0];
	cdclk->demand[1] = demand[1];
	cdclk->mbus = mbus;
	for (index = 0U; index < XE_CD_DBUF_SLICES; index++)
		cdclk->dbuf[index] = dbuf[index];

	/* A state the table does not describe: changes off. */
	if (error != 0)
		kern_logf("xe: cdclk: the registers read again hold no state of the table (clock %u kHz): changes off\n", (unsigned)cdclk->cdclk_khz);
}

/*
 * Reads the registers after a failed step and brings what follows the
 * clock to the clock they hold: when they are a state of the table, the
 * memory bus clock ratio and the audio clock's time stamp for it; when
 * they are not, changes off and nothing written.  No rise again this boot
 * in both.
 */
static void
xe_cdclk_recover(
	struct xe_de *de,
	struct xe_cdclk *cdclk)
{
	/* The clock the registers hold. */
	xe_cdclk_reread(de, cdclk);

	/* No rise again, also when the registers are no state of the table. */
	cdclk->rise_off = 1U;

	/* No state of the table: nothing to bring along. */
	if (cdclk->legal == 0U)
		return;

	/* The ratio and the stamp for that clock. */
	xe_cdclk_ratio_program(de, cdclk->traits, cdclk->vco_khz, cdclk->cdclk_khz);
	xe_cdclk_audio_post(de, cdclk->cdclk_khz);
}

/*
 * Turns the audio clock's time stamp off before the CD clock moves
 * (Linux intel_audio_cdclk_change_pre()): the enable bit of the M word.
 */
static void
xe_cdclk_audio_pre(
	struct xe_de *de)
{
	/* The enable bit off; the other bits kept. */
	(void)drv_xe_de_rmw(de, XE_CD_AUD_TS_M, XE_CD_AUD_TS_M_EN, 0U);
}

/*
 * Writes the audio clock's time stamp for a CD clock (Linux
 * intel_audio_cdclk_change_post()): N is the clock over 400 kHz (the
 * clock times 60 over 24 MHz), M is 60 with the enable bit.
 */
static void
xe_cdclk_audio_post(
	struct xe_de *de,
	uint32_t cdclk_khz)
{
	/* N, then M with the enable bit on. */
	drv_xe_de_write(de, XE_CD_AUD_TS_N, cdclk_khz / XE_CD_AUD_TS_KHZ_PER_N);
	drv_xe_de_write(de, XE_CD_AUD_TS_M, XE_CD_AUD_TS_M_EN | XE_CD_AUD_TS_M_VALUE);
}

/*
 * Reports nonzero when a step is one the driver may take: a row of the
 * table with that clock, not below the lower end of the change and not
 * above the highest clock.
 */
static int
xe_cdclk_stage_valid(
	uint32_t traits,
	const struct xe_cdclk_stage *stage,
	uint32_t low_khz)
{
	const struct xe_cdclk_row *row;

	/* Not below the lower end, nor above the highest clock. */
	if (stage->khz < low_khz)
		return 0;
	if (stage->khz > XE_CDCLK_MAX_KHZ)
		return 0;

	/* A row of the table, with the same clock. */
	row = xe_cdclk_find_wave(traits, stage->ratio, stage->waveform);
	if (row == NULL)
		return 0;
	if (row->khz != stage->khz)
		return 0;

	/* Succeeded: the PLL of the step is the row's. */
	if (stage->vco_khz != row->ratio * XE_CD_REFERENCE_KHZ)
		return 0;
	return 1;
}

/*
 * ==== The display core's sleep (cdclk.h) ====
 */

/*
 * Stops the CD clock for the display core's power down.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c (bxt_cdclk_uninit_hw(),
 * _bxt_set_cdclk(), icl_cdclk_pll_disable(), pll_enable_wa_needed(),
 * bxt_cdclk_ctl()) and intel_pmdemand.c (intel_pmdemand_atomic_check()).
 * Linux turns the clock off with the control word of the 38.4 MHz
 * reference and no PLL; with the divider 1, the memory bus clock from the
 * PLL and no pipe that word is the one every step of a change writes on
 * display 20.  On display 14 the word carries the decimal of the 19.2 MHz
 * bypass, and the power demand's MHz is the table's lowest clock (173).
 *
 * Procedure referenced: Linux 7.2 intel_cdclk.c (bxt_cdclk_ctl() lines
 * 2171 to 2209, skl_cdclk_decimal() lines 1068 to 1072).
 */
int
drv_xe_cdclk_off(
	struct xe_de *de,
	struct xe_cdclk *cdclk)
{
	uint32_t before0;
	uint32_t before1;
	uint32_t pll;
	uint32_t last;
	uint32_t lowest_khz;
	unsigned rows;
	int stuck;
	int error;

	/* The squash off first while the PLL runs. */
	pll = drv_xe_de_read(de, XE_CD_PLL);
	if ((pll & XE_CD_PLL_ON) != 0U)
		drv_xe_de_write(de, XE_CD_SQUASH, 0U);

	/* The PLL off, and its lock's clear waited for; a time out is a line and the rest is done. */
	(void)drv_xe_de_rmw(de, XE_CD_PLL, XE_CD_PLL_ON, 0U);
	stuck = 0;
	error = drv_xe_de_wait(de, XE_CD_PLL, XE_CD_PLL_LOCKED, 0U, XE_CD_PLL_LOCK_US, &last);
	if (error != 0) {
		kern_logf("xe: cdclk: the PLL's lock did not clear (0x%08x)\n", (unsigned)last);
		stuck = 1;
	}

	/* The control word of the bypass. */
	drv_xe_de_write(de, XE_CD_CONTROL, drv_xe_cdclk_control_word(cdclk->traits, XE_CD_BYPASS_KHZ));

	/* The power demand for the clock that is stopped: voltage 0 and the table's lowest clock; not while the PLL may still run. */
	if (cdclk->legal != 0U) {
		lowest_khz = xe_cdclk_rows(cdclk->traits, &rows)[0].khz;
		before0 = drv_xe_de_read(de, XE_CD_PMDEMAND_WORD0);
		before1 = drv_xe_de_read(de, XE_CD_PMDEMAND_WORD1);
		if (stuck != 0) {
			kern_logf("xe: cdclk: the power demand stays 0x%08x 0x%08x (the PLL's lock did not clear)\n", (unsigned)before0, (unsigned)before1);
		} else {
			error = xe_cdclk_demand(de, drv_xe_cdclk_voltage(cdclk->traits, lowest_khz), drv_xe_cdclk_demand_mhz(cdclk->traits, lowest_khz), 1);

			/* A demand that was not answered is for everyone; the lowering only for a reader of the diagnostics. */
			if (error != 0) {
				kern_logf("xe: cdclk: the power demand 0x%08x 0x%08x lowered to 0x%08x 0x%08x for the stopped CD clock%s\n",
				    (unsigned)before0,
				    (unsigned)before1,
				    (unsigned)drv_xe_de_read(de, XE_CD_PMDEMAND_WORD0),
				    (unsigned)drv_xe_de_read(de, XE_CD_PMDEMAND_WORD1),
				    error != 0 ? " (not answered: left)" : "");
			} else {
				kern_logf_debug(KERN_LOG_CLASS_XE,
						"xe: cdclk: the power demand 0x%08x 0x%08x lowered to 0x%08x 0x%08x for the stopped CD clock%s\n",
						(unsigned)before0,
						(unsigned)before1,
						(unsigned)drv_xe_de_read(de, XE_CD_PMDEMAND_WORD0),
						(unsigned)drv_xe_de_read(de, XE_CD_PMDEMAND_WORD1),
						error != 0 ? " (not answered: left)" : "");
			}
		}
	}

	/* The clock is stopped; what the start decided is kept. */
	cdclk->cdclk_khz = 0U;
	if (stuck != 0)
		return ETIMEDOUT;
	return 0;
}

/*
 * Starts the CD clock for the display core's power up.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c (bxt_cdclk_init_hw(),
 * _bxt_set_cdclk(), icl_cdclk_pll_enable()).
 */
int
drv_xe_cdclk_on(
	struct xe_de *de,
	struct xe_cdclk *cdclk)
{
	const struct xe_cdclk_row *row;
	int error;

	/* The clock was not stopped: it runs, and the PLL is not written. */
	if (cdclk->cdclk_khz != 0U)
		return 0;

	/* A state the table does not describe: the firmware's state is put back. */
	if (cdclk->legal == 0U)
		return xe_cdclk_on_firmware(de, cdclk);

	/* The structure at the table's lowest row first (a change from nothing is refused). */
	row = drv_xe_cdclk_row(cdclk->traits, 0U);
	cdclk->cdclk_khz = row->khz;
	cdclk->ratio = row->ratio;
	cdclk->waveform = row->waveform;
	cdclk->vco_khz = row->ratio * XE_CD_REFERENCE_KHZ;

	/* The PLL at that row's ratio; a PLL that does not lock stops the start. */
	error = xe_cdclk_pll_start(de, cdclk->traits, row->ratio);
	if (error != 0) {
		cdclk->legal = 0U;
		return ETIMEDOUT;
	}

	/* The squash, the control and the memory bus clock ratio of the row (the bus is not joined yet). */
	drv_xe_de_write(de, XE_CD_SQUASH, drv_xe_cdclk_squash_word(cdclk->traits, row->waveform));
	drv_xe_de_write(de, XE_CD_CONTROL, drv_xe_cdclk_control_word(cdclk->traits, row->khz));
	xe_cdclk_ratio_program(de, cdclk->traits, cdclk->vco_khz, cdclk->cdclk_khz);

	/* The registers read again: the start must be the row; the base, the raw values and the stopped rises are kept. */
	xe_cdclk_reread(de, cdclk);
	if (cdclk->legal == 0U)
		return ETIMEDOUT;

	/* The power demand back to what the firmware left (the higher of that and what it holds). */
	error = xe_cdclk_demand(de, cdclk->base_voltage, cdclk->base_mhz, 0);
	if (error != 0) {
		cdclk->rise_off = 1U;
		return ETIMEDOUT;
	}

	/* Succeeded: the lowest row runs; the rise to the base is the caller's. */
	return 0;
}

/*
 * Writes the memory bus clock ratio again for the present clock.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (intel_dbuf_mdclk_cdclk_ratio_update(), intel_dbuf_mbus_pre_ddb_update()).
 */
void
drv_xe_cdclk_ratio_update(
	struct xe_de *de,
	const struct xe_cdclk *cdclk)
{
	/*
	 * A state the table does not describe keeps the firmware's ratio (the
	 * raw values the start of the clock wrote back), and no clock has no ratio.
	 */
	if (cdclk->legal == 0U || cdclk->cdclk_khz == 0U || drv_xe_cdclk_ratio(cdclk->traits, cdclk->vco_khz, cdclk->cdclk_khz) == 0U)
		return;

	/* The throttle and the trackers for the present clock; the join is read now. */
	xe_cdclk_ratio_program(de, cdclk->traits, cdclk->vco_khz, cdclk->cdclk_khz);
}

/* Reports the index of a clock's row in the table, or the table's count when there is none. */
unsigned
drv_xe_cdclk_row_of(
	uint32_t traits,
	uint32_t khz)
{
	const struct xe_cdclk_row *rows;
	unsigned count;
	unsigned index;

	/* The row of that clock. */
	rows = xe_cdclk_rows(traits, &count);
	for (index = 0U; index < count; index++) {
		if (rows[index].khz == khz)
			return index;
	}

	/* No such row. */
	return count;
}

/*
 * Writes the PLL's ratio, then the ratio with the PLL on, and waits for the
 * lock (1 ms).  Returns 0, or ETIMEDOUT (a line).
 */
static int
xe_cdclk_pll_start(
	struct xe_de *de,
	uint32_t traits,
	unsigned ratio)
{
	uint32_t last;
	int error;

	/* The ratio, then the ratio with the enable. */
	drv_xe_de_write(de, XE_CD_PLL, (uint32_t)ratio & XE_CD_PLL_RATIO_MASK);
	drv_xe_de_write(de, XE_CD_PLL, drv_xe_cdclk_pll_word(traits, ratio));

	/* The lock. */
	error = drv_xe_de_wait(de, XE_CD_PLL, XE_CD_PLL_LOCKED, XE_CD_PLL_LOCKED, XE_CD_PLL_LOCK_US, &last);
	if (error != 0) {
		kern_logf("xe: cdclk: the PLL did not lock at ratio %u (0x%08x)\n", ratio, (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the PLL runs. */
	return 0;
}

/*
 * Writes the power demand's two words as the firmware left them: the first
 * (the voltage) first, the request in the second, the answer waited for
 * (the previous request's answer waited for before).  Returns 0, or
 * ETIMEDOUT.
 */
static int
xe_cdclk_demand_words(
	struct xe_de *de,
	uint32_t word0,
	uint32_t word1)
{
	uint32_t last;
	int error;

	/* The previous request answered first; nothing is written when it was not. */
	error = drv_xe_cdclk_demand_idle(de);
	if (error != 0)
		return ETIMEDOUT;

	/* The words, and the PUnit's answer. */
	drv_xe_de_write(de, XE_CD_PMDEMAND_WORD0, word0);
	drv_xe_de_write(de, XE_CD_PMDEMAND_WORD1, word1 | XE_CD_PMDEMAND_ENABLE);
	error = drv_xe_de_wait(de, XE_CD_PMDEMAND_WORD1, XE_CD_PMDEMAND_ENABLE, 0U, XE_CD_PMDEMAND_US, &last);
	if (error != 0) {
		kern_logf("xe: cdclk: the PUnit did not answer the power demand (0x%08x 0x%08x)\n", (unsigned)word0, (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the PUnit grants it. */
	return 0;
}

/*
 * Starts the CD clock in a state the table does not describe by writing the
 * firmware's state back from the raw values: the power demand first, the
 * squash off, the PLL (when the firmware had it on), the squash and the
 * control, the memory bus throttle and the display buffer slices' trackers.
 * legal stays 0.  A power demand that is not answered is a line and the rest
 * is done, with ETIMEDOUT and no rise again; a PLL that does not lock stops
 * the start with ETIMEDOUT.
 */
static int
xe_cdclk_on_firmware(
	struct xe_de *de,
	struct xe_cdclk *cdclk)
{
	static const uint32_t slices[XE_CD_DBUF_SLICES] = { 0x45008U, 0x44fe8U, 0x44300U, 0x44304U };
	unsigned index;
	int result;
	int error;

	/* The clock the raw registers describe (also the clock the structure reported before the clock stopped). */
	cdclk->cdclk_khz = drv_xe_pipe_cdclk_from(cdclk->straps, cdclk->pll, cdclk->control, cdclk->squash);

	/* The power demand, the voltage first. */
	result = 0;
	error = xe_cdclk_demand_words(de, cdclk->demand[0], cdclk->demand[1] & ~XE_CD_PMDEMAND_ENABLE);
	if (error != 0) {
		cdclk->rise_off = 1U;
		result = ETIMEDOUT;
	}

	/* The squash off and the PLL on again at the firmware's ratio. */
	drv_xe_de_write(de, XE_CD_SQUASH, 0U);
	if ((cdclk->pll & XE_CD_PLL_ON) != 0U) {
		error = xe_cdclk_pll_start(de, cdclk->traits, (unsigned)(cdclk->pll & XE_CD_PLL_RATIO_MASK));
		if (error != 0)
			return ETIMEDOUT;
	}

	/* The firmware's squash and control. */
	drv_xe_de_write(de, XE_CD_SQUASH, cdclk->squash);
	drv_xe_de_write(de, XE_CD_CONTROL, cdclk->control);

	/* The firmware's memory bus throttle and trackers. */
	(void)drv_xe_de_rmw(de, XE_CD_MBUS_CONTROL, XE_CD_MBUS_THROTTLE_MASK, cdclk->mbus & XE_CD_MBUS_THROTTLE_MASK);
	for (index = 0U; index < XE_CD_DBUF_SLICES; index++)
		(void)drv_xe_de_rmw(de, slices[index], XE_CD_DBUF_TRACKER_MASK, cdclk->dbuf[index] & XE_CD_DBUF_TRACKER_MASK);

	/* Succeeded (or the power demand was not answered). */
	return result;
}
