/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display engine's register access and power (see power-well.h).
 *
 * The driver keeps the mode the firmware set, so it never powers a well
 * up or down: it only takes over the requests of the wells the firmware
 * left on.  The DC states are the DMC's; the driver tells the DMC which
 * it may enter, and holds them off while it has no DMC program loaded or
 * while a holder of the "DC off" reference needs every register powered.
 * A DC state's entry and exit are the hardware's own; disabling the
 * states completes before the enable word's write returns.
 *
 * The wake lock is taken without sleeping, so a register access from any
 * context may need it; it is let go as soon as its last user ends.
 */

#include "power-well.h"
#include "de-regs.h"
#include "../mmio.h"

#include <kern/klog.h>

#include <uapi/errno.h>
#include <stddef.h>

/* Marks a parameter the function receives but does not need. */
#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* An inclusive range of display registers the wake lock covers. */
struct xe_de_range {
	uint32_t first;
	uint32_t last;
};

/*
 * How long the DMC may take to acknowledge a wake lock request or its
 * release, in microseconds, and how long a power well whose request the
 * driver took over may take to show its state.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c
 * (DMC_WAKELOCK_CTL_TIMEOUT_US) and
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_wait_for_power_well_enable(): 1 ms).
 */
#define XE_DE_WAKE_TIMEOUT_US		5000U
#define XE_DE_WELL_TIMEOUT_US		1000U

/*
 * How many times the DC enable word is written again when a read finds
 * it different, and how many reads in a row must agree before the write
 * counts as taken.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (gen9_write_dc_state(): 100 rewrites, more than 5 rereads).
 */
#define XE_DE_DC_REWRITES		100U
#define XE_DE_DC_REREADS		6U

/*
 * The registers a DC state powers down (the pipe interrupt registers and
 * the pipes' and transcoders' block), which the wake lock covers whatever
 * DC state is enabled.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c (powered_off_ranges).
 */
static const struct xe_de_range xe_de_powered_off[] = {
	{ 0x44400U, 0x4447fU },
	{ 0x60000U, 0x7ffffU }
};

/*
 * The registers the DMC itself touches around DC5 and DC6 (DC state
 * selection, residency counters, enable, well controls, retention, the
 * display buffer slices, the CD clock, the CMTG transcoders, the chicken
 * registers, the main DMC's block and the PM demand request), which the
 * wake lock also covers while DC5 or DC6 is enabled.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c (xe3lpd_dc5_dc6_dmc_ranges).
 */
static const struct xe_de_range xe_de_dc5_dc6[] = {
	{ 0x45500U, 0x45500U },
	{ 0x457a0U, 0x457b0U },
	{ 0x45504U, 0x45504U },
	{ 0x45400U, 0x4540cU },
	{ 0x454f0U, 0x454f0U },
	{ 0x44300U, 0x44300U },
	{ 0x44304U, 0x44304U },
	{ 0x44f00U, 0x44f00U },
	{ 0x44f04U, 0x44f04U },
	{ 0x44fe8U, 0x44fe8U },
	{ 0x45008U, 0x45008U },
	{ 0x46070U, 0x46070U },
	{ 0x46000U, 0x46000U },
	{ 0x46008U, 0x46008U },
	{ 0x6fa88U, 0x6fa88U },
	{ 0x6fb88U, 0x6fb88U },
	{ 0x46430U, 0x46430U },
	{ 0x46434U, 0x46434U },
	{ 0x454a0U, 0x454a0U },
	{ 0x42084U, 0x42084U },
	{ 0x42088U, 0x42088U },
	{ 0x46160U, 0x46160U },
	{ 0x8f000U, 0x8ffffU },
	{ 0x45230U, 0x45230U }
};

static int xe_de_in(const struct xe_de_range *ranges, unsigned count, uint32_t offset);
static int xe_de_wake_get(struct xe_de *de, uint32_t offset);
static void xe_de_wake_put(struct xe_de *de, int held);
static void xe_de_wake_take_locked(struct xe_de *de);
static void xe_de_wake_release_locked(struct xe_de *de);
static void xe_de_dc_write(struct xe_de *de, uint32_t state);

