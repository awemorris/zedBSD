/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Type-C ports' PHY ownership (see tc.h).
 *
 * On display 20 the handshake with the TCSS is a pair of bits in the
 * port's first buffer control: the driver sets the TCSS power request,
 * the PMC powers the PHY and reports the state; the TCSS firmware says
 * in the port's DDI status that the PHY is ready for the display, and
 * the driver sets the PHY ownership bit.  The same DDI status names the
 * pin assignment of an alternate mode sink, from which the display's
 * lanes follow: two with assignment D (the other two carry USB), four
 * with C or E.  A fixed connector has all four.
 */

#include "tc.h"
#include "cx0.h"
#include "outputs.h"
#include "ports.h"
#include "power-well.h"
#include "../platform.h"
#include "../xe.h"
#include <kern/kcrt.h>

#include <kern/klog.h>

#include <uapi/errno.h>

/* Marks a parameter the function receives but does not need. */
#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/*
 * The PICA's power well: its control, with the request and the status.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_regs.h (XE2LPD_PICA_PW_CTL,
 * XE2LPD_PICA_CTL_POWER_REQUEST, XE2LPD_PICA_CTL_POWER_STATUS) and
 * intel_display_power_well.c (xe2lpd_pica_power_well_enable(): 1 ms).
 */
#define XE_PICA_CONTROL			0x16fe04U
#define XE_PICA_REQUEST			0x80000000U
#define XE_PICA_STATUS			0x40000000U
#define XE_PICA_US			1000U

/*
 * The port's first buffer control's Type-C bits: the Thunderbolt IO
 * selection, the PHY ownership, the TCSS power request and its state.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h
 * (XELPDP_PORT_BUF_IO_SELECT_TBT, XELPDP_TC_PHY_OWNERSHIP,
 * XELPDP_TCSS_POWER_REQUEST, XELPDP_TCSS_POWER_STATE).
 */
#define XE_TC_IO_TBT			0x00000800U
#define XE_TC_OWNERSHIP			0x00000040U
#define XE_TC_POWER_REQUEST		0x00000020U
#define XE_TC_POWER_STATE		0x00000010U

/*
 * A Type-C port's DDI status in the TCSS (4 bytes apart): the pin
 * assignment (bits 28:25) and the ready flag; all ones while the TCSS is
 * in its cold state.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_TCSS_DDI_STATUS_1,
 * _TCSS_DDI_STATUS_2, TCSS_DDI_STATUS_PIN_ASSIGNMENT_MASK,
 * TCSS_DDI_STATUS_READY) and intel_tc.c (adlp_tc_phy_is_ready()).
 */
#define XE_TC_STATUS			0x161500U
#define XE_TC_STATUS_STRIDE		4U
#define XE_TC_PIN_SHIFT			25U
#define XE_TC_PIN_MASK			0x1e000000U
#define XE_TC_READY			0x00000004U
#define XE_TC_COLD			0xffffffffU

/*
 * The pin assignments: none, A to F.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_tc.h
 * (enum intel_tc_pin_assignment) and intel_tc.c (mtl_get_max_lane_count():
 * D two lanes, C and E four, none zero, another two).
 */
#define XE_TC_PIN_NONE			0U
#define XE_TC_PIN_C			3U
#define XE_TC_PIN_D			4U
#define XE_TC_PIN_E			5U

/*
 * The pin assignment of a display whose Type-C ports have no TCSS status
 * for it (XE_DISPLAY_TC_FIA_PIN): it is in the pin configuration of a
 * Type-C connection's FIA, which holds two ports (the first FIA's 0x163000
 * for TC1 and TC2, the second's 0x16e000 for TC3 and TC4), four bits per
 * port.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_tc.c
 * lines 290 to 318 (get_pin_assignment()) and 489 to 503
 * (tc_phy_load_fia_params()), intel_mg_phy_regs.h lines 140 to 149 and
 * intel_display_regs.h lines 3195 to 3200 (PORT_TX_DFLEXPA1).
 */
#define XE_TC_FIA1			0x163000U
#define XE_TC_FIA2			0x16e000U
#define XE_TC_FIA_PIN			0x880U
#define XE_TC_FIA_PIN_BITS		4U
#define XE_TC_FIA_PIN_FIELD		0xfU

