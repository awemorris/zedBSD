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
	 * taken under the spinlock or with interrupts off.  Among the mutexes
	 * before it the edges are (a mutex on the left may be held while the
	 * one on the right is taken, never the other way): the lease before
	 * the outputs, the overlay, the cursor's lock, the backlight and the
	 * native display's plane lock; the outputs before the overlay, the
	 * backlight, the plane lock, the cursor's lock and the display gate;
	 * the overlay before the plane lock, the cursor's lock (a native
	 * display that fails under it) and the display gate; the backlight
	 * before the display gate (it takes the gate for each AUX message
	 * under its mutex); the gate before dc_lock.  The cursor's lock and
	 * the plane lock are leaves among the mutexes, and the cursor's lock
	 * is never taken under the gate.
	 */
	struct mutex dc_lock;
	uint32_t dc_holders;
	unsigned dc_misuse;

	/* The power wells whose request the driver took over, one bit per well index. */
	uint32_t wells_taken;

	/*
	 * The power wells power well 2 and the pipes' wells A to D whose
	 * driver request the display core's power down found set (one bit per
	 * well index): what drv_xe_de_core_up_b() lights again (pipe A's well
	 * aside), and 0 once it did.  Written by drv_xe_de_core_down_a() and
	 * drv_xe_de_core_up_b() only, under the display gate; 0 before the
	 * first sleep.
	 */
	uint32_t wells_sleep;

	/*
	 * What the takeover found (the native display writes them once, after
	 * drv_xe_de_wells_take(), with the DC states held off) and the display
	 * core's power up puts back: the display buffer slices that were
	 * powered (bit n for slice n, slice 0 always set), the bandwidth
	 * buddy's two control and two page mask words (control 0, mask 0,
	 * control 1, mask 1), and the arbiter control's word (its IPC bit is
	 * what is put back).  Read under the display gate.
	 */
	uint32_t dbuf_slices;
	uint32_t buddy[4];
	uint32_t arb2;

	/*
	 * Nonzero from drv_xe_de_enter_dc9() (also when it returned
	 * ETIMEDOUT: the DC9 bit may be left set) until drv_xe_de_leave_dc9()
	 * cleared DC9.  Under dc_lock.  While it is set a get or a put of the
	 * "DC off" reference is misuse.
	 */
	unsigned dc9;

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

	/*
	 * The display version's differences from display 20 (platform.h's
	 * XE_DISPLAY_* bits), which every view made from this state copies.
	 * drv_xe_de_power_init() leaves it zero; the engine's owner names it
	 * with drv_xe_de_power_traits_set() before it makes any view.
	 */
	uint32_t traits;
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

	/* The display version's differences from display 20 (XE_DISPLAY_* bits), copied from the power state. */
	uint32_t traits;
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
 * view that only reads registers.  The view takes the power state's
 * traits; a view without one has none until drv_xe_de_traits_set() names
 * them.
 */
void
drv_xe_de_init(
	struct xe_de *de,
	const struct xe_mmio *mmio,
	struct xe_de_power *power);

/*
 * Names the display version's differences from display 20 (XE_DISPLAY_*
 * bits) in the device's power state.  Call after drv_xe_de_power_init()
 * and before any view is made: a view copies the bits when it is made.
 */
void
drv_xe_de_power_traits_set(
	struct xe_de_power *power,
	uint32_t traits);

/* Names the traits of a view made without a power state (one made with one has them already). */
void
drv_xe_de_traits_set(
	struct xe_de *de,
	uint32_t traits);