/*
 * Prepares a device's display power state: the DC states as the firmware
 * left them are read (the only time the enable word is read for it), none
 * is allowed yet, and no one holds them off or the wake lock.  Nothing is
 * written.
 */
void
drv_xe_de_power_init(
	struct xe_de_power *power,
	const struct xe_mmio *mmio,
	unsigned wake_supported)
{
	/* The locks. */
	spin_init(&power->lock, LOCK_RANK_DEVICE, "xe display power");
	(void)mutex_init(&power->dc_lock, LOCK_RANK_DEVICE, "xe display DC");

	/* The wake lock is off until DC states are enabled. */
	power->wake_supported = wake_supported;
	power->wake_on = 0U;
	power->wake_users = 0U;
	power->wake_taken = 0U;
	power->wake_timeouts = 0U;

	/* The DC states as the firmware left them, none allowed yet, and no holder. */
	power->dc_enabled = drv_xe_mmio_read32(mmio, XE_DE_DC_ENABLE) & XE_DE_DC_MASK;
	power->dc_allowed = 0U;
	power->dc_holders = 0U;
	power->dc_misuse = 0U;

	/* No well taken over yet. */
	power->wells_taken = 0U;

	/* No display gate until the engine's owner names one. */
	power->gate = NULL;
}

/*
 * Prepares a view of the display engine: the register block, and the
 * device's power state (NULL for a view that reads registers only).
 */
void
drv_xe_de_init(
	struct xe_de *de,
	const struct xe_mmio *mmio,
	struct xe_de_power *power)
{
	/* The registers and the power state. */
	de->mmio = mmio;
	de->power = power;
}

/*
 * Names the device's display gate that the engine's AUX messages, GMBUS
 * transfers and CD clock changes hold.  The device has one gate: naming
 * it again changes nothing.
 */
void
drv_xe_de_gate_set(
	struct xe_de *de,
	struct mutex *gate)
{
	/* A view without the power state holds no gate. */
	if (de->power == NULL)
		return;

	/* Records the gate once; NULL means none is held. */
	if (de->power->gate != gate)
		de->power->gate = gate;
}

/* Returns the device's display gate, or NULL when none is held. */
struct mutex *
drv_xe_de_gate(
	const struct xe_de *de)
{
	/* A view without the power state holds no gate. */
	if (de->power == NULL)
		return NULL;

	/* Succeeded: the gate the owner named. */
	return de->power->gate;
}

/*
 * Reads a display register, holding the wake lock around it when the
 * register needs it.
 */
uint32_t
drv_xe_de_read(
	struct xe_de *de,
	uint32_t offset)
{
	uint32_t value;
	int held;

	/* Makes the DMC leave its DC state first when the register needs it. */
	held = xe_de_wake_get(de, offset);

	/* Reads the register. */
	value = drv_xe_mmio_read32(de->mmio, offset);

	/* Lets the wake lock go. */
	xe_de_wake_put(de, held);

	/* Succeeded: the register's value. */
	return value;
}

/*
 * Writes a display register, holding the wake lock around it when the
 * register needs it.
 */
void
drv_xe_de_write(
	struct xe_de *de,
	uint32_t offset,
	uint32_t value)
{
	int held;

	/* Makes the DMC leave its DC state first when the register needs it. */
	held = xe_de_wake_get(de, offset);

	/* Writes the register. */
	drv_xe_mmio_write32(de->mmio, offset, value);

	/* Lets the wake lock go. */
	xe_de_wake_put(de, held);
}

/*
 * Clears and sets bits of a display register under one hold of the wake
 * lock; reports what the register held before.
 */
uint32_t
drv_xe_de_rmw(
	struct xe_de *de,
	uint32_t offset,
	uint32_t clear,
	uint32_t set)
{
	uint32_t old;
	int held;

	/* Makes the DMC leave its DC state first when the register needs it. */
	held = xe_de_wake_get(de, offset);

	/* Reads the register, then writes it with the bits changed. */
	old = drv_xe_mmio_read32(de->mmio, offset);
	drv_xe_mmio_write32(de->mmio, offset, (old & ~clear) | set);

	/* Lets the wake lock go. */
	xe_de_wake_put(de, held);

	/* Succeeded: what the register held. */
	return old;
}

