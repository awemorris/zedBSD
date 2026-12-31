/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Type-C ports' PHY ownership (tc.c).
 *
 * A Type-C port's PHY is shared by the display, USB and Thunderbolt; the
 * Type-C subsystem (TCSS) and its firmware decide who drives which of its
 * lanes.  Before the display may use the port, even for AUX, it asks the
 * TCSS to power the PHY, waits until the firmware says the PHY is ready
 * for the display, takes the PHY's ownership, and reads from the pin
 * assignment how many lanes are its own.  When it is done it gives the
 * ownership back and lets the power go.
 *
 * A sink in DisplayPort alternate mode and a fixed connector the board
 * wires to the port (legacy) are taken this way.  A Thunderbolt
 * connection carries DisplayPort through the Thunderbolt controller,
 * which the driver does not drive: such a port stays unconnected.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_TC_H
#define DRIVERS_GPU_XE_DISPLAY_TC_H

#include <stdint.h>

struct xe_de;
struct xe_device;
struct xe_port;

/* What drives a Type-C port. */
#define XE_TC_DISCONNECTED		0U
#define XE_TC_DP_ALT			1U
#define XE_TC_TBT			2U
#define XE_TC_LEGACY			3U

/*
 * The PICA's power well, which the Type-C ports' AUX channels and lanes
 * need, shared by every port of the display: the number of ports that
 * hold it.  Kept by the outputs, used under their lock.  On a display
 * without the PICA's own power well (XE_DISPLAY_NO_PICA) the users are
 * counted and nothing is written.
 */
struct xe_pica {
	struct xe_de *de;
	unsigned users;
};

/*
 * One Type-C port's ownership: its buffer control and Type-C index,
 * whether the board wires a fixed connector to it, the mode it was
 * connected in, the pin assignment and the lanes the display owns.
 * Kept by the port's output.
 */
struct xe_tc {
	struct xe_de *de;
	struct xe_pica *pica;
	uint32_t buffer;
	unsigned tc;
	unsigned legacy_port;
	unsigned mode;
	unsigned pin;
	unsigned max_lanes;
};

/*
 * ==== The ports ====
 */

/* Takes the PICA's power well for one more port.  Returns 0, or ETIMEDOUT when it does not come on. */
int
drv_xe_pica_get(
	struct xe_pica *pica);

/* Lets one port's hold of the PICA's power well go; the last turns it off. */
void
drv_xe_pica_put(
	struct xe_pica *pica);

/* Prepares a Type-C port's ownership; nothing is written. */
void
drv_xe_tc_init(
	struct xe_tc *tc,
	struct xe_de *de,
	struct xe_pica *pica,
	const struct xe_port *port);

/*
 * Connects the port in the mode its live status (ports.h) says: the
 * PICA's well, the TCSS power, the PHY ready, the ownership taken, the
 * pin assignment read, the live status checked again and the lanes
 * enough.  Returns 0 with the port owned, ENXIO with nothing connected,
 * ENOTSUP for Thunderbolt, ENOSPC for too few lanes, or ETIMEDOUT.
 */
int
drv_xe_tc_connect(
	struct xe_tc *tc,
	unsigned live,
	unsigned required_lanes);

/*
 * Records a port the firmware owns as connected, so that
 * drv_xe_tc_disconnect() gives it back.  Nothing is written.  Returns 0,
 * ENOENT when the display does not own the PHY, or ENOTSUP when the port
 * carries Thunderbolt.
 */
int
drv_xe_tc_adopt(
	struct xe_tc *tc);

/* Gives the ownership back and lets the power go; nothing when the port is not connected. */
void
drv_xe_tc_disconnect(
	struct xe_tc *tc);

/* Reports the PHY lanes the display owns (cx0.h): lane 0 alone in DisplayPort alternate mode on two lanes. */
unsigned
drv_xe_tc_owned_lanes(
	const struct xe_tc *tc);

/*
 * ==== The sleep (the external outputs are dark) ====
 */

/*
 * Lets every external Type-C port go for a sleep: a port still connected
 * is disconnected (drv_xe_tc_disconnect(): the ownership given back, the
 * TCSS power and the PICA's well let go).  Precondition: no external
 * output is lit.  Without outputs nothing is done.  May sleep.
 */
void
drv_xe_tc_sleep(
	struct xe_device *device);

/*
 * Reads every external Type-C port's mode again after a sleep from its
 * live status (ports.h), without connecting it: a port is connected when
 * an output on it is lit.  Without outputs nothing is done.  May sleep.
 */
void
drv_xe_tc_wake(
	struct xe_device *device);

/*
 * ==== The arithmetic (host-tested) ====
 */

/* Reports the mode a live status (XE_LIVE_*) asks for: a fixed connector of a legacy port, then DP alternate mode, then Thunderbolt. */
unsigned
drv_xe_tc_mode(
	unsigned live,
	unsigned legacy_port);

/* Reports the DisplayPort lanes of a pin assignment (0 for none). */
unsigned
drv_xe_tc_pin_lanes(
	unsigned pin);

#endif /* DRIVERS_GPU_XE_DISPLAY_TC_H */
