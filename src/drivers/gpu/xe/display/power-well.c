/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display engine's register access and power (see power-well.h).
 *
 * The driver takes over the requests of the wells the firmware left on,
 * and turns a well on or off through its own request alone (the firmware's,
 * the KVMR's and the debug requests are never written; a well another
 * requester keeps on stays on).  The DC states are the DMC's; the driver
 * tells the DMC which it may enter, and holds them off while it has no DMC
 * program loaded or while a holder of the "DC off" reference needs every
 * register powered.  A DC state's entry and exit are the hardware's own;
 * disabling the states completes before the enable word's write returns.
 * DC9 is the one state the driver enters itself, with the display core down
 * and only the sleep holding the DC states off.
 *
 * The wake lock is taken without sleeping, so a register access from any
 * context may need it; it is let go as soon as its last user ends.
 */

#include "power-well.h"
#include "de-regs.h"
#include "../mmio.h"
#include "../platform.h"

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
 * The last index of the wells the driver manages (power wells 1 and 2 and
 * the pipes' wells A to D; the indices between 2 and 5 are not wells the
 * driver turns on); power well 1's index is in de-regs.h.
 */
#define XE_DE_WELL_PIPE_B		6U
#define XE_DE_WELL_PIPE_C		7U
#define XE_DE_WELL_LAST			XE_DE_WELL_PIPE_D

/*
 * The KVMR's and the debug requests of the power wells (the firmware's and
 * the driver's are in de-regs.h), the fuse status register and the bits
 * that show the power gates' fuses distributed.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (HSW_PWR_WELL_CTL3,
 * HSW_PWR_WELL_CTL4, SKL_FUSE_STATUS, SKL_FUSE_PG_DIST_STATUS).
 */
#define XE_DE_WELL_KVMR			0x45408U
#define XE_DE_WELL_DEBUG		0x4540cU
#define XE_DE_FUSE_STATUS		0x42000U
#define XE_DE_FUSE_PG0			(1U << 27)
#define XE_DE_FUSE_PG1			(1U << 26)

/*
 * The registers of the display core's power down and up: the AUX
 * channels' controls (the first and the distance of the next, the
 * channel count, the power request in bit 19), the display buffer
 * slices' controls (the power request in bit 31 and its state in bit 30)
 * and how long a slice's state may take, the power demand's two words
 * (the slice count in bits 5:4 of the first; the request in bit 31 of the
 * second) with the status word's in-flight bit and the PUnit's time to
 * answer, the PCH and PICA reset handshake word (bit 4 and bit 6), the
 * bandwidth buddy's words (control and page mask of two buddies, 16 bytes
 * apart), and the DMCs whose event handlers the power down turns off: the
 * main one and the pipe DMCs of pipes A to C, which are the ones the
 * display 20 firmware package carries (display 14's carries pipe D's too,
 * XE_DISPLAY_DMC_PIPE_D).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_regs.h
 * (_XELPDP_USBC1_AUX_CH_CTL, XELPDP_DP_AUX_CH_CTL_POWER_REQUEST),
 * skl_watermark_regs.h (_DBUF_CTL_S0 to _DBUF_CTL_S3, DBUF_POWER_REQUEST,
 * DBUF_POWER_STATE), intel_display_regs.h (XELPDP_INITIATE_PMDEMAND_REQUEST,
 * XELPDP_PMDEMAND_DBUFS_MASK, XELPDP_PMDEMAND_REQ_ENABLE,
 * HSW_NDE_RSTWRN_OPT, RESET_PCH_HANDSHAKE_ENABLE,
 * MTL_RESET_PICA_HANDSHAKE_EN, _BW_BUDDY0_CTL, _BW_BUDDY0_PAGE_MASK,
 * DISP_ARB_CTL2, DISP_IPC_ENABLE) and intel_display_power.c
 * (gen9_dbuf_slice_set(): 10 us; intel_pmdemand_wait(): 10 ms).
 */
