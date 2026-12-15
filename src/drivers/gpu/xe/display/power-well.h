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
 * The display engine of one device: its registers, the power wells the
 * driver took over, the DC states and the wake lock.
 *
 * Made by the display's start.  The spinlock serializes the wake lock
 * and the DC state fields, which a register access from any context may
 * read; the well mask changes only during the start and the stop.
 */
struct xe_de {
	/* The device's register block, through the primary GT's view, which moves no display register. */
	const struct xe_mmio *mmio;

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
	unsigned dc_off_users;

	/* The power wells whose request the driver took over, one bit per well index. */
	uint32_t wells_taken;

	/* Wake lock requests that were not acknowledged in time, for the log. */
	unsigned wake_timeouts;

	/*
	 * The device's display gate (xe.h), or NULL: an AUX message, a GMBUS
	 * transfer and a CD clock change each hold it, so none runs while the
	 * clock moves.  drv_xe_de_init() leaves it NULL; the engine's owner
	 * names it once with drv_xe_de_gate_set().  Never taken under the
	 * spinlock.
	 */
	struct mutex *gate;
};

/*
 * Prepares a display engine; nothing is written.  The caller holds the
 * DC states off with drv_xe_de_dc_off_get() before it changes the
 * display.
 */
void
drv_xe_de_init(
	struct xe_de *de,
	const struct xe_mmio *mmio,
	unsigned wake_supported);

/*
 * Names the device's display gate that the engine's AUX messages, GMBUS
 * transfers and CD clock changes hold (NULL: none is held).  Call after
 * drv_xe_de_init(), before the engine is used by another thread.
 */
void
drv_xe_de_gate_set(
	struct xe_de *de,
	struct mutex *gate);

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

/* Holds the DC states off (another holder of the "DC off" reference). */
void
drv_xe_de_dc_off_get(
	struct xe_de *de);

/* Lets one "DC off" holder go; the last enables the allowed states. */
void
drv_xe_de_dc_off_put(
	struct xe_de *de);

/*
 * Sets the DC states enabled once nobody holds them off: the display
 * version's states once the DMC is loaded, zero without it.  Takes effect
 * at the next drv_xe_de_dc_off_put() that ends the last holder.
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
