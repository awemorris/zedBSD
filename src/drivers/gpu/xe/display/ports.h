/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display's external ports and their hotplug detection (ports.c).
 *
 * A display 20 has two ports on C10 PHYs (A and B) and four Type-C ports
 * on C20 PHYs (TC1 to TC4).  Which of them are wired to a connector, and
 * to what kind, only the firmware's VBT says: its child devices name each
 * port with the signals it carries (DisplayPort, HDMI or both), its AUX
 * channel, its DDC pin, and for a Type-C port whether the connector is a
 * USB Type-C one (DisplayPort alternate mode, Thunderbolt) or a fixed
 * HDMI or DisplayPort connector the board wires to the port.
 *
 * The built-in panel's port (eDP) is not listed: the native display
 * keeps it.  A port's connection is read from the hotplug live status:
 * the PICA's for the Type-C modes, the south display's for a fixed
 * connector.  Nothing here lights a port.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_PORTS_H
#define DRIVERS_GPU_XE_DISPLAY_PORTS_H

#include <stddef.h>
#include <stdint.h>

struct xe_de;
struct xe_device;

/* The most external ports a display 20 has: A, B and TC1 to TC4. */
#define XE_PORTS_MAX			6U

/*
 * The DDI index of a port, which places its registers: A and B, and the
 * Type-C ports after a gap (TC1 is the fourth DDI).
 */
#define XE_PORT_A			0U
#define XE_PORT_B			1U
#define XE_PORT_TC1			3U
#define XE_PORT_TC4			6U

/* No DDI, no Type-C port, no AUX channel, no DDC pin. */
#define XE_PORT_NONE			0xffU
#define XE_PORT_NO_TC			0xffU
#define XE_PORT_NO_AUX			0xffU
#define XE_PORT_NO_DDC			0U

/*
 * The AUX channel of a port, as display 20 places the channels' registers:
 * the four Type-C channels first, then A and B.
 */
#define XE_AUX_USBC1			0U
#define XE_AUX_A			4U
#define XE_AUX_B			5U

/* The signals a port's connector carries (a mask). */
#define XE_SIGNAL_DP			1U
#define XE_SIGNAL_HDMI			2U
#define XE_SIGNAL_DVI			4U

/*
 * What the live status says is connected to a port (a mask): a sink in
 * DisplayPort alternate mode, a Thunderbolt connection, or a sink on a
 * fixed connector (a C10 port, or a Type-C port the board wires to a fixed
 * connector).
 */
#define XE_LIVE_DP_ALT			1U
#define XE_LIVE_TBT			2U
#define XE_LIVE_FIXED			4U

/*
 * One external port as the VBT describes it.
 *
 * Filled once by drv_xe_ports_parse() and never changed.
 */
struct xe_port {
	/* The DDI index (XE_PORT_A ...), and the Type-C port 0 to 3 or XE_PORT_NO_TC. */
	unsigned ddi;
	unsigned tc;

	/* The signals the connector carries (XE_SIGNAL_*). */
	unsigned signals;

	/* The AUX channel (XE_AUX_*, or XE_PORT_NO_AUX) and the GMBUS pin of the DDC (or XE_PORT_NO_DDC). */
	unsigned aux;
	unsigned ddc_pin;

	/*
	 * On a Type-C port: a USB Type-C connector (alternate modes), which
	 * may also carry Thunderbolt; neither is a fixed connector the board
	 * wires to the port (legacy).
	 */
	unsigned usb_type_c;
	unsigned tbt;
	unsigned legacy;

	/* The lanes are wired in reverse order. */
	unsigned lane_reversal;

	/* The VBT's limits, 0 where it gives none: DP lanes, the DP link rate in kHz, the HDMI TMDS clock in kHz. */
	unsigned max_lanes;
	uint32_t max_link_khz;
	uint32_t max_tmds_khz;
};

/* The external ports of one display, in the VBT's order. */
struct xe_ports {
	unsigned count;
	struct xe_port port[XE_PORTS_MAX];
};

/*
 * A port's connection with the transient reads filtered out: a live
 * status becomes the port's state only when two polls in a row read it.
 */
struct xe_ports_debounce {
	unsigned state[XE_PORTS_MAX];
	unsigned candidate[XE_PORTS_MAX];
	unsigned seen[XE_PORTS_MAX];
};

/*
 * ==== The device (the outputs call these) ====
 */

/*
 * Reads the external ports from the firmware's VBT and logs them.
 * Returns 0 (possibly with no port), or ENOENT without a VBT.
 */
int
drv_xe_ports_read(
	struct xe_device *device,
	struct xe_ports *ports);

/* Enables the hotplug detection of every listed port (the live status needs it). */
void
drv_xe_ports_detect_enable(
	struct xe_de *de,
	const struct xe_ports *ports);

/* Reads the live status of every listed port into live[] (XE_LIVE_* masks). */
void
drv_xe_ports_live(
	struct xe_de *de,
	const struct xe_ports *ports,
	unsigned *live);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Reads the external ports from a VBT's general definitions: every child
 * device with DisplayPort or TMDS signalling on a port of display 20 that
 * is not the built-in panel.  Returns 0, or EINVAL for a VBT that does
 * not check or lacks the block.
 */
int
drv_xe_ports_parse(
	const uint8_t *vbt,
	size_t size,
	struct xe_ports *ports);

/* Decodes a port's live status from the PICA's and the south display's interrupt status words. */
unsigned
drv_xe_port_live(
	const struct xe_port *port,
	uint32_t pica_status,
	uint32_t south_status);

/*
 * Feeds one poll's live statuses through the filter.  Reports the mask of
 * ports (bit i for port i) whose state changed; the states are in
 * debounce->state.
 */
unsigned
drv_xe_ports_debounce(
	struct xe_ports_debounce *debounce,
	const unsigned *live,
	unsigned count);

#endif /* DRIVERS_GPU_XE_DISPLAY_PORTS_H */