#define XE_DE_AUX_CONTROL		0x16f210U
#define XE_DE_AUX_STRIDE		0x200U
#define XE_DE_AUX_CHANNELS		6U
#define XE_DE_AUX_POWER_REQUEST		0x00080000U
#define XE_DE_DMC_PIPES			3U
#define XE_DE_DMCS			(1U + XE_DE_DMC_PIPES)
#define XE_DE_DBUF_SLICES		4U
#define XE_DE_DBUF_REQUEST		0x80000000U
#define XE_DE_DBUF_STATE		0x40000000U
#define XE_DE_DBUF_TIMEOUT_US		10U
#define XE_DE_DEMAND_WORD0		0x45230U
#define XE_DE_DEMAND_WORD1		0x45234U
#define XE_DE_DEMAND_DBUFS_MASK		0x00000030U
#define XE_DE_DEMAND_DBUFS_SHIFT	4U
#define XE_DE_DEMAND_DBUFS_MOST		3U
#define XE_DE_DEMAND_ENABLE		0x80000000U
#define XE_DE_DEMAND_STATUS		0x46440U
#define XE_DE_DEMAND_INFLIGHT		0x04000000U
#define XE_DE_DEMAND_TIMEOUT_US		10000U
#define XE_DE_RESET_OPTION		0x46408U
#define XE_DE_RESET_HANDSHAKES		0x00000050U
#define XE_DE_BUDDY_FIRST		0x45130U
#define XE_DE_BUDDY_STRIDE		0x10U
#define XE_DE_BUDDY_WORDS		4U

/*
 * Where the AUX channels of ports A and B are on a display with
 * XE_DISPLAY_LEGACY_AB (the control of A, the distance of B's, and the
 * index of A among the six channels, which follow the Type-C ports').
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_dp_aux_regs.h lines 21 to 45 (_DPA_AUX_CH_CTL, _DPB_AUX_CH_CTL,
 * XELPDP_DP_AUX_CH_CTL).
 */
#define XE_DE_AUX_LEGACY		0x64010U
#define XE_DE_AUX_LEGACY_STRIDE		0x100U
#define XE_DE_AUX_CHANNEL_A		4U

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
static int xe_de_dc_write(struct xe_de *de, uint32_t state);
static int xe_de_well_known(unsigned well);
static uint32_t xe_de_aux_control(uint32_t traits, unsigned channel);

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

	/* No well taken over yet, no well lit again by a sleep, and no DC9. */
	power->wells_taken = 0U;
	power->wells_sleep = 0U;
	power->dc9 = 0U;

	/* No display gate until the engine's owner names one. */
	power->gate = NULL;

	/* Display 20's layout until the engine's owner names the version's. */
	power->traits = 0U;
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

	/* The display version's differences, which the power state keeps; a view without one has none. */
	de->traits = 0U;
	if (power != NULL)
		de->traits = power->traits;
}

/*
 * Names the display version's differences from display 20 in the
 * device's power state, for the views made after it.
 */
void
drv_xe_de_power_traits_set(
	struct xe_de_power *power,
	uint32_t traits)
{
	/* The bits every later view copies. */
	power->traits = traits;
}

/*
 * Names the traits of a view made without a power state.
 */
void
drv_xe_de_traits_set(
	struct xe_de *de,
	uint32_t traits)
{
	/* The bits this view reports. */
	de->traits = traits;
}

/*
 * Reports the view's traits.
 */
uint32_t
drv_xe_de_traits(
	const struct xe_de *de)
{
	/* Succeeded: the display version's differences from display 20. */
	return de->traits;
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
 * Takes over the request of every lit well among power well 1, power
 * well 2 and the pipes' wells A to D.
 *
 * For each well the firmware requested: the driver's request is set,
 * the well's state is waited for (it was on, so it stays on), and the
 * firmware's request is cleared, so the well follows the driver's word
 * alone.  A well the firmware left off is not touched.  Power well 1 is
 * taken too, so that the display core's power down can turn it off
 * through the driver's request.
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

	/* Power well 1 first, then power well 2 and the pipes' wells, which depend on it. */
	for (index = XE_DE_WELL_1; index <= XE_DE_WELL_LAST; index++) {
		/* Only power wells 1 and 2 and the pipes' wells A to D. */
		if (!xe_de_well_known(index))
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

	/* While DC9 is entered the DC states are not the holders' to change. */
	if (power->dc9 != 0U) {
		xe_de_dc_misuse(power, "get", holder);
		mutex_unlock(&power->dc_lock);
		return;
	}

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

	/* While DC9 is entered the DC states are not the holders' to change. */
	if (power->dc9 != 0U) {
		xe_de_dc_misuse(power, "put", holder);
		mutex_unlock(&power->dc_lock);
		return;
	}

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
 * keeps its old word for a while).  Reports ETIMEDOUT when the word never
 * read back as written (the callers that only disable or enable the
 * allowed states leave it at the line it logs), else 0.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (gen9_set_dc_state(), gen9_write_dc_state()).
 */
static int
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

	/* The word did not take. */
	if (value != word)
		return ETIMEDOUT;

	/* Succeeded: the word reads back as written. */
	return 0;
}

