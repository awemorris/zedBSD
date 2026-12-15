/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display engine's register access and power (power-well.c).
 *
 * The display's registers are reached through the device's register
 * block.  Its power is three things the driver keeps:
 *
 *   power wells   the firmware lit the panel with power wells it
 *                 requested; the driver takes each lit well's request
 *                 over (its own request set, the firmware's cleared), so
 *                 the well stays on for as long as the driver wants it
 *                 and no longer depends on the firmware's word.
 *   DC states     the display's low power states, which the DMC enters
 *                 and leaves.  They stay off while anyone holds the "DC
 *                 off" reference (the start holds it until the DMC is
 *                 loaded) and without a loaded DMC; otherwise the states
 *                 the display version allows are enabled, and the
 *                 hardware decides when to enter them.
 *   wake lock     on display versions whose DMC is run in wake lock
 *                 mode, a register access that a DC state could find
 *                 powered down first asks the DMC to leave the state and
 *                 waits for its acknowledgment; the lock is let go when
 *                 the last such access ends.  Only while DC states are
 *                 enabled.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_POWER_WELL_H
#define DRIVERS_GPU_XE_DISPLAY_POWER_WELL_H

#include <stdint.h>

#include <kern/lock.h>

struct xe_mmio;

/*
 * The display power state of one device: the power wells the driver took
 * over, the DC states, the "DC off" reference and the wake lock.  Every
 * view of the display engine of the device (struct xe_de) shares it, so
 * the native display, the external outputs, the backlight and the CD
 * clock agree on who holds the DC states off.
 *
 * Made once by the device's display attach (drv_xe_de_power_init()).  The
 * spinlock serializes the wake lock and the DC state fields, which a
 * register access from any context may read; the well mask changes only
 * during the start and the stop.
 */
struct xe_de_power {
	/* Serializes the wake lock and the DC state fields. */
	struct spinlock lock;

	/* Nonzero when the display version runs the DMC in wake lock mode. */
	unsigned wake_supported;

	/*
	 * The wake lock: on while the DC states are enabled (wake_on), the
	 * register accesses that hold it now (wake_users), and whether the
	 * DMC acknowledged the request (wake_taken).
	 */
	unsigned wake_on;
	unsigned wake_users;
	unsigned wake_taken;

	/*
	 * The DC states: those enabled now (the enable word's DC bits as
	 * last written), those enabled once nobody holds them off (zero until
	 * the DMC is loaded), and the holders of the "DC off" reference.
	 */
	uint32_t dc_enabled;
	uint32_t dc_allowed;

	/*
	 * Who holds the DC states off (one bit per enum xe_dc_holder), under
	 * dc_lock, which also orders the enable word's writes: a get or a put
	 * decides and writes in one hold of it, so the states are off whenever
	 * a holder runs and a put cannot enable them over a later get.  The
	 * calls that were wrong (a holder that held already, one that held
	 * nothing) are counted in dc_misuse.
	 *
	 * The order of the locks: the lease, the outputs, the overlay, the
	 * display gate and the backlight's mutexes, then dc_lock, then the
	 * spinlock.  No other mutex is taken under dc_lock, and it is never
	 * taken under the spinlock or with interrupts off.
	 */
	struct mutex dc_lock;
	uint32_t dc_holders;
	unsigned dc_misuse;

	/* The power wells whose request the driver took over, one bit per well index. */
	uint32_t wells_taken;

	/* Wake lock requests that were not acknowledged in time, for the log. */
	unsigned wake_timeouts;

	/*
	 * The device's display gate (xe.h), or NULL: an AUX message, a GMBUS
	 * transfer and a CD clock change each hold it, so none runs while the
	 * clock moves.  drv_xe_de_power_init() leaves it NULL; the engine's
	 * owner names it with drv_xe_de_gate_set().  Never taken under the
	 * spinlock.
	 */
	struct mutex *gate;
};

/*
 * A view of the display engine of one device: its registers (through a
 * GT's view of the register block) and the device's display power state.
 */
struct xe_de {
	/* The device's register block, through the primary GT's view, which moves no display register. */
	const struct xe_mmio *mmio;

	/* The device's power state, or NULL for a view that only reads registers (no wake lock, no DC states). */
	struct xe_de_power *power;
};

/*
 * Prepares the device's display power state: the DC states as the
 * firmware left them are read once, no state is allowed and no one holds
 * the states off; nothing is written.  Call once, before any view of the
 * engine is used.
 */
void
drv_xe_de_power_init(
	struct xe_de_power *power,
	const struct xe_mmio *mmio,
	unsigned wake_supported);

/*
 * Prepares a view of the display engine; nothing is read or written.  The
 * caller holds the DC states off with drv_xe_de_dc_off_get() before it
 * changes the display.  power is the device's power state, or NULL for a
 * view that only reads registers.
 */