/* Reports the view's traits (XE_DISPLAY_* bits): zero on display 20. */
uint32_t
drv_xe_de_traits(
	const struct xe_de *de);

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
 * Takes over the request of every power well from power well 1 (the DMC's
 * and the CD clock's) through power well 2 to the pipes' wells A to D
 * that is on: the driver's request set, the firmware's cleared.  Called
 * before the DMC is loaded.  Reports the wells taken (also kept in
 * wells_taken); returns 0, or ETIMEDOUT for a well that went off.
 */
int
drv_xe_de_wells_take(
	struct xe_de *de,
	uint32_t *taken);

/*
 * Latches the PHYs for power well 1's going off (hold nonzero), or lets
 * them go after it came on, on a display with XE_DISPLAY_HOLD_PHY; on
 * another display nothing is written.  The DC states' bits of the enable
 * word are kept.
 */
void
drv_xe_de_phy_hold(
	struct xe_de *de,
	int hold);

/*
 * ==== The display core's sleep (the display gate held, the "DC off"
 *      reference held by XE_DC_SLEEP) ====
 */

/*
 * Turns one power well on through the driver's request.
 *
 * Input: well, a well index (0 power well 1, 1 power well 2, 5 to 8 the
 * pipes' wells A to D); another index is EINVAL.
 *
 * Output: the driver's request bit set and the well's state waited for
 * (up to 1 ms); for power well 1 the fuse of power gate 0 is waited for
 * first and the fuse of power gate 1 after (1 ms each).  On success the
 * well's bit is set in wells_taken.  On ETIMEDOUT the driver's request
 * bit is put back as it was and wells_taken is unchanged.
 *
 * Returns 0, EINVAL, or ETIMEDOUT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_enable(), gen9_wait_for_power_well_fuses()).
 */
int
drv_xe_de_well_on(
	struct xe_de *de,
	unsigned well);

/*
 * Turns one power well off through the driver's request: the four
 * requesters (BIOS, driver, KVMR, debug) are read, the driver's request
 * bit alone is cleared and the well's bit leaves wells_taken.  Without
 * another requester the state's clear is waited for (up to 1 ms, the
 * requesters read again on a timeout); with one, or on a timeout, a line
 * names the requesters and the well is left as they keep it.  The BIOS,
 * KVMR and debug requests are never written.  An index outside 0 to 8
 * is ignored.
 *
 * Returns 0 always (a well another requester keeps on is not a failure).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_disable(), hsw_wait_for_power_well_disable()).
 */
int
drv_xe_de_well_off(
	struct xe_de *de,
	unsigned well);

/*
 * Moves every power well from power well 1 to the pipes' well D that
 * the BIOS requests to the driver's request: the driver's bit set, the
 * state waited for (1 ms, a line on a timeout), the BIOS bit cleared,
 * the well's bit set in wells_taken.  Nothing is written when the BIOS
 * requests none.  Run by the display core's power up after the wells
 * (the firmware may request wells again while the core is down).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_sync_hw()) and intel_display_power.c
 * (intel_power_domains_sync_hw()).
 */
void
drv_xe_de_wells_sync(
	struct xe_de *de);

/*
 * Enters DC9, the display's deepest state, once the display core is
 * down.
 *
 * Preconditions: the only holder of the "DC off" reference is
 * XE_DC_SLEEP, dc9 is 0, the driver requests no power well, and the DC
 * state enable word has neither DC5 nor DC6.  Each of these that fails is
 * EBUSY with a line naming the reason and the four requesters, and
 * nothing is written (dc9 stays 0).
 *
 * Output: the enable word's DC9 bit written and read back; dc9 set to 1.
 * When the read back does not show DC9, dc9 is still 1 (the bit may be
 * set) and ETIMEDOUT is returned: drv_xe_de_leave_dc9() then writes it
 * off.  The allowed states are not written.
 *
 * Returns 0, EBUSY, or ETIMEDOUT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (assert_can_enable_dc9(), bxt_enable_dc9()).
 */
int
drv_xe_de_enter_dc9(
	struct xe_de *de);

/*
 * Leaves DC9: when dc9 is 1 the enable word is written without DC9 (no
 * DC state enabled) and dc9 becomes 0; when dc9 is 0 nothing is written.
 * XE_DC_SLEEP keeps holding the DC states off; its put enables the
 * allowed states.
 *
 * Returns 0.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (bxt_disable_dc9()).
 */
int
drv_xe_de_leave_dc9(
	struct xe_de *de);

/*
 * The display core's power down, first half (before the CD clock stops):
 * every AUX channel's power request cleared (a line when one was left),
 * the driver's requests of power well 2 and the pipes' wells A to D read
 * into wells_sleep and turned off from the children to the parent
 * (drv_xe_de_well_off()), the DMCs' event handlers turned off, the
 * display buffer slices turned off (each POWER_REQUEST by a
 * read-modify-write, the slice's other fields kept) and then the power
 * demand's slice count written 0.  The power demand waits for the
 * previous request's answer first (10 ms each for the request bit and
 * the in-flight bit) and for its own after (10 ms); a request that cannot
 * be written or is not answered is a line, not a failure.
 *
 * Preconditions: the panel and every external output are off; the
 * display gate and XE_DC_SLEEP are held.
 *
 * Returns 0 always.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (icl_display_core_uninit(), gen9_dbuf_disable()) and intel_pmdemand.c
 * (intel_pmdemand_program_params()).
 */
int
drv_xe_de_core_down_a(
	struct xe_de *de);

/*
 * The display core's power down, second half (after the CD clock
 * stopped): power well 1 turned off through the driver's request when
 * wells_taken holds it (as drv_xe_de_well_off(): another requester is a
 * line), else a line naming the requesters.  DC9 is the caller's
 * (drv_xe_de_enter_dc9()).
 *
 * Returns 0 always.
 */
int
drv_xe_de_core_down_b(
	struct xe_de *de);

/*
 * The display core's power up, first half (after DC9 is left, before the
 * CD clock starts): the PCH and PICA reset handshakes asked for, then
 * power well 1 turned on (drv_xe_de_well_on()).
 *
 * Returns 0, or ETIMEDOUT (power well 1 or its fuses did not come up;
 * the driver's request is put back).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (icl_display_core_init(), intel_pch_reset_handshake()).
 */
int
drv_xe_de_core_up_a(
	struct xe_de *de);

/*
 * The display core's power up, second half (the CD clock runs at the
 * table's lowest row): the power demand's slice count written for
 * dbuf_slices first (after waiting for the previous request's answer)
 * and its answer waited for (10 ms), then the slices of dbuf_slices
 * powered and the others not (each POWER_REQUEST by a read-modify-write,
 * the tracker kept); the wells of wells_sleep but pipe A's lit from the
 * parent to the children and wells_sleep set to 0; the BIOS's requests
 * moved to the driver (drv_xe_de_wells_sync()); the bandwidth buddy's
 * four words and the arbiter control's IPC bit written from what the
 * takeover found.  Every step is tried.
 *
 * Returns 0, or the first error: ETIMEDOUT for a power demand that could
 * not be written or was not answered (the slices are powered anyway) or
 * a well whose state did not come.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (icl_display_core_init(), gen9_dbuf_enable(), gen9_dbuf_slice_set(),
 * tgl_bw_buddy_init()) and skl_watermark.c (skl_watermark_ipc_update()).
 */
int
drv_xe_de_core_up_b(
	struct xe_de *de);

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

	/* A system sleep, from the display's first half of the suspend to the last half of the resume. */
	XE_DC_SLEEP,

	/*
	 * The panel's power changes (its cold power off and on) and the power
	 * demand written while the display is parked for the runtime sleep.
	 */
	XE_DC_PANEL,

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