/*
 * ==== The display core's sleep (power-well.h) ====
 */

/* Reports nonzero for the wells the driver turns on: power wells 1 and 2 and the pipes' wells A to D. */
static int
xe_de_well_known(
	unsigned well)
{
	/* Power wells 1 and 2. */
	if (well == XE_DE_WELL_1 || well == XE_DE_WELL_2)
		return 1;

	/* The pipes' wells A to D. */
	if (well >= XE_DE_WELL_PIPE_A && well <= XE_DE_WELL_PIPE_D)
		return 1;

	/* Succeeded: not a well the driver turns on. */
	return 0;
}

/*
 * The request bits of every well index the driver's request word keeps
 * (0 to the last of the pipes' wells).
 */
static uint32_t
xe_de_well_requests(void)
{
	uint32_t requests;
	unsigned index;

	/* One request bit per index. */
	requests = 0U;
	for (index = 0U; index <= XE_DE_WELL_LAST; index++)
		requests |= XE_DE_WELL_REQUEST(index);

	/* Succeeded: the request bits of the whole range. */
	return requests;
}

/*
 * Reads the requests of one well that are not the driver's: bit 0 for
 * the firmware's, bit 1 for the KVMR's and bit 2 for the debug request.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_requesters()).
 */
static unsigned
xe_de_well_others(
	struct xe_de *de,
	unsigned well)
{
	uint32_t request;
	unsigned others;

	/* The firmware's request, then the KVMR's and the debug request. */
	request = XE_DE_WELL_REQUEST(well);
	others = 0U;
	if ((drv_xe_de_read(de, XE_DE_WELL_FIRMWARE) & request) != 0U)
		others |= 1U;
	if ((drv_xe_de_read(de, XE_DE_WELL_KVMR) & request) != 0U)
		others |= 2U;
	if ((drv_xe_de_read(de, XE_DE_WELL_DEBUG) & request) != 0U)
		others |= 4U;

	/* Succeeded: who else requests the well. */
	return others;
}

/*
 * Turns one power well on through the driver's request.  Power well 1
 * waits for the fuse of power gate 0 before the request is written and
 * for the fuse of power gate 1 after its state shows; a well that does
 * not come on has its request put back as it was.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_enable(), gen9_wait_for_power_well_fuses()).
 */
int
drv_xe_de_well_on(
	struct xe_de *de,
	unsigned well)
{
	struct xe_de_power *power;
	uint32_t request;
	uint32_t before;
	uint32_t last;
	int error;

	/* Only the wells the driver turns on, and only on a view with the power state. */
	power = de->power;
	if (power == NULL || !xe_de_well_known(well))
		return EINVAL;

	/* Power well 1 waits for the first power gate's fuse before it is requested. */
	if (well == XE_DE_WELL_1) {
		error = drv_xe_de_wait(de, XE_DE_FUSE_STATUS, XE_DE_FUSE_PG0, XE_DE_FUSE_PG0, XE_DE_WELL_TIMEOUT_US, &last);
		if (error != 0) {
			kern_logf("xe: display: power gate 0 is not distributed (fuse 0x%08x)\n", (unsigned)last);
			return error;
		}
	}

	/* The driver's request is set, and the well shows its state. */
	request = XE_DE_WELL_REQUEST(well);
	before = drv_xe_de_rmw(de, XE_DE_WELL_DRIVER, 0U, request);
	error = drv_xe_de_wait(de, XE_DE_WELL_DRIVER, XE_DE_WELL_STATE(well), XE_DE_WELL_STATE(well), XE_DE_WELL_TIMEOUT_US, &last);

	/* Power well 1 shows the second power gate's fuse after its state. */
	if (error == 0 && well == XE_DE_WELL_1) {
		error = drv_xe_de_wait(de, XE_DE_FUSE_STATUS, XE_DE_FUSE_PG1, XE_DE_FUSE_PG1, XE_DE_WELL_TIMEOUT_US, &last);
		if (error != 0)
			kern_logf("xe: display: power gate 1 is not distributed (fuse 0x%08x)\n", (unsigned)last);
	} else if (error != 0) {
		kern_logf("xe: display: power well %u did not come on (driver 0x%08x)\n", well, (unsigned)last);
	}

	/* A well that did not come on has its request put back as it was. */
	if (error != 0) {
		if ((before & request) == 0U)
			(void)drv_xe_de_rmw(de, XE_DE_WELL_DRIVER, request, 0U);
		return error;
	}

	/* Succeeded: the driver keeps the well on. */
	power->wells_taken |= 1U << well;
	return 0;
}

