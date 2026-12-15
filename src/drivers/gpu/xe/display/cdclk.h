/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CD clock of display 20 and how the driver changes it without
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
 * (the overlay's lock) and calls drv_xe_cdclk_set() with a row of the
 * table; the arithmetic (the table, the stages, the words) is host-tested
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
 * rises are stopped (rise_off, after the PUnit or the PLL failed to answer),
 * what the firmware left (the lowest the clock may go to, and the power
 * demand's voltage and MHz the driver never lowers under) and what the
 * registers hold now.  The raw registers of the start are kept for the
 * log.  One instance lives in the display engine's state; only the caller
 * that serializes changes writes it.
 */
struct xe_cdclk {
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
};

/*
 * ==== The hardware (the overlay's lock is held) ====
 */

/*
 * Reads the CD clock's registers, decides whether a change is allowed (the
 * display is version 20 and the state is one the table describes: no change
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
 * ==== The arithmetic (host-tested) ====
 */

/* Reports the row of an index in the table, or NULL past its end (lowest clock first). */
const struct xe_cdclk_row *
drv_xe_cdclk_row(
	unsigned index);

/* Reports the lowest clock of the table that is at least the given one, or 0 when it is above the highest. */
uint32_t
drv_xe_cdclk_lowest(
	uint32_t min_khz);

/* Reports the voltage level a clock needs: 0 up to 312 MHz, 1 up to 480, 2 up to 556.8, else 3. */
unsigned
drv_xe_cdclk_voltage(
	uint32_t cdclk_khz);

/* Reports the ratio of the PLL to the clock, rounded up. */
unsigned
drv_xe_cdclk_ratio(
	uint32_t vco_khz,
	uint32_t cdclk_khz);

/* Reports the display buffer's tracker field for a ratio: the ratio less one, doubled while the bus is joined. */
unsigned
drv_xe_cdclk_tracker(
	unsigned ratio,
	unsigned joined);

/* Reports the clock in MHz the power demand carries: rounded up. */
uint32_t
drv_xe_cdclk_demand_mhz(
	uint32_t cdclk_khz);

/*
 * Works out the steps from one row to another.  Stores each step in order
 * and how many (none when the rows are the same, one for a squash or a
 * crawl alone, two through a middle point).  Returns 0, or EINVAL when a
 * clock is not a row or the middle point is not a row of the table, is
 * lower than the lower end or is above the highest clock.
 */
int
drv_xe_cdclk_plan(
	uint32_t from_khz,
	uint32_t to_khz,
	struct xe_cdclk_stage *stages,
	unsigned *count);

/* Works out the squash word for a waveform: on, a window of 16, the waveform. */
uint32_t
drv_xe_cdclk_squash_word(
	unsigned waveform);

/* Works out the PLL word for a ratio: on, the ratio (the lock bit is the PLL's). */
uint32_t
drv_xe_cdclk_pll_word(
	unsigned ratio);

/* Reports the control word every step writes: the memory bus clock from the PLL, no pipe, divider 1. */
uint32_t
drv_xe_cdclk_control_word(void);

/*
 * Decides from the display version and the four registers whether changes
 * are allowed: version 20, the reference 38.4 MHz, the PLL on and locked at a
 * ratio of the table with no request or acknowledge of a change, the control
 * only the memory bus clock source and no pipe, the squash on in a window of
 * 16 with the waveform the table gives that clock (or off: every cycle,
 * the waveform 0xffff).  Stores the
 * values and the clock (read from the registers also when not allowed) and
 * sets legal.  base_khz is set only when allowed.  Returns 0, or EINVAL.
 */
int
drv_xe_cdclk_check(
	unsigned version_x100,
	uint32_t straps,
	uint32_t pll,
	uint32_t control,
	uint32_t squash,
	struct xe_cdclk *cdclk);

/*
 * Decides whether the memory bus clock ratio in the registers (the bus
 * control and the four display buffer slices' controls) is the one the
 * clock calls for.  Returns 0, or EINVAL.
 */
int
drv_xe_cdclk_check_ratio(
	uint32_t mbus,
	const uint32_t *dbuf,
	uint32_t vco_khz,
	uint32_t cdclk_khz);

/* Reports the highest clock a plan may count on: the table's highest when rises are allowed, else the present clock. */
uint32_t
drv_xe_cdclk_ceiling(
	const struct xe_cdclk *cdclk);

#endif /* DRIVERS_GPU_XE_DISPLAY_CDCLK_H */