/*
 * The waits: the PHY ready (polled each millisecond, up to 500 ms) and
 * the TCSS power state (up to 5 ms).
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_tc.c
 * (tc_phy_wait_for_ready(), xelpdp_tc_phy_wait_for_tcss_power()).
 */
#define XE_TC_READY_US			500000U
#define XE_TC_POWER_US			5000U

static int xe_tc_power(struct xe_tc *tc, int on);
static int xe_tc_wait_ready(struct xe_tc *tc);
static const char *xe_tc_mode_name(unsigned mode);
static unsigned xe_tc_pin(struct xe_tc *tc);

/*
 * Takes the PICA's power well for one more port.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (xe2lpd_pica_power_well_enable()).
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_display_power_map.c lines 1467 to 1582 (xelpdp_power_wells
 * without the PICA's well, xe2lpd_power_wells with it).
 */
int
drv_xe_pica_get(
	struct xe_pica *pica)
{
	uint32_t last;
	int error;

	/* A display without the well: counted, nothing written. */
	if (pica->de != NULL && (drv_xe_de_traits(pica->de) & XE_DISPLAY_NO_PICA) != 0U) {
		pica->users++;
		return 0;
	}

	/* Held already. */
	if (pica->users != 0U) {
		pica->users++;
		return 0;
	}

	/* Asked for and waited for. */
	drv_xe_de_write(pica->de, XE_PICA_CONTROL, XE_PICA_REQUEST);
	error = drv_xe_de_wait(pica->de, XE_PICA_CONTROL, XE_PICA_STATUS, XE_PICA_STATUS, XE_PICA_US, &last);
	if (error != 0) {
		kern_logf("xe: tc: the PICA power well did not come on (0x%08x)\n", (unsigned)last);
		drv_xe_de_write(pica->de, XE_PICA_CONTROL, 0U);
		return ETIMEDOUT;
	}

	/* Succeeded: the first holder. */
	pica->users = 1U;
	return 0;
}

/*
 * Lets one hold of the PICA's power well go.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (xe2lpd_pica_power_well_disable()).
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_display_power_map.c lines 1467 to 1582 (xelpdp_power_wells
 * without the PICA's well, xe2lpd_power_wells with it).
 */
void
drv_xe_pica_put(
	struct xe_pica *pica)
{
	uint32_t last;
	int error;

	/* Others still hold it. */
	if (pica->users == 0U)
		return;
	pica->users--;
	if (pica->users != 0U)
		return;

	/* A display without the well: nothing to turn off. */
	if (pica->de != NULL && (drv_xe_de_traits(pica->de) & XE_DISPLAY_NO_PICA) != 0U)
		return;

	/* The last: off, and waited for. */
	drv_xe_de_write(pica->de, XE_PICA_CONTROL, 0U);
	error = drv_xe_de_wait(pica->de, XE_PICA_CONTROL, XE_PICA_STATUS, 0U, XE_PICA_US, &last);
	if (error != 0)
		kern_logf("xe: tc: the PICA power well did not go off (0x%08x)\n", (unsigned)last);
}

/*
 * Prepares a Type-C port's ownership.
 */
void
drv_xe_tc_init(
	struct xe_tc *tc,
	struct xe_de *de,
	struct xe_pica *pica,
	const struct xe_port *port)
{
	kern_memset(tc, 0, sizeof(*tc));
	tc->de = de;
	tc->pica = pica;
	tc->buffer = drv_xe_cx0_register(drv_xe_de_traits(de), port->ddi, XE_CX0_REGISTER_BUF_CTL1);
	tc->tc = port->tc;
	tc->legacy_port = port->legacy;
	tc->mode = XE_TC_DISCONNECTED;
}

/*
 * Connects the port.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_tc.c
 * (tc_phy_connect(), xelpdp_tc_phy_connect(),
 * xelpdp_tc_phy_enable_tcss_power(), xelpdp_tc_phy_take_ownership(),
 * read_pin_configuration(), get_pin_assignment(),
 * tc_phy_verify_legacy_or_dp_alt_mode()) and intel_ddi.c
 * (mtl_port_buf_ctl_io_selection()).
 */