/*
 * Waits until a display register's masked value equals the expected
 * value, holding the wake lock for the whole wait when the register needs
 * it.
 */
int
drv_xe_de_wait(
	struct xe_de *de,
	uint32_t offset,
	uint32_t mask,
	uint32_t expected,
	unsigned timeout_us,
	uint32_t *last)
{
	int held;
	int error;

	/* Makes the DMC leave its DC state first when the register needs it. */
	held = xe_de_wake_get(de, offset);

	/* Reads until the value comes, sleeping between reads. */
	error = drv_xe_mmio_wait32(de->mmio, offset, mask, expected, timeout_us, 1, last);

	/* Lets the wake lock go. */
	xe_de_wake_put(de, held);

	/* The value did not come in time. */
	if (error != 0)
		return error;

	/* Succeeded: the register shows the value. */
	return 0;
}

/*
 * Takes over the request of every lit well among power well 2 and the
 * pipes' wells A to D.
 *
 * For each well the firmware requested: the driver's request is set,
 * the well's state is waited for (it was on, so it stays on), and the
 * firmware's request is cleared, so the well follows the driver's word
 * alone.  A well the firmware left off is not touched; power well 1 is
 * the DMC's own and is never touched.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_sync_hw(), hsw_wait_for_power_well_enable()).
 */
int
drv_xe_de_wells_take(
	struct xe_de *de,
	uint32_t *taken)
{
	struct xe_de_power *power;
	uint32_t firmware;
	uint32_t request;
	uint32_t last;
	unsigned index;
	int error;

	*taken = 0U;

	/* A view without the power state cannot take a well over. */
	power = de->power;
	if (power == NULL)
		return EINVAL;

	/* Power well 2 first, then the pipes' wells, which depend on it. */
	for (index = XE_DE_WELL_2; index <= XE_DE_WELL_PIPE_D; index++) {
		/* Only power well 2 and the pipes' wells A to D. */
		if (index != XE_DE_WELL_2 && index < XE_DE_WELL_PIPE_A)
			continue;

		/* A well the firmware did not request is left as it is. */
		request = XE_DE_WELL_REQUEST(index);
		firmware = drv_xe_de_read(de, XE_DE_WELL_FIRMWARE);
		if ((firmware & request) == 0U)
			continue;

		/* The driver requests the well too, and the well shows its state. */
		(void)drv_xe_de_rmw(de, XE_DE_WELL_DRIVER, 0U, request);
		error = drv_xe_de_wait(de, XE_DE_WELL_DRIVER, XE_DE_WELL_STATE(index), XE_DE_WELL_STATE(index), XE_DE_WELL_TIMEOUT_US, &last);
		if (error != 0) {
			kern_logf("xe: display: power well %u did not stay on (driver 0x%08x)\n", index, (unsigned)last);
			return error;
		}

		/* The firmware's request goes, so the driver's alone keeps the well. */
		(void)drv_xe_de_rmw(de, XE_DE_WELL_FIRMWARE, request, 0U);
		power->wells_taken |= 1U << index;
	}

	/* Succeeded: the lit wells are the driver's. */
	*taken = power->wells_taken;
	return 0;
}

/*
 * Counts a get or a put the decision refused, and logs the first one: a
 * holder that held already, one that held nothing, a holder out of the
 * list or a view without the power state.  The caller holds dc_lock.
 */
static void
xe_de_dc_misuse(
	struct xe_de_power *power,
	const char *what,
	unsigned holder)
{
	/* A view without the power state has nothing to count in. */
	if (power == NULL) {
		kern_logf("xe: display: XXX DC off %s by holder %u on a view without a power state\n", what, holder);
		return;
	}

	/* Counts it; only the first is logged. */
	power->dc_misuse++;
	if (power->dc_misuse == 1U) {
		kern_logf("xe: display: XXX DC off %s by holder %u (holders 0x%x)\n",
		    what,
		    holder,
		    (unsigned)power->dc_holders);
	}
}