/*
 * Turns one power well off through the driver's request alone.  When
 * another requester keeps the well on, or its state does not clear in
 * time, the well is left as it is and a line names the requesters.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_disable(), hsw_wait_for_power_well_disable()).
 */
int
drv_xe_de_well_off(
	struct xe_de *de,
	unsigned well)
{
	struct xe_de_power *power;
	uint32_t last;
	unsigned others;
	int error;

	/* An index outside the request word's wells is ignored. */
	power = de->power;
	if (power == NULL || well > XE_DE_WELL_LAST)
		return 0;

	/* The driver's request goes, and the well is no longer the driver's. */
	(void)drv_xe_de_rmw(de, XE_DE_WELL_DRIVER, XE_DE_WELL_REQUEST(well), 0U);
	power->wells_taken &= ~(1U << well);

	/* Another requester keeps the well on: it is not waited for. */
	others = xe_de_well_others(de, well);
	if (others != 0U) {
		kern_logf("xe: display: power well %u stays on (bios %u kvmr %u debug %u)\n",
		    well,
		    others & 1U,
		    (others >> 1) & 1U,
		    (others >> 2) & 1U);
		return 0;
	}

	/* No one else requests it: its state is waited for. */
	error = drv_xe_de_wait(de, XE_DE_WELL_DRIVER, XE_DE_WELL_STATE(well), 0U, XE_DE_WELL_TIMEOUT_US, &last);
	if (error == 0)
		return 0;

	/* A requester may have come meanwhile; the well stays on either way. */
	others = xe_de_well_others(de, well);
	kern_logf("xe: display: power well %u stays on (bios %u kvmr %u debug %u)\n",
	    well,
	    others & 1U,
	    (others >> 1) & 1U,
	    (others >> 2) & 1U);
	return 0;
}

/*
 * Moves the requests the firmware holds on the wells the driver turns on
 * to the driver's request, from the parent to the children.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (hsw_power_well_sync_hw()) and intel_display_power.c
 * (intel_power_domains_sync_hw()).
 */
void
drv_xe_de_wells_sync(
	struct xe_de *de)
{
	struct xe_de_power *power;
	uint32_t request;
	uint32_t last;
	unsigned index;
	int error;

	/* A view without the power state has no well to move. */
	power = de->power;
	if (power == NULL)
		return;

	/* Nothing is written for a well the firmware does not request. */
	for (index = XE_DE_WELL_1; index <= XE_DE_WELL_LAST; index++) {
		if (!xe_de_well_known(index))
			continue;
		request = XE_DE_WELL_REQUEST(index);
		if ((drv_xe_de_read(de, XE_DE_WELL_FIRMWARE) & request) == 0U)
			continue;

		/* The driver requests the well too, and the well shows its state. */
		(void)drv_xe_de_rmw(de, XE_DE_WELL_DRIVER, 0U, request);
		error = drv_xe_de_wait(de, XE_DE_WELL_DRIVER, XE_DE_WELL_STATE(index), XE_DE_WELL_STATE(index), XE_DE_WELL_TIMEOUT_US, &last);
		if (error != 0)
			kern_logf("xe: display: power well %u did not stay on (driver 0x%08x)\n", index, (unsigned)last);

		/* The firmware's request goes, so the driver's alone keeps the well. */
		(void)drv_xe_de_rmw(de, XE_DE_WELL_FIRMWARE, request, 0U);
		power->wells_taken |= 1U << index;
	}
}

/*
 * Logs why DC9 is not entered, with the four requesters' words of the
 * power wells.
 */
static void
xe_de_dc9_refused(
	struct xe_de *de,
	const char *why)
{
	kern_logf("xe: display: DC9 is not entered: %s (bios 0x%08x driver 0x%08x kvmr 0x%08x debug 0x%08x)\n",
	    why,
	    (unsigned)drv_xe_de_read(de, XE_DE_WELL_FIRMWARE),
	    (unsigned)drv_xe_de_read(de, XE_DE_WELL_DRIVER),
	    (unsigned)drv_xe_de_read(de, XE_DE_WELL_KVMR),
	    (unsigned)drv_xe_de_read(de, XE_DE_WELL_DEBUG));
}

