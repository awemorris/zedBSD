/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CD clock of display 20 and 14 and how the driver changes it without
 * stopping a pipe (cdclk.c).
 *
 * The CD clock is the clock every pipe, plane and the display buffer run
 * from.  A plane that is scaled down reads its source faster than it
 * scans out, so the bound on a shrunk picture is this clock: the firmware
 * leaves 360 MHz, the part runs up to 652.8 MHz.
 *
 * Display 20 makes the clock from a PLL (the "vco", a ratio of the 38.4
 * MHz reference) and a squash waveform that lets only some of the PLL's
 * sixteen cycles through.  The driver moves between the table's rows and
 * nothing else:
 *
 *   squash  the PLL stays, the waveform changes (one register write);
 *   crawl   the PLL's ratio changes in place while the pipes run (the PLL
 *           is never switched off, the divider of the CD2X clock never
 *           changes);
 *   both    a change of both goes through a middle point (Linux's rule:
 *           when the new waveform lets more cycles through, squash at the
 *           old PLL first, otherwise crawl to the new PLL first with the
 *           old waveform).  A middle point that is not a row of the table,
 *           is below both ends or is above the highest clock refuses the
 *           change.
 *
 * The PCODE mailbox is not used (display 14 and later tell the PUnit
 * through the power demand's words instead); the display buffer's memory
 * bus clock ratio follows the CD clock (display 20).
 *
 * Nothing here decides when to change the clock.  The caller serializes
 * (the overlay's lock, or the display gate while the panel is held for a
 * sleep and the overlay has yielded) and calls drv_xe_cdclk_set() with a
 * row of the table; the arithmetic (the table, the stages, the words) is host-tested
 * and the sequences are host-tested over a stand-in register file.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_CDCLK_H
#define DRIVERS_GPU_XE_DISPLAY_CDCLK_H

#include <stdint.h>

struct xe_de;

/* The highest CD clock of display 20 in kHz: the table's last row. */
#define XE_CDCLK_MAX_KHZ		652800U

/* The most stages a change takes: the middle point and the target. */
#define XE_CDCLK_STAGES_MAX		2U

/*
 * One CD clock the driver can set: the clock in kHz, the PLL ratio (the
 * PLL runs at ratio times 38.4 MHz) and the squash waveform (the clock is
 * the PLL times the waveform's set bits over 32).
 */
struct xe_cdclk_row {
	uint32_t khz;
	unsigned ratio;
	unsigned waveform;
};

/*
 * One register step of a change: the clock, PLL and waveform the registers
 * hold after it.
 */
struct xe_cdclk_stage {
	uint32_t khz;
	uint32_t vco_khz;
	unsigned ratio;
	unsigned waveform;
};

/*
 * What the driver knows of the CD clock: whether the state is one the
 * table describes (legal: the clock may fall back to the firmware's), whether
 * rises are stopped (rise_off, after the PUnit or the PLL failed to answer,
 * and also when a read again after a failed PLL step found a state the
 * table does not describe), what the firmware left (the lowest the clock
 * may go to, and the power demand's voltage and MHz the driver never
 * lowers under, except from drv_xe_cdclk_off() to drv_xe_cdclk_on() while
 * the clock is stopped) and what the registers hold now.  The raw
 * registers of the start are kept for the log and for putting the
 * firmware's state back when changes are off: the CD clock's four, the
 * power demand's two request words (demand), the memory bus control
 * (mbus) and the four display buffer slices' controls (dbuf).  The raw
 * values are read by drv_xe_cdclk_init() right after the state is
 * decided, before any early return, and every later read of the state
 * (drv_xe_cdclk_on() and the read again after a failed step) keeps them.
 * One instance lives in the display engine's state; only the caller that
 * serializes changes writes it.
 */
struct xe_cdclk {
	/* The display version's differences from display 20 (XE_DISPLAY_* bits), from the view drv_xe_cdclk_init() was given. */
	uint32_t traits;
	unsigned legal;
	unsigned rise_off;
	uint32_t base_khz;
	unsigned base_voltage;
	uint32_t base_mhz;
	uint32_t cdclk_khz;
	uint32_t vco_khz;
	unsigned ratio;
	unsigned waveform;
	uint32_t straps;
	uint32_t pll;
	uint32_t control;
	uint32_t squash;
	uint32_t demand[2];
	uint32_t mbus;
	uint32_t dbuf[4];
};

/*
 * ==== The hardware (the overlay's lock is held, or the display gate while
 *      the panel is held for a sleep) ====
 */

/*
 * Reads the CD clock's registers, decides whether a change is allowed (the
 * display is version 20 or 14 and the state is one the table describes: no change
 * of the PLL pending, the memory bus clock ratio the one the clock calls
 * for, no power demand in flight), keeps the power demand the firmware
 * left, and logs the raw values.  Writes nothing.  Returns 0 when changes
 * are allowed, or EINVAL (changes off; the present clock is still
 * reported).
 */
int
drv_xe_cdclk_init(
	struct xe_de *de,
	unsigned version_x100,
	struct xe_cdclk *cdclk);

/*
 * Waits until the PUnit has answered the last power demand and none is in
 * flight (each up to 10 ms).  Returns 0, or ETIMEDOUT.
 */
int
drv_xe_cdclk_demand_idle(
	struct xe_de *de);

/*
 * Sets the CD clock to a row of the table: holds the DC states off, tells
 * the PUnit (the larger of the old and new demand first, the new one after
 * a fall), changes the clock by squash, crawl or both, and moves the
 * memory bus clock ratio (after a rise, before a fall).  Nothing is
 * written when the target is the present clock.  Returns 0, EINVAL (the
 * state is not usable, the target is not a row, or a rise after rises were
 * stopped), or ETIMEDOUT (the PUnit or the PLL did not answer: no rise
 * again this boot; after a PLL failure the state is read again and the ratio
 * and audio stamp are written for the clock the registers hold).  The audio
 * clock's time stamp is turned off while the clock moves and written for
 * the new one.
 */
int
drv_xe_cdclk_set(
	struct xe_de *de,
	struct xe_cdclk *cdclk,
	uint32_t target_khz);

/*
 * Stops the CD clock for the display core's power down (after the display
 * buffer slices are off): the squash off while the PLL runs, the PLL off
 * and its lock's clear waited for (1 ms), the control word of the bypass
 * (the 38.4 MHz reference, no PLL), and, when legal, the power demand's
 * voltage and CD clock MHz lowered to the table's lowest row (voltage 0,
 * the table's lowest clock; the previous request's answer waited for first, the other
 * fields kept, a line before and after).  When the PLL's lock did not
 * clear in time the power demand is not lowered (a line) and the rest is
 * still done.  A power demand that is not answered is a line only.
 * cdclk_khz becomes 0; base_khz, base_voltage, base_mhz, rise_off, legal
 * and the raw values are kept.
 *
 * Preconditions: the caller holds the display gate; no pipe runs.
 *
 * Returns 0, or ETIMEDOUT when the PLL's lock did not clear (every step
 * done all the same; drv_xe_cdclk_on() may write the PLL again).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c (intel_cdclk_uninit_hw(),
 * icl_cdclk_pll_disable(), bxt_cdclk_ctl()) and intel_pmdemand.c
 * (intel_pmdemand_atomic_check(): the voltage and MHz of a display with
 * no pipe).
 */
int
drv_xe_cdclk_off(
	struct xe_de *de,
	struct xe_cdclk *cdclk);

/*
 * Starts the CD clock for the display core's power up.  When cdclk_khz is
 * not 0 (drv_xe_cdclk_off() did not run) nothing is written and 0 is
 * returned.  When legal: the structure set to the table's lowest row
 * first, the PLL written at that row's ratio and enabled, its lock waited
 * for (1 ms), the squash and the control word of that row, the memory
 * bus clock ratio for it; the state read again (as drv_xe_cdclk_check())
 * keeping base_khz, base_voltage, base_mhz, rise_off, legal and the raw
 * values; then the power demand's voltage and MHz raised back to
 * base_voltage and base_mhz (the higher of those and what the request
 * holds).  The clock is left at the table's lowest row; the
 * rise to base_khz is the caller's (drv_xe_cdclk_set()).  When not legal:
 * the firmware's state is written back from the raw values (the power
 * demand first, then the PLL, the squash, the control, the memory bus
 * and the display buffer slices' ratio fields), legal stays 0.
 *
 * Preconditions: the caller holds the display gate; power well 1 is on.
 *
 * Returns 0, or ETIMEDOUT: the PLL did not lock (legal becomes 0), or the
 * power demand's raise was not answered (rise_off becomes 1, legal is
 * kept).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cdclk.c (bxt_cdclk_init_hw(),
 * _bxt_set_cdclk()).
 */
int
drv_xe_cdclk_on(
	struct xe_de *de,
	struct xe_cdclk *cdclk);

/*
 * Writes the memory bus's throttle and the display buffer slices'
 * trackers again for the present clock and PLL, reading the memory bus's
 * join from its control now (after the join was put back).  Writes
 * nothing else.  The caller holds the display gate.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (intel_dbuf_mdclk_cdclk_ratio_update(), intel_dbuf_mbus_pre_ddb_update()).
 */
void
drv_xe_cdclk_ratio_update(
	struct xe_de *de,
	const struct xe_cdclk *cdclk);

/*
 * ==== The arithmetic (host-tested) ====
 */

/* On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Reports the index of the table's row of a clock in kHz, or the table's count when no row has it. */
unsigned
drv_xe_cdclk_row_of(
	uint32_t traits,
	uint32_t khz);

/* On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Reports the row of an index in the table, or NULL past its end (lowest clock first). */
const struct xe_cdclk_row *
drv_xe_cdclk_row(
	uint32_t traits,
	unsigned index);

/* On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Reports the lowest clock of the table that is at least the given one, or 0 when it is above the highest. */
uint32_t
drv_xe_cdclk_lowest(
	uint32_t traits,
	uint32_t min_khz);

/* The same on every display version the driver drives. Reports the voltage level a clock needs: 0 up to 312 MHz, 1 up to 480, 2 up to 556.8, else 3. */
unsigned
drv_xe_cdclk_voltage(
	uint32_t traits,
	uint32_t cdclk_khz);

/*
 * On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Reports the ratio of the PLL to the clock, rounded up; on a display
 * with XE_DISPLAY_CDCLK_MTL the memory bus clock is the CD2X clock and the
 * ratio is 2 for any clock.
 */
unsigned
drv_xe_cdclk_ratio(
	uint32_t traits,
	uint32_t vco_khz,
	uint32_t cdclk_khz);

/* The same on every display version the driver drives. Reports the display buffer's tracker field for a ratio: the ratio less one, doubled while the bus is joined. */
unsigned
drv_xe_cdclk_tracker(
	uint32_t traits,
	unsigned ratio,
	unsigned joined);

/* The same on every display version the driver drives. Reports the clock in MHz the power demand carries: rounded up. */
uint32_t
drv_xe_cdclk_demand_mhz(
	uint32_t traits,
	uint32_t cdclk_khz);

/*
 * On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Works out the steps from one row to another.  Stores each step in order
 * and how many (none when the rows are the same, one for a squash or a
 * crawl alone, two through a middle point).  Returns 0, or EINVAL when a
 * clock is not a row or the middle point is not a row of the table, is
 * lower than the lower end or is above the highest clock.
 */
int
drv_xe_cdclk_plan(
	uint32_t traits,
	uint32_t from_khz,
	uint32_t to_khz,
	struct xe_cdclk_stage *stages,
	unsigned *count);

/*
 * On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Works out the squash word for a waveform: on, a window of 16, the
 * waveform; on a display with XE_DISPLAY_CDCLK_MTL a waveform of zero is
 * the squash register's zero (the clock runs unsquashed).
 */
uint32_t
drv_xe_cdclk_squash_word(
	uint32_t traits,
	unsigned waveform);

/* The same on every display version the driver drives. Works out the PLL word for a ratio: on, the ratio (the lock bit is the PLL's). */
uint32_t
drv_xe_cdclk_pll_word(
	uint32_t traits,
	unsigned ratio);

/*
 * On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Reports the control word every step writes for a clock in kHz: on
 * display 20 the memory bus clock from the PLL, no pipe, divider 1; on a
 * display with XE_DISPLAY_CDCLK_MTL no pipe, divider 1 and the clock's
 * decimal (bits 10:0).
 */
uint32_t
drv_xe_cdclk_control_word(
	uint32_t traits,
	uint32_t cdclk_khz);

/*
 * On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Decides from the display version and the four registers whether changes
 * are allowed: version 20 or 14 (the version and the traits must agree), the reference 38.4 MHz, the PLL on and locked at a
 * ratio of the table with no request or acknowledge of a change, the control
 * only the memory bus clock source and no pipe, the squash on in a window of
 * 16 with the waveform the table gives that clock (or off: every cycle,
 * the waveform 0xffff).  Stores the
 * values and the clock (read from the registers also when not allowed) and
 * sets legal.  base_khz is set only when allowed.  Returns 0, or EINVAL.
 */
int
drv_xe_cdclk_check(
	uint32_t traits,
	unsigned version_x100,
	uint32_t straps,
	uint32_t pll,
	uint32_t control,
	uint32_t squash,
	struct xe_cdclk *cdclk);

/*
 * On a display of the given traits (XE_DISPLAY_CDCLK_MTL takes the Meteor Lake table). Decides whether the memory bus clock ratio in the registers (the bus
 * control and the four display buffer slices' controls) is the one the
 * clock calls for.  On a display with XE_DISPLAY_CDCLK_MTL the memory bus
 * clock is the CD2X clock: the ratio is 2 and the bus's throttle is not
 * checked.  Returns 0, or EINVAL.
 */
int
drv_xe_cdclk_check_ratio(
	uint32_t traits,
	uint32_t mbus,
	const uint32_t *dbuf,
	uint32_t vco_khz,
	uint32_t cdclk_khz);

/* Reports the highest clock a plan may count on: the table's highest when rises are allowed, else the present clock. */
uint32_t
drv_xe_cdclk_ceiling(
	const struct xe_cdclk *cdclk);

#endif /* DRIVERS_GPU_XE_DISPLAY_CDCLK_H */