/*
 * Holds the DC states off for a holder.  The first holder disables every
 * DC state the enable word holds (and the wake lock with them) before it
 * returns; a later holder waits for the first one's write, so the states
 * are off whenever a holder runs.  A holder that holds already is
 * counted and logged and changes nothing.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (gen9_dc_off_power_well_enable(), gen9_disable_dc_states()) and
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c (intel_dmc_wl_disable()).
 */
void
drv_xe_de_dc_off_get(
	struct xe_de *de,
	unsigned holder)
{
	struct xe_de_power *power;
	unsigned long enabled;
	uint32_t config;
	uint32_t control;
	uint32_t next;
	int action;

	/* A view without the power state holds nothing. */
	power = de->power;
	if (power == NULL) {
		xe_de_dc_misuse(NULL, "get", holder);
		return;
	}

	/* The count, the wake lock and the enable word change together. */
	mutex_lock(&power->dc_lock);

	/* A holder that holds already, or one that is no holder, changes nothing. */
	action = drv_xe_de_dc_decide(power->dc_holders, holder, 1, power->dc_allowed, &next);
	if (action == XE_DC_MISUSE) {
		xe_de_dc_misuse(power, "get", holder);
		mutex_unlock(&power->dc_lock);
		return;
	}
	power->dc_holders = next;

	/* A later holder finds the states off already. */
	if (action != XE_DC_WRITE_OFF) {
		mutex_unlock(&power->dc_lock);
		return;
	}

	/* The first holder switches the wake lock off and withdraws its request. */
	enabled = spin_lock_irqsave(&power->lock);

	if (power->wake_on != 0U) {
		config = drv_xe_mmio_read32(de->mmio, XE_DE_WAKE_CONFIG);
		drv_xe_mmio_write32(de->mmio, XE_DE_WAKE_CONFIG, config & ~XE_DE_WAKE_CONFIG_ENABLE);
		control = drv_xe_mmio_read32(de->mmio, XE_DE_WAKE_CONTROL);
		drv_xe_mmio_write32(de->mmio, XE_DE_WAKE_CONTROL, control & ~XE_DE_WAKE_REQUEST);
		power->wake_on = 0U;
		power->wake_taken = 0U;
	}

	spin_unlock_irqrestore(&power->lock, enabled);

	/* The first holder disables every DC state, before any other holder runs. */
	xe_de_dc_write(de, 0U);

	mutex_unlock(&power->dc_lock);
}

/*
 * Lets one holder of the "DC off" reference go.  The last, when a state
 * is allowed, enables the allowed states: the wake lock is switched on
 * first (where the display uses it), then the enable word takes the
 * states; a holder that comes meanwhile waits for it.  A holder that
 * holds nothing is counted and logged and changes nothing.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (gen9_dc_off_power_well_disable(), gen9_enable_dc5(),
 * skl_enable_dc6()) and drivers/gpu/drm/i915/display/intel_dmc_wl.c
 * (intel_dmc_wl_enable()).
 */
void
drv_xe_de_dc_off_put(
	struct xe_de *de,
	unsigned holder)
{
	struct xe_de_power *power;
	unsigned long enabled;
	uint32_t allowed;
	uint32_t config;
	uint32_t next;
	int action;

	/* A view without the power state holds nothing. */
	power = de->power;
	if (power == NULL) {
		xe_de_dc_misuse(NULL, "put", holder);
		return;
	}

	/* The count, the wake lock and the enable word change together. */
	mutex_lock(&power->dc_lock);

	/* A holder that holds nothing, or one that is no holder, changes nothing. */
	allowed = power->dc_allowed;
	action = drv_xe_de_dc_decide(power->dc_holders, holder, 0, allowed, &next);
	if (action == XE_DC_MISUSE) {
		xe_de_dc_misuse(power, "put", holder);
		mutex_unlock(&power->dc_lock);
		return;
	}
	power->dc_holders = next;

	/* Holders remain, or no state is allowed: the states stay off. */
	if (action != XE_DC_WRITE_ALLOWED) {
		mutex_unlock(&power->dc_lock);
		return;
	}

	/* The last holder switches the wake lock on where the display uses it, before the states. */
	enabled = spin_lock_irqsave(&power->lock);

	if (power->wake_supported != 0U && power->wake_on == 0U) {
		config = drv_xe_mmio_read32(de->mmio, XE_DE_WAKE_CONFIG);
		drv_xe_mmio_write32(de->mmio, XE_DE_WAKE_CONFIG, config | XE_DE_WAKE_CONFIG_ENABLE);
		power->wake_on = 1U;
		if (power->wake_users != 0U)
			xe_de_wake_take_locked(de);
	}

	spin_unlock_irqrestore(&power->lock, enabled);

	/* The last holder lets the hardware enter the allowed states, before any other holder runs. */
	xe_de_dc_write(de, allowed);

	mutex_unlock(&power->dc_lock);
}