int
drv_xe_tc_connect(
	struct xe_tc *tc,
	unsigned live,
	unsigned required_lanes)
{
	unsigned mode;
	int error;

	/* Connected already. */
	if (tc->mode != XE_TC_DISCONNECTED)
		return 0;

	/* The mode the pins say; Thunderbolt is not the display's. */
	mode = drv_xe_tc_mode(live, tc->legacy_port);
	if (mode == XE_TC_DISCONNECTED)
		return ENXIO;
	if (mode == XE_TC_TBT) {
		kern_logf("xe: tc: TC%u: a Thunderbolt connection; its DisplayPort tunnel is not driven, the output stays unconnected\n", tc->tc + 1U);
		return ENOTSUP;
	}

	/* The PICA, the TCSS power and the PHY ready. */
	error = drv_xe_pica_get(tc->pica);
	if (error != 0)
		return error;
	error = xe_tc_power(tc, 1);
	if (error != 0) {
		drv_xe_pica_put(tc->pica);
		return error;
	}

	/* The ownership, and the IO not Thunderbolt's. */
	(void)drv_xe_de_rmw(tc->de, tc->buffer, XE_TC_IO_TBT, XE_TC_OWNERSHIP);

	/* The pin assignment and the lanes: a fixed connector has four. */
	tc->pin = xe_tc_pin(tc);
	tc->max_lanes = 4U;
	if (mode == XE_TC_DP_ALT)
		tc->max_lanes = drv_xe_tc_pin_lanes(tc->pin);
	tc->mode = mode;

	/* An alternate mode sink still there, with the lanes the link needs. */
	if (mode == XE_TC_DP_ALT) {
		error = 0;
		if ((live & XE_LIVE_DP_ALT) == 0U)
			error = ENXIO;
		if (error == 0 && tc->max_lanes < required_lanes)
			error = ENOSPC;
		if (error != 0) {
			kern_logf("xe: tc: TC%u: DP alternate mode cannot be used (pin assignment %u, %u lanes, %u needed)\n",
			    tc->tc + 1U,
			    tc->pin,
			    tc->max_lanes,
			    required_lanes);
			drv_xe_tc_disconnect(tc);
			return error;
		}
	}

	/* Succeeded: the display owns the PHY. */
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: tc: TC%u connected in %s, pin assignment %u, %u lanes\n", tc->tc + 1U, xe_tc_mode_name(mode), tc->pin, tc->max_lanes);
	return 0;
}

/*
 * Records a port the firmware owns as connected.
 *
 * The firmware's ownership and TCSS power are taken as the driver's own,
 * with a hold of the PICA's well, and all four lanes are taken as the
 * display's since the port is only being stopped.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_tc.c
 * (xelpdp_tc_phy_is_owned(), tc_phy_readout_hw_state()).
 */
int
drv_xe_tc_adopt(
	struct xe_tc *tc)
{
	uint32_t buffer;

	/* Reads who holds the PHY; nothing is written. */
	buffer = drv_xe_de_read(tc->de, tc->buffer);

	/* A Thunderbolt port's PHY is not the display's to give back. */
	if ((buffer & XE_TC_IO_TBT) != 0U)
		return ENOTSUP;

	/* The display does not own the PHY. */
	if ((buffer & XE_TC_OWNERSHIP) == 0U)
		return ENOENT;

	/* The port holds the PICA's well like a connected one; the firmware's request already stands. */
	tc->pica->users++;
	tc->mode = XE_TC_DP_ALT;
	if (tc->legacy_port)
		tc->mode = XE_TC_LEGACY;
	tc->max_lanes = 4U;

	/* Succeeded: the port is the driver's to disconnect. */
	return 0;
}

/*
 * Gives the ownership back and lets the power go.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_tc.c
 * (xelpdp_tc_phy_disconnect()).
 */
void
drv_xe_tc_disconnect(
	struct xe_tc *tc)
{
	/* Nothing is held. */
	if (tc->mode == XE_TC_DISCONNECTED)
		return;

	/* The ownership, the power, the PICA. */
	(void)drv_xe_de_rmw(tc->de, tc->buffer, XE_TC_OWNERSHIP, 0U);
	(void)xe_tc_power(tc, 0);
	drv_xe_pica_put(tc->pica);
	tc->mode = XE_TC_DISCONNECTED;
	tc->max_lanes = 0U;
}