/*
 * Enters DC9 once the sleep alone holds the DC states off, the driver
 * requests no power well and DC5 and DC6 are not enabled.  The other
 * requesters' bits are not a condition: they are in the line that logs a
 * refusal.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (assert_can_enable_dc9(), bxt_enable_dc9(), gen9_set_dc_state()).
 */
int
drv_xe_de_enter_dc9(
	struct xe_de *de)
{
	struct xe_de_power *power;
	const char *why;
	int error;

	/* A view without the power state enters nothing. */
	power = de->power;
	if (power == NULL)
		return EINVAL;

	/* The DC states and the DC9 mark change under the DC lock. */
	mutex_lock(&power->dc_lock);

	/* What stops DC9 from being entered: another holder, DC9 already, a well requested, DC5 or DC6. */
	why = NULL;
	if (power->dc_holders != (1U << XE_DC_SLEEP))
		why = "the sleep is not the only holder";
	else if (power->dc9 != 0U)
		why = "DC9 is already entered";
	else if ((drv_xe_de_read(de, XE_DE_WELL_DRIVER) & xe_de_well_requests()) != 0U)
		why = "a power well is still requested";
	else if ((drv_xe_de_read(de, XE_DE_DC_ENABLE) & (XE_DE_DC_UPTO_DC5 | XE_DE_DC_UPTO_DC6)) != 0U)
		why = "DC5 or DC6 is enabled";
	if (why != NULL) {
		xe_de_dc9_refused(de, why);
		mutex_unlock(&power->dc_lock);
		return EBUSY;
	}

	/* DC9 is written; it counts as entered even when it did not read back, so that leaving writes it off. */
	error = xe_de_dc_write(de, XE_DE_DC_DC9);
	power->dc9 = 1U;

	mutex_unlock(&power->dc_lock);

	/* Succeeded or not: the write's result. */
	return error;
}

/*
 * Leaves DC9: the DC states are written off and the DC9 mark goes.  The
 * sleep keeps holding the states off.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (bxt_disable_dc9(), gen9_set_dc_state()).
 */
int
drv_xe_de_leave_dc9(
	struct xe_de *de)
{
	struct xe_de_power *power;

	/* A view without the power state has not entered DC9. */
	power = de->power;
	if (power == NULL)
		return 0;

	/* DC9 not entered: nothing to write. */
	mutex_lock(&power->dc_lock);
	if (power->dc9 == 0U) {
		mutex_unlock(&power->dc_lock);
		return 0;
	}

	/* The enable word loses DC9 (a word that does not take is logged). */
	(void)xe_de_dc_write(de, 0U);
	power->dc9 = 0U;

	mutex_unlock(&power->dc_lock);

	/* Succeeded: DC9 is left. */
	return 0;
}

/*
 * Waits for the PUnit to have answered the last power demand and none to
 * be in flight (the request bit of the second word, the in-flight bit of
 * the status).  A wait that runs out is a line; nothing is written
 * by the caller then.  Returns 0, or ETIMEDOUT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pmdemand.c
 * (intel_pmdemand_check_prev_transaction()).
 */
static int
xe_de_demand_idle(
	struct xe_de *de)
{
	uint32_t last;
	int error;