/*
 * Sets the DC states enabled once nobody holds them off.
 */
void
drv_xe_de_dc_allow(
	struct xe_de *de,
	uint32_t allowed)
{
	struct xe_de_power *power;
	unsigned long enabled;

	/* A view without the power state records nothing. */
	power = de->power;
	if (power == NULL)
		return;

	/* Records the states, between the holders' changes; only the DC bits are taken. */
	mutex_lock(&power->dc_lock);

	enabled = spin_lock_irqsave(&power->lock);

	power->dc_allowed = allowed & XE_DE_DC_MASK;

	spin_unlock_irqrestore(&power->lock, enabled);

	mutex_unlock(&power->dc_lock);
}

/*
 * Decides what a get or a put by one holder of the "DC off" reference
 * does.  The first holder writes the states off; the last, when a state
 * is allowed, writes the allowed states; any other call writes nothing.
 * A get by a holder that holds, a put by one that does not and a holder
 * outside the list are misuse, which leaves the set as it was.
 */
int
drv_xe_de_dc_decide(
	uint32_t holders,
	unsigned holder,
	int get,
	uint32_t allowed,
	uint32_t *next)
{
	uint32_t bit;

	/* A holder outside the list is misuse. */
	*next = holders;
	if (holder >= XE_DC_HOLDERS)
		return XE_DC_MISUSE;
	bit = 1U << holder;

	/* A get: the holder holds nothing yet; the first of all switches the states off. */
	if (get) {
		if ((holders & bit) != 0U)
			return XE_DC_MISUSE;
		*next = holders | bit;
		if (holders == 0U)
			return XE_DC_WRITE_OFF;
		return XE_DC_NOTHING;
	}

	/* A put: the holder holds; the last lets the allowed states in. */
	if ((holders & bit) == 0U)
		return XE_DC_MISUSE;
	*next = holders & ~bit;
	if (*next == 0U && allowed != 0U)
		return XE_DC_WRITE_ALLOWED;
	return XE_DC_NOTHING;
}

/*
 * Reports nonzero when the wake lock covers a register while the given
 * DC states are enabled: the registers a DC state powers down always, and
 * those the DMC touches while DC5 or DC6 is enabled.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c
 * (intel_dmc_wl_check_range()).
 */
int
drv_xe_de_wake_covers(
	uint32_t offset,
	uint32_t dc_enabled)
{
	int inside;

	/* The registers a DC state powers down. */
	inside = xe_de_in(xe_de_powered_off, sizeof(xe_de_powered_off) / sizeof(xe_de_powered_off[0]), offset);
	if (inside)
		return 1;

	/* Without DC5 or DC6 nothing else is covered. */
	if ((dc_enabled & (XE_DE_DC_UPTO_DC5 | XE_DE_DC_UPTO_DC6)) == 0U)
		return 0;

	/* The registers the DMC touches around DC5 and DC6. */
	inside = xe_de_in(xe_de_dc5_dc6, sizeof(xe_de_dc5_dc6) / sizeof(xe_de_dc5_dc6[0]), offset);
	if (inside)
		return 1;

	/* Succeeded: the register is never powered down. */
	return 0;
}