/*
 * Reports the PHY lanes the display owns.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_cx0_get_owned_lane_mask()).
 */
unsigned
drv_xe_tc_owned_lanes(
	const struct xe_tc *tc)
{
	/* Alternate mode on two lanes: PHY lane 0; lane 1 is USB's. */
	if (tc->mode == XE_TC_DP_ALT && tc->max_lanes <= 2U)
		return XE_CX0_LANE0;

	/* Succeeded: both lanes. */
	return XE_CX0_BOTH_LANES;
}

/*
 * Reports the mode a live status asks for, the highest first.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_tc.c
 * (hpd_mask_to_tc_mode(): legacy, then DP alternate mode, then
 * Thunderbolt; xelpdp_tc_phy_hpd_live_status(): legacy only on a legacy
 * port).
 */
unsigned
drv_xe_tc_mode(
	unsigned live,
	unsigned legacy_port)
{
	/* A fixed connector of a legacy port. */
	if ((live & XE_LIVE_FIXED) != 0U && legacy_port)
		return XE_TC_LEGACY;

	/* An alternate mode sink, then Thunderbolt. */
	if ((live & XE_LIVE_DP_ALT) != 0U)
		return XE_TC_DP_ALT;
	if ((live & XE_LIVE_TBT) != 0U)
		return XE_TC_TBT;

	/* Nothing. */
	return XE_TC_DISCONNECTED;
}

/* Reports the DisplayPort lanes of a pin assignment. */
unsigned
drv_xe_tc_pin_lanes(
	unsigned pin)
{
	/* Each assignment the display sees. */
	switch (pin) {
	case XE_TC_PIN_NONE:
		return 0U;
	case XE_TC_PIN_C:
	case XE_TC_PIN_E:
		return 4U;
	default:
		break;
	}

	/* D, and those the display should not see, are two. */
	return 2U;
}

/*
 * Reads a port's pin assignment: from the TCSS's DDI status, or on a
 * display with XE_DISPLAY_TC_FIA_PIN from its FIA's pin configuration.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_tc.c
 * lines 290 to 318 (get_pin_assignment()) and 489 to 503
 * (tc_phy_load_fia_params()).
 */
static unsigned
xe_tc_pin(
	struct xe_tc *tc)
{
	uint32_t status;
	uint32_t base;
	unsigned fia;
	unsigned index;

	/* The TCSS's DDI status. */
	if ((drv_xe_de_traits(tc->de) & XE_DISPLAY_TC_FIA_PIN) == 0U) {
		status = drv_xe_de_read(tc->de, XE_TC_STATUS + tc->tc * XE_TC_STATUS_STRIDE);
		return (unsigned)((status & XE_TC_PIN_MASK) >> XE_TC_PIN_SHIFT);
	}

	/* The FIA that holds the port, two ports each. */
	fia = tc->tc / 2U;
	index = tc->tc % 2U;
	base = fia == 0U ? XE_TC_FIA1 : XE_TC_FIA2;
	status = drv_xe_de_read(tc->de, base + XE_TC_FIA_PIN);

	/* Succeeded: the port's four bits. */
	return (unsigned)((status >> (index * XE_TC_FIA_PIN_BITS)) & XE_TC_FIA_PIN_FIELD);
}

/*
 * Turns the TCSS power on (with the PHY ready for the display) or off,
 * and waits for its state.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_tc.c
 * (xelpdp_tc_phy_enable_tcss_power(), __xelpdp_tc_phy_enable_tcss_power(),
 * xelpdp_tc_phy_wait_for_tcss_power()).
 */