	/* The request of the second word is answered. */
	error = drv_xe_de_wait(de, XE_DE_DEMAND_WORD1, XE_DE_DEMAND_ENABLE, 0U, XE_DE_DEMAND_TIMEOUT_US, &last);
	if (error != 0) {
		kern_logf("xe: display: the previous power demand was not answered (0x%08x)\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/* No transaction is in flight. */
	error = drv_xe_de_wait(de, XE_DE_DEMAND_STATUS, XE_DE_DEMAND_INFLIGHT, 0U, XE_DE_DEMAND_TIMEOUT_US, &last);
	if (error != 0) {
		kern_logf("xe: display: a power demand is still in flight (0x%08x)\n", (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: nothing is pending. */
	return 0;
}

/*
 * Tells the PUnit how many display buffer slices are powered: the
 * previous request is waited for first (nothing is written when it was
 * not answered), the slice count of the first word and the request bit of
 * the second are written, and the answer is waited for.  Returns 0, or
 * ETIMEDOUT with a line (the previous request, or this one, not answered).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pmdemand.c
 * (intel_pmdemand_program_dbuf(), intel_pmdemand_wait()).
 */
static int
xe_de_demand_slices(
	struct xe_de *de,
	uint32_t slices)
{
	uint32_t count;
	uint32_t last;
	uint32_t bits;
	int error;

	/* The slice count the PUnit takes: the slices powered, at most three. */
	count = 0U;
	for (bits = slices; bits != 0U; bits &= bits - 1U)
		count++;
	if (count > XE_DE_DEMAND_DBUFS_MOST)
		count = XE_DE_DEMAND_DBUFS_MOST;

	/* The previous request is answered before this one is written. */
	error = xe_de_demand_idle(de);
	if (error != 0)
		return error;

	/* The slice count, then the request bit. */
	(void)drv_xe_de_rmw(de, XE_DE_DEMAND_WORD0, XE_DE_DEMAND_DBUFS_MASK, count << XE_DE_DEMAND_DBUFS_SHIFT);
	(void)drv_xe_de_rmw(de, XE_DE_DEMAND_WORD1, 0U, XE_DE_DEMAND_ENABLE);

	/* The PUnit answers by clearing the request bit. */
	error = drv_xe_de_wait(de, XE_DE_DEMAND_WORD1, XE_DE_DEMAND_ENABLE, 0U, XE_DE_DEMAND_TIMEOUT_US, &last);
	if (error != 0) {
		kern_logf("xe: display: the PUnit did not answer the power demand (slices %u, 0x%08x)\n", (unsigned)count, (unsigned)last);
		return ETIMEDOUT;
	}

	/* Succeeded: the PUnit took the slice count. */
	return 0;
}

/*
 * Powers one display buffer slice on or off by its control's request bit
 * alone (the tracker's fields are kept) and reads its state after 10 us;
 * a state that does not follow is a line.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (gen9_dbuf_slice_set()).
 */
static void
xe_de_dbuf_slice_set(
	struct xe_de *de,
	unsigned slice,
	int on)
{
	static const uint32_t controls[XE_DE_DBUF_SLICES] = { 0x45008U, 0x44fe8U, 0x44300U, 0x44304U };
	uint32_t want;
	uint32_t last;
	int error;

	/* The request bit alone changes. */
	want = 0U;
	if (on)
		want = XE_DE_DBUF_STATE;
	(void)drv_xe_de_rmw(de, controls[slice], XE_DE_DBUF_REQUEST, on ? XE_DE_DBUF_REQUEST : 0U);

	/* The state follows the request. */
	error = drv_xe_de_wait(de, controls[slice], XE_DE_DBUF_STATE, want, XE_DE_DBUF_TIMEOUT_US, &last);
	if (error != 0)
		kern_logf("xe: display: display buffer slice %u did not turn %s (0x%08x)\n", slice, on ? "on" : "off", (unsigned)last);
}

/*
 * Latches the PHYs for power well 1's going off, or lets them go.
 *
 * Only a display with XE_DISPLAY_HOLD_PHY has the latch; on another
 * display nothing is written.  The enable word's other bits are kept.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_display_power.c
 * lines 1685 to 1687 and 1754 to 1756 (icl_display_core_init(),
 * icl_display_core_uninit()).
 */
void
drv_xe_de_phy_hold(
	struct xe_de *de,
	int hold)
{
	uint32_t traits;

	/* Reads whether the display has the latch. */
	traits = drv_xe_de_traits(de);

	/* A display without the latch has nothing to write. */
	if ((traits & XE_DISPLAY_HOLD_PHY) == 0U)
		return;

	/* The latch bits set to hold the PHYs, cleared to let them go. */
	if (hold != 0)
		(void)drv_xe_de_rmw(de, XE_DE_DC_ENABLE, 0U, XE_DE_DC_HOLD_PHY | XE_DE_DC_HOLD_PHY_CLKREQ);
	else
		(void)drv_xe_de_rmw(de, XE_DE_DC_ENABLE, XE_DE_DC_HOLD_PHY | XE_DE_DC_HOLD_PHY_CLKREQ, 0U);
}

/* Reports the control register of an AUX channel (0 for a channel the display lacks): 0 to 3 the Type-C ports', 4 and 5 ports A and B. */
static uint32_t
xe_de_aux_control(
	uint32_t traits,
	unsigned channel)
{
	/* A channel beyond the six does not exist. */
	if (channel >= XE_DE_AUX_CHANNELS)
		return 0U;

	/* Ports A and B have their channels apart from the Type-C ports' on a display with the legacy layout. */
	if ((traits & XE_DISPLAY_LEGACY_AB) != 0U && channel >= XE_DE_AUX_CHANNEL_A)
		return XE_DE_AUX_LEGACY + (channel - XE_DE_AUX_CHANNEL_A) * XE_DE_AUX_LEGACY_STRIDE;

	/* The other channels follow each other. */
	return XE_DE_AUX_CONTROL + channel * XE_DE_AUX_STRIDE;
}

/* Reports where a DMC's event handlers are: 0 the main DMC, 1 to 4 the pipe DMCs of pipes A to D. */
static uint32_t
xe_de_dmc_base(
	unsigned index)
{
	/* The main DMC's block. */
	if (index == 0U)
		return XE_DE_DMC_MAIN_BASE;

	/* The pipe DMCs' blocks follow each other. */
	return XE_DE_DMC_PIPE_BASE + XE_DE_DMC_PIPE_STRIDE * (index - 1U);
}

/*
 * The display core's power down before the CD clock stops.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (icl_display_core_uninit(), gen9_dbuf_disable()),
 * intel_display_power_well.c (hsw_power_well_disable()) and
 * intel_dmc.c (intel_dmc_disable_program(),
 * disable_all_event_handlers()).
 */
int
drv_xe_de_core_down_a(
	struct xe_de *de)
{
	static const unsigned lit[] = { XE_DE_WELL_PIPE_D, XE_DE_WELL_PIPE_C, XE_DE_WELL_PIPE_B, XE_DE_WELL_PIPE_A, XE_DE_WELL_2 };
	struct xe_de_power *power;
	uint32_t control;
	uint32_t base;
	uint32_t off;
	uint32_t driver;
	uint32_t traits;
	unsigned channel;
	unsigned handler;
	unsigned index;
	unsigned dmcs;
	unsigned slice;

	/* A view without the power state has nothing to power down. */
	power = de->power;
	if (power == NULL)
		return 0;

	/* D0: an AUX channel still requesting its power is let go, with a line. */
	traits = drv_xe_de_traits(de);
	for (channel = 0U; channel < XE_DE_AUX_CHANNELS; channel++) {
		control = drv_xe_de_read(de, xe_de_aux_control(traits, channel));
		if ((control & XE_DE_AUX_POWER_REQUEST) == 0U)
			continue;
		kern_logf("xe: display: AUX channel %u still requested its power\n", channel);
		(void)drv_xe_de_rmw(de, xe_de_aux_control(traits, channel), XE_DE_AUX_POWER_REQUEST, 0U);
	}

	/* D1: the wells the driver requests now are remembered, power well 2 and the pipes' wells A to D. */
	driver = drv_xe_de_read(de, XE_DE_WELL_DRIVER);
	power->wells_sleep = 0U;
	for (index = 0U; index < sizeof(lit) / sizeof(lit[0]); index++) {
		if ((driver & XE_DE_WELL_REQUEST(lit[index])) != 0U)
			power->wells_sleep |= 1U << lit[index];
	}

	/* D1: and turned off from the children to the parent. */
	for (index = 0U; index < sizeof(lit) / sizeof(lit[0]); index++) {
		if ((power->wells_sleep & (1U << lit[index])) == 0U)
			continue;
		(void)drv_xe_de_well_off(de, lit[index]);
	}

	/* D3: the main DMC's and pipes A to C's (and D's where the display has its program) event handlers are turned off, as the load does before it writes a program. */
	off = (XE_DE_DMC_TRIGGER_RISING << XE_DE_DMC_TRIGGER_SHIFT) | (XE_DE_DMC_EVENT_NEVER << XE_DE_DMC_EVENT_SHIFT);
	dmcs = XE_DE_DMCS;
	if ((traits & XE_DISPLAY_DMC_PIPE_D) != 0U)
		dmcs++;
	for (index = 0U; index < dmcs; index++) {
		base = xe_de_dmc_base(index);
		for (handler = 0U; handler < XE_DE_DMC_HANDLERS; handler++) {
			drv_xe_de_write(de, base + XE_DE_DMC_HANDLER_CONTROL + 4U * handler, off);
			drv_xe_de_write(de, base + XE_DE_DMC_HANDLER_ADDRESS + 4U * handler, 0U);
		}
	}

	/* D4: the display buffer slices are turned off, then the PUnit is told none is powered (a failure is a line only). */
	for (slice = 0U; slice < XE_DE_DBUF_SLICES; slice++)
		xe_de_dbuf_slice_set(de, slice, 0);
	(void)xe_de_demand_slices(de, 0U);

	/* Succeeded: the first half is down. */
	return 0;
}

/*
 * The display core's power down after the CD clock stopped: power well 1
 * off through the driver's request when the driver holds it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (icl_display_core_uninit()).
 */
int
drv_xe_de_core_down_b(
	struct xe_de *de)
{
	struct xe_de_power *power;
	unsigned others;

	/* A view without the power state has nothing to power down. */
	power = de->power;
	if (power == NULL)
		return 0;

	/* D5: power well 1 goes through the driver's request. */
	if ((power->wells_taken & (1U << XE_DE_WELL_1)) != 0U) {
		(void)drv_xe_de_well_off(de, XE_DE_WELL_1);
		return 0;
	}

	/* The driver does not request it: who does is a line. */
	others = xe_de_well_others(de, XE_DE_WELL_1);
	kern_logf("xe: display: power well 0 is not the driver's (bios %u kvmr %u debug %u)\n",
	    others & 1U,
	    (others >> 1) & 1U,
	    (others >> 2) & 1U);

	/* Succeeded: nothing of the driver's is left on. */
	return 0;
}

/*
 * The display core's power up before the CD clock starts.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (icl_display_core_init(), intel_pch_reset_handshake()).
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_display_power.c
 * lines 1685 to 1687 (icl_display_core_init(): the PHY latch let go after
 * power well 1).
 */
int
drv_xe_de_core_up_a(
	struct xe_de *de)
{
	struct xe_de_power *power;
	int error;

	/* A view without the power state cannot be powered up. */
	power = de->power;
	if (power == NULL)
		return EINVAL;

	/* U2: the PCH's and the PICA's reset handshakes are asked for. */
	(void)drv_xe_de_rmw(de, XE_DE_RESET_OPTION, XE_DE_RESET_HANDSHAKES, XE_DE_RESET_HANDSHAKES);

	/* U4: power well 1 through the driver's request. */
	error = drv_xe_de_well_on(de, XE_DE_WELL_1);
	if (error != 0)
		return error;

	/* U4: the PHYs latched for power well 1's going off are let go (display 14). */
	drv_xe_de_phy_hold(de, 0);

	/* Succeeded: power well 1 is on. */
	return 0;
}

/*
 * The display core's power up after the CD clock started.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power.c
 * (icl_display_core_init(), gen9_dbuf_enable(), tgl_bw_buddy_init()) and
 * skl_watermark.c (skl_watermark_ipc_update()).
 */
int
drv_xe_de_core_up_b(
	struct xe_de *de)
{
	static const unsigned lit[] = { XE_DE_WELL_2, XE_DE_WELL_PIPE_B, XE_DE_WELL_PIPE_C, XE_DE_WELL_PIPE_D };
	struct xe_de_power *power;
	uint32_t wells;
	unsigned index;
	unsigned slice;
	int first;
	int error;

	/* A view without the power state cannot be powered up. */
	power = de->power;
	if (power == NULL)
		return EINVAL;

	/* U5: the PUnit is told the slices first; a failure is the first error, and the slices are powered anyway. */
	first = xe_de_demand_slices(de, power->dbuf_slices);

	/* U5: the slices of the takeover are powered, the others are not. */
	for (slice = 0U; slice < XE_DE_DBUF_SLICES; slice++)
		xe_de_dbuf_slice_set(de, slice, (power->dbuf_slices & (1U << slice)) != 0U);

	/* U7: the wells found on when the core went down, but pipe A's, from the parent to the children. */
	wells = power->wells_sleep;
	power->wells_sleep = 0U;
	for (index = 0U; index < sizeof(lit) / sizeof(lit[0]); index++) {
		if ((wells & (1U << lit[index])) == 0U)
			continue;
		error = drv_xe_de_well_on(de, lit[index]);
		if (error != 0 && first == 0)
			first = error;
	}

	/* U7b: what the firmware requested while the core was down goes to the driver. */
	drv_xe_de_wells_sync(de);

	/* U8: the bandwidth buddy's words are what the takeover found. */
	for (index = 0U; index < XE_DE_BUDDY_WORDS; index++)
		drv_xe_de_write(de, XE_DE_BUDDY_FIRST + (index / 2U) * XE_DE_BUDDY_STRIDE + (index % 2U) * 4U, power->buddy[index]);

	/* U12: the isochronous priority control is as the takeover found it. */
	(void)drv_xe_de_rmw(de, XE_DE_ARB_CONTROL2, XE_DE_IPC_ENABLE, power->arb2 & XE_DE_IPC_ENABLE);

	/* Reports the first failure. */
	if (first != 0)
		return first;

	/* Succeeded: the second half is up. */
	return 0;
}