/* Reports nonzero when a register lies in one of the ranges. */
static int
xe_de_in(
	const struct xe_de_range *ranges,
	unsigned count,
	uint32_t offset)
{
	unsigned index;

	/* Looks at each range. */
	for (index = 0U; index < count; index++) {
		if (offset >= ranges[index].first && offset <= ranges[index].last)
			return 1;
	}

	/* Succeeded: no range holds it. */
	return 0;
}

/*
 * Holds the wake lock for an access to a register when the lock is on
 * and covers the register; the first holder asks the DMC and waits for
 * its acknowledgment.  Reports nonzero when the access holds it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c (intel_dmc_wl_get()).
 */
static int
xe_de_wake_get(
	struct xe_de *de,
	uint32_t offset)
{
	struct xe_de_power *power;
	unsigned long enabled;
	int covers;

	/* A view without the power state, and a display without the wake lock, never hold it. */
	power = de->power;
	if (power == NULL || power->wake_supported == 0U)
		return 0;

	/* Counts the access as a holder when the lock covers the register. */
	enabled = spin_lock_irqsave(&power->lock);

	covers = drv_xe_de_wake_covers(offset, power->dc_enabled);
	if (!covers) {
		spin_unlock_irqrestore(&power->lock, enabled);
		return 0;
	}

	power->wake_users++;
	if (power->wake_on != 0U && power->wake_taken == 0U)
		xe_de_wake_take_locked(de);

	spin_unlock_irqrestore(&power->lock, enabled);

	/* Succeeded: the access holds the lock. */
	return 1;
}

/*
 * Ends an access's hold of the wake lock; the last holder lets the lock
 * go at once.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c (intel_dmc_wl_put(),
 * intel_dmc_wl_work(); the release here does not wait the 50 ms the
 * delayed work would).
 */
static void
xe_de_wake_put(
	struct xe_de *de,
	int held)
{
	struct xe_de_power *power;
	unsigned long enabled;

	/* An access that did not hold it has nothing to end. */
	if (!held)
		return;
	power = de->power;

	/* One holder fewer; the last lets the lock go. */
	enabled = spin_lock_irqsave(&power->lock);

	if (power->wake_users != 0U)
		power->wake_users--;
	if (power->wake_users == 0U && power->wake_taken != 0U)
		xe_de_wake_release_locked(de);

	spin_unlock_irqrestore(&power->lock, enabled);
}

/*
 * Asks the DMC to leave its DC state and waits, without sleeping, for its
 * acknowledgment.  The caller holds the lock.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c (__intel_dmc_wl_take()).
 */
static void
xe_de_wake_take_locked(
	struct xe_de *de)
{
	struct xe_de_power *power;
	uint32_t value;
	int error;

	power = de->power;

	/* Sets the request. */
	value = drv_xe_mmio_read32(de->mmio, XE_DE_WAKE_CONTROL);
	drv_xe_mmio_write32(de->mmio, XE_DE_WAKE_CONTROL, value | XE_DE_WAKE_REQUEST);

	/* Waits for the acknowledgment, reading without a pause. */
	error = drv_xe_mmio_wait32(de->mmio, XE_DE_WAKE_CONTROL, XE_DE_WAKE_ACK, XE_DE_WAKE_ACK, XE_DE_WAKE_TIMEOUT_US, 0, NULL);
	if (error != 0) {
		power->wake_timeouts++;
		return;
	}

	/* The DMC left its state and stays out until the release. */
	power->wake_taken = 1U;
}

/*
 * Withdraws the wake lock request and waits, without sleeping, for the
 * acknowledgment to go.  The caller holds the lock.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dmc_wl.c (intel_dmc_wl_work()).
 */
static void
xe_de_wake_release_locked(
	struct xe_de *de)
{
	struct xe_de_power *power;
	uint32_t value;
	int error;

	power = de->power;

	/* Clears the request. */
	value = drv_xe_mmio_read32(de->mmio, XE_DE_WAKE_CONTROL);
	drv_xe_mmio_write32(de->mmio, XE_DE_WAKE_CONTROL, value & ~XE_DE_WAKE_REQUEST);

	/* The lock is not held from here on, whether or not the acknowledgment goes in time. */
	power->wake_taken = 0U;