static int
xe_tc_power(
	struct xe_tc *tc,
	int on)
{
	uint32_t last;
	int error;

	/* The request. */
	if (on) {
		(void)drv_xe_de_rmw(tc->de, tc->buffer, 0U, XE_TC_POWER_REQUEST);
	} else {
		(void)drv_xe_de_rmw(tc->de, tc->buffer, XE_TC_POWER_REQUEST, 0U);
	}

	/* On: the PHY ready for the display first. */
	error = 0;
	if (on)
		error = xe_tc_wait_ready(tc);

	/* The power's state. */
	if (error == 0) {
		error = drv_xe_de_wait(tc->de, tc->buffer, XE_TC_POWER_STATE, on ? XE_TC_POWER_STATE : 0U, XE_TC_POWER_US, &last);
		if (error != 0)
			kern_logf("xe: tc: TC%u: the TCSS power did not go %s (0x%08x)\n", tc->tc + 1U, on ? "on" : "off", (unsigned)last);
	}
	if (error == 0)
		return 0;

	/* A failed power-on is taken back. */
	if (on) {
		(void)drv_xe_de_rmw(tc->de, tc->buffer, XE_TC_POWER_REQUEST, 0U);
		(void)drv_xe_de_wait(tc->de, tc->buffer, XE_TC_POWER_STATE, 0U, XE_TC_POWER_US, &last);
	}

	/* The power did not come or go. */
	return ETIMEDOUT;
}

/*
 * Waits until the TCSS says the PHY is ready for the display (all ones
 * is the TCSS's cold state, not ready).
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/i915/display/intel_tc.c
 * (tc_phy_wait_for_ready(), adlp_tc_phy_is_ready()).
 */
static int
xe_tc_wait_ready(
	struct xe_tc *tc)
{
	uint32_t status;
	uint32_t last;
	int error;

	/* Ready, and not cold. */
	error = drv_xe_de_wait(tc->de, XE_TC_STATUS + tc->tc * XE_TC_STATUS_STRIDE, XE_TC_READY, XE_TC_READY, XE_TC_READY_US, &last);
	status = last;
	if (error == 0)
		status = drv_xe_de_read(tc->de, XE_TC_STATUS + tc->tc * XE_TC_STATUS_STRIDE);
	if (error != 0 || status == XE_TC_COLD) {
		kern_logf("xe: tc: TC%u: the PHY is not ready for the display (0x%08x)\n", tc->tc + 1U, (unsigned)status);
		return ETIMEDOUT;
	}

	/* Succeeded: ready. */
	return 0;
}

/* Reports a mode's name for the log. */
static const char *
xe_tc_mode_name(
	unsigned mode)
{
	/* Each mode. */
	switch (mode) {
	case XE_TC_DP_ALT:
		return "DP alternate mode";
	case XE_TC_TBT:
		return "Thunderbolt";
	case XE_TC_LEGACY:
		return "legacy (fixed connector)";
	default:
		break;
	}

	/* None. */
	return "nothing";
}

/*
 * ==== The sleep (tc.h) ====
 */

/*
 * Lets every external Type-C port go for a sleep.  Under the outputs'
 * mutex, so a probe that began before the outputs were held has finished.
 */
void
drv_xe_tc_sleep(
	struct xe_device *device)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	unsigned index;

	/* Without outputs there is no port to let go. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	drv_xe_outputs_lock(device);

	for (index = 0U; index < outputs->ports.count; index++) {
		output = &outputs->output[index];
		if (!output->has_tc)
			continue;

		/* A port still connected is given back; one that is not has nothing to give. */
		drv_xe_tc_disconnect(&output->tc);
	}

	drv_xe_outputs_unlock(device);
}

/*
 * Reads every external Type-C port's mode again after a sleep.  A sleep
 * cools the Type-C subsystem and the PICA, and the sleep gave every port
 * back, so every port is as the hardware is: not connected.  Nothing is
 * written and nothing is connected (an output's lighting connects its
 * port); a port that is connected without a lit output on it, which the
 * sleep missed, is forgotten in software only.
 */
void
drv_xe_tc_wake(
	struct xe_device *device)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	unsigned index;

	/* Without outputs there is no port to read. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	drv_xe_outputs_lock(device);

	for (index = 0U; index < outputs->ports.count; index++) {
		output = &outputs->output[index];
		if (!output->has_tc)
			continue;
		if (output->tc.mode == XE_TC_DISCONNECTED || outputs->lit == output)
			continue;

		/* The hardware lost what the port held: the ownership, the TCSS power and the PICA's hold. */
		if (output->tc.pica->users != 0U)
			output->tc.pica->users--;
		output->tc.mode = XE_TC_DISCONNECTED;
		output->tc.max_lanes = 0U;
	}

	drv_xe_outputs_unlock(device);
}