void
drv_xe_de_init(
	struct xe_de *de,
	const struct xe_mmio *mmio,
	struct xe_de_power *power);

/*
 * Names the device's display gate that the engine's AUX messages, GMBUS
 * transfers and CD clock changes hold (NULL: none is held).  Call after
 * drv_xe_de_init(); the device has one gate, so naming it again changes
 * nothing, and a view without a power state holds none.
 */
void
drv_xe_de_gate_set(
	struct xe_de *de,
	struct mutex *gate);

/* Reports the device's display gate, or NULL when the view holds none. */
struct mutex *
drv_xe_de_gate(
	const struct xe_de *de);

/* Reads a display register, holding the wake lock around it when the register needs it. */
uint32_t
drv_xe_de_read(
	struct xe_de *de,
	uint32_t offset);

/* Writes a display register, holding the wake lock around it when the register needs it. */
void
drv_xe_de_write(
	struct xe_de *de,
	uint32_t offset,
	uint32_t value);

/* Clears and sets bits of a display register; reports what it held before. */
uint32_t
drv_xe_de_rmw(
	struct xe_de *de,
	uint32_t offset,
	uint32_t clear,
	uint32_t set);

/*
 * Waits until a display register's masked value equals the expected
 * value, for at most timeout_us, sleeping between reads.  Stores the last
 * value read and returns 0, or ETIMEDOUT.
 */
int
drv_xe_de_wait(
	struct xe_de *de,
	uint32_t offset,
	uint32_t mask,
	uint32_t expected,
	unsigned timeout_us,
	uint32_t *last);

/*
 * Takes over the request of every power well from power well 2 and the
 * pipes' wells A to D that is on.  Reports the wells taken (also kept in
 * wells_taken); returns 0, or ETIMEDOUT for a well that went off.
 */
int
drv_xe_de_wells_take(
	struct xe_de *de,
	uint32_t *taken);

/*
 * Holds the DC states off for a holder (enum xe_dc_holder; each holds it
 * at most once).  The first holder disables every DC state before it
 * returns; another holder waits for that.  Sleeps (the DC lock): never
 * call it with a spinlock held or interrupts off.
 */
void
drv_xe_de_dc_off_get(
	struct xe_de *de,
	unsigned holder);

/*
 * Lets one holder go; the last enables the allowed states before it
 * returns.  A holder that holds nothing is counted in dc_misuse and
 * changes nothing.  Sleeps like drv_xe_de_dc_off_get().
 */
void
drv_xe_de_dc_off_put(
	struct xe_de *de,
	unsigned holder);

/*
 * Sets the DC states enabled once nobody holds them off: the display
 * version's states once the DMC is loaded, zero without it.  Takes effect
 * at the next drv_xe_de_dc_off_put() that ends the last holder.  Sleeps
 * (the DC lock).
 */
void
drv_xe_de_dc_allow(
	struct xe_de *de,
	uint32_t allowed);

/*
 * The holders of the "DC off" reference.  Each holds it at most once at a
 * time: a second get by the same holder, a put by one that holds nothing
 * and a holder outside this list are misuse, which changes nothing.
 */
enum xe_dc_holder {
	/* The native display's start, until the DMC is loaded and the display ready. */
	XE_DC_START,

	/* The external outputs' start. */
	XE_DC_OUTPUTS_START,

	/* A probe of the external ports. */
	XE_DC_PROBE,

	/* An external output lit by a presentation. */
	XE_DC_LIT,

	/* A change of the CD clock. */
	XE_DC_CDCLK,

	/* The native display is gone: the DC states stay off from then on. */
	XE_DC_GONE,

	/* The number of holders. */
	XE_DC_HOLDERS
};

/* What a get or a put of the "DC off" reference does to the enable word. */
enum xe_dc_action {
	/* Nothing is written. */
	XE_DC_NOTHING,

	/* The first holder: every DC state is disabled. */
	XE_DC_WRITE_OFF,

	/* The last holder went and a state is allowed: the allowed states are enabled. */
	XE_DC_WRITE_ALLOWED,

	/* The call is wrong; no state changed. */
	XE_DC_MISUSE
};

/*
 * Decides what a get (nonzero get) or a put by one holder does, given the
 * set of holders (one bit each) and the states allowed once nobody holds
 * them off.  Stores the set after the call in *next (unchanged for
 * XE_DC_MISUSE) and returns the action.  Pure (host-tested).
 */
int
drv_xe_de_dc_decide(
	uint32_t holders,
	unsigned holder,
	int get,
	uint32_t allowed,
	uint32_t *next);

/*
 * Reports nonzero when the wake lock covers a register while the given
 * DC states are enabled (host-tested).
 */
int
drv_xe_de_wake_covers(
	uint32_t offset,
	uint32_t dc_enabled);

#endif /* DRIVERS_GPU_XE_DISPLAY_POWER_WELL_H */