	/* Waits for the acknowledgment to go. */
	error = drv_xe_mmio_wait32(de->mmio, XE_DE_WAKE_CONTROL, XE_DE_WAKE_ACK, 0U, XE_DE_WAKE_TIMEOUT_US, 0, NULL);
	if (error != 0)
		power->wake_timeouts++;
}

/*
 * Writes the DC states into the enable word, keeping its other bits, and
 * writes it again until enough reads in a row agree (a DMC sometimes
 * keeps its old word for a while).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (gen9_set_dc_state(), gen9_write_dc_state()).
 */
static void
xe_de_dc_write(
	struct xe_de *de,
	uint32_t state)
{
	struct xe_de_power *power;
	unsigned long enabled;
	uint32_t word;
	uint32_t value;
	unsigned rewrites;
	unsigned rereads;

	power = de->power;

	/* The enable word is written only by the one that holds the DC lock. */
	if (!mutex_owned(&power->dc_lock)) {
		power->dc_misuse++;
		if (power->dc_misuse == 1U)
			kern_logf("xe: display: XXX the DC state written without the DC lock\n");
	}

	/* The word with its DC bits replaced. */
	word = drv_xe_de_read(de, XE_DE_DC_ENABLE);
	word = (word & ~XE_DE_DC_MASK) | (state & XE_DE_DC_MASK);
	drv_xe_de_write(de, XE_DE_DC_ENABLE, word);

	/* Reads it back until it agrees enough times, writing it again whenever it does not. */
	rewrites = 0U;
	rereads = 0U;
	value = word;
	while (rewrites < XE_DE_DC_REWRITES) {
		value = drv_xe_de_read(de, XE_DE_DC_ENABLE);
		if (value != word) {
			drv_xe_de_write(de, XE_DE_DC_ENABLE, word);
			rewrites++;
			rereads = 0U;
		} else {
			rereads++;
			if (rereads >= XE_DE_DC_REREADS)
				break;
		}
	}

	/* A word that never agreed is logged. */
	if (value != word) {
		kern_logf("xe: display: the DC state 0x%08x did not take (0x%08x)\n",
		    (unsigned)word,
		    (unsigned)value);
	}

	/* Records the states the word now enables. */
	enabled = spin_lock_irqsave(&power->lock);

	power->dc_enabled = value & XE_DE_DC_MASK;

	spin_unlock_irqrestore(&power->lock, enabled);
}

/*
 * ==== The display core's sleep (power-well.h) ====
 */

/* Turns one power well on through the driver's request. */
int
drv_xe_de_well_on(
	struct xe_de *de,
	unsigned well)
{
	UNUSED_PARAMETER(de);
	UNUSED_PARAMETER(well);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Turns one power well off through the driver's request. */
int
drv_xe_de_well_off(
	struct xe_de *de,
	unsigned well)
{
	UNUSED_PARAMETER(de);
	UNUSED_PARAMETER(well);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Moves the wells the BIOS requests to the driver's request. */
void
drv_xe_de_wells_sync(
	struct xe_de *de)
{
	UNUSED_PARAMETER(de);

	/* XXX unimplemented. */
}

/* Enters DC9. */
int
drv_xe_de_enter_dc9(
	struct xe_de *de)
{
	UNUSED_PARAMETER(de);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Leaves DC9. */
int
drv_xe_de_leave_dc9(
	struct xe_de *de)
{
	UNUSED_PARAMETER(de);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* The display core's power down before the CD clock stops. */
int
drv_xe_de_core_down_a(
	struct xe_de *de)
{
	UNUSED_PARAMETER(de);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* The display core's power down after the CD clock stopped. */
int
drv_xe_de_core_down_b(
	struct xe_de *de)
{
	UNUSED_PARAMETER(de);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* The display core's power up before the CD clock starts. */
int
drv_xe_de_core_up_a(
	struct xe_de *de)
{
	UNUSED_PARAMETER(de);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* The display core's power up after the CD clock started. */
int
drv_xe_de_core_up_b(
	struct xe_de *de)
{
	UNUSED_PARAMETER(de);

	/* XXX unimplemented. */
	return ENOSYS;
}
