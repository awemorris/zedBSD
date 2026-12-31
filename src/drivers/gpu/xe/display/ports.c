/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display's external ports and their hotplug detection (see ports.h).
 *
 * The VBT's general definitions block holds the child devices, one per
 * port the board wires, each of the size the block says.  A child names
 * its port by a DVO port number, which on display 13 and later places
 * the Type-C ports after five legacy DDIs (DVO ports F to I are TC1 to
 * TC4); its AUX channel and DDC pin are coded the same way.  A field a
 * child does not reach is zero, and a field newer than the BDB version is
 * not read.
 *
 * Hotplug is read, not waited for: the display has no interrupt handler,
 * so the outputs poll the live status.  The Type-C ports report a sink in
 * DisplayPort alternate mode and a Thunderbolt connection in the PICA's
 * interrupt status; a fixed connector (ports A and B, or a Type-C port
 * wired to one) reports in the south display's.  Each needs its detection
 * enabled in its hotplug control before the status follows the pin.
 */

#include "ports.h"
#include "power-well.h"
#include "vbt.h"
#include "../platform.h"
#include "../xe.h"
#include <kern/kcrt.h>

#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>

/*
 * The general definitions block: its id, the five bytes before the child
 * devices (the CRT DDC pin, the DPMS bits, the boot display and the
 * child's size), the size of a legacy child, and the bytes of a child the
 * driver reads.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h (BDB_GENERAL_DEFINITIONS,
 * struct bdb_general_definitions, LEGACY_CHILD_DEVICE_CONFIG_SIZE,
 * struct child_device_config).
 */
#define XE_BDB_GENERAL_DEFINITIONS	2U
#define XE_BDB_CHILD_SIZE_AT		4U
#define XE_BDB_CHILDREN_AT		5U
#define XE_CHILD_LEGACY_BYTES		33U
#define XE_CHILD_BYTES			44U

/*
 * A child device's fields: the device type (16 bits), the HDMI data rate
 * limit (bits 7:5 of byte 7, BDB 204), the DVO port, the DDC pin, the
 * lane reversal (bit 1 of byte 23) and the DP lane limit (bits 7:6 of
 * byte 23, BDB 244), the AUX channel, the USB Type-C and Thunderbolt
 * flags (bits 0 and 1 of byte 33, BDB 195 and 209) and the DP link rate
 * limit (bits 2:0 of byte 38, BDB 216).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h (struct
 * child_device_config: device_type, hdmi_max_data_rate, dvo_port,
 * ddc_pin, lane_reversal, dp_max_lane_count, aux_channel, dp_usb_type_c,
 * tbt, dp_max_link_rate).
 */
#define XE_CHILD_TYPE			2U
#define XE_CHILD_HDMI_RATE		7U
#define XE_CHILD_HDMI_RATE_SHIFT	5U
#define XE_CHILD_DVO_PORT		16U
#define XE_CHILD_DDC_PIN		19U
#define XE_CHILD_FLAGS			23U
#define XE_CHILD_LANE_REVERSAL		0x02U
#define XE_CHILD_LANES_SHIFT		6U
#define XE_CHILD_AUX			25U
#define XE_CHILD_TYPE_C_FLAGS		33U
#define XE_CHILD_USB_TYPE_C		0x01U
#define XE_CHILD_TBT			0x02U
#define XE_CHILD_LINK_RATE		38U
#define XE_CHILD_LINK_RATE_MASK		0x07U
#define XE_BDB_HDMI_RATE		204U
#define XE_BDB_TYPE_C			195U
#define XE_BDB_TBT			209U
#define XE_BDB_LINK_RATE		216U
#define XE_BDB_LINK_RATE_230		230U
#define XE_BDB_LANES			244U

/*
 * The device type's bits: a connector inside the case, an output that is
 * not HDMI, TMDS (DVI) signalling and DisplayPort.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h
 * (DEVICE_TYPE_INTERNAL_CONNECTOR, DEVICE_TYPE_NOT_HDMI_OUTPUT,
 * DEVICE_TYPE_TMDS_DVI_SIGNALING, DEVICE_TYPE_DISPLAYPORT_OUTPUT) and
 * intel_bios.c (intel_bios_encoder_supports_dvi(),
 * intel_bios_encoder_supports_hdmi(), intel_bios_encoder_supports_dp(),
 * intel_bios_encoder_supports_edp()).
 */
#define XE_TYPE_INTERNAL		0x1000U
#define XE_TYPE_NOT_HDMI		0x0800U
#define XE_TYPE_TMDS			0x0010U
#define XE_TYPE_DP			0x0004U

/*
 * The DVO port numbers of the ports of display 13 and later: A and B, and
 * F to I for TC1 to TC4, each as an HDMI number or a DP number.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h (DVO_PORT_HDMIA,
 * DVO_PORT_HDMIB, DVO_PORT_DPA, DVO_PORT_DPB, DVO_PORT_DPF, DVO_PORT_HDMIF,
 * DVO_PORT_DPG, DVO_PORT_HDMIG, DVO_PORT_DPH, DVO_PORT_HDMIH,
 * DVO_PORT_DPI, DVO_PORT_HDMII) and intel_bios.c (dvo_port_to_port(),
 * xelpd_port_mapping).
 */
#define XE_DVO_HDMI_A			0U
#define XE_DVO_HDMI_B			1U
#define XE_DVO_DP_B			7U
#define XE_DVO_DP_A			10U
#define XE_DVO_DP_F			13U
#define XE_DVO_HDMI_F			14U
#define XE_DVO_DP_G			15U
#define XE_DVO_HDMI_G			16U
#define XE_DVO_DP_H			17U
#define XE_DVO_HDMI_H			18U
#define XE_DVO_DP_I			19U
#define XE_DVO_HDMI_I			20U

/*
 * The VBT's AUX channel codes of display 13 and later: A, B, and F to I
 * for the Type-C channels.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h (DP_AUX_A, DP_AUX_B,
 * DP_AUX_F, DP_AUX_G, DP_AUX_H, DP_AUX_I) and intel_bios.c
 * (adlp_aux_ch_map).
 */
#define XE_VBT_AUX_A			0x40U
#define XE_VBT_AUX_B			0x10U
#define XE_VBT_AUX_F			0x60U
#define XE_VBT_AUX_I			0x90U

/*
 * The VBT's DDC pin codes from the Meteor Lake south display on, and the
 * GMBUS pins they stand for: 1 and 2 are pins 1 and 2 (DDI A and B), 3 to
 * 6 are pins 9 to 12 (TC1 to TC4).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h (ICL_DDC_BUS_DDI_A,
 * ICL_DDC_BUS_DDI_B, ADLP_DDC_BUS_PORT_TC1 to ADLP_DDC_BUS_PORT_TC4),
 * intel_gmbus.h (GMBUS_PIN_1_BXT, GMBUS_PIN_2_BXT, GMBUS_PIN_9_TC1_ICP to
 * GMBUS_PIN_12_TC4_ICP) and intel_bios.c (adlp_ddc_pin_map,
 * map_ddc_pin()).
 */
#define XE_VBT_DDC_A			1U
#define XE_VBT_DDC_B			2U
#define XE_VBT_DDC_TC1			3U
#define XE_VBT_DDC_TC4			6U
#define XE_GMBUS_PIN_TC1		9U

/*
 * The VBT's link rate limits: before BDB 230, 0 to 3 are HBR3, HBR2, HBR
 * and RBR; from BDB 230, 0 is no limit and 1 to 4 are RBR, HBR, HBR2 and
 * HBR3 (5 to 7, the UHBR rates, are above what the driver drives, so
 * HBR3).  The HDMI rate codes 1 to 5 limit TMDS to 297, 165, 594, 340
 * and 300 MHz.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_bios.c
 * (parse_bdb_216_dp_max_link_rate(), parse_bdb_230_dp_max_link_rate(),
 * intel_bios_hdmi_max_tmds_clock()).
 */
#define XE_RATE_RBR_KHZ			162000U
#define XE_RATE_HBR_KHZ			270000U
#define XE_RATE_HBR2_KHZ		540000U
#define XE_RATE_HBR3_KHZ		810000U

/*
 * The hotplug of the Type-C ports in the PICA: the interrupt status (DP
 * alternate mode at bit 16 plus the Type-C port, Thunderbolt at bit 0
 * plus it) and each port's hotplug control, 0x200 apart, with the
 * Thunderbolt and DP alternate mode detection enables.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (PICAINTERRUPT_ISR,
 * XELPDP_DP_ALT_HOTPLUG(), XELPDP_TBT_HOTPLUG(), XELPDP_PORT_HOTPLUG_CTL(),
 * XELPDP_TBT_HOTPLUG_ENABLE, XELPDP_DP_ALT_HOTPLUG_ENABLE) and
 * intel_hotplug_irq.c (_xelpdp_pica_hpd_detection_setup()).
 */
#define XE_PICA_STATUS			0x16fe50U
#define XE_PICA_DP_ALT_SHIFT		16U
#define XE_PICA_TBT_SHIFT		0U
#define XE_PICA_HOTPLUG			0x16f270U
#define XE_PICA_HOTPLUG_STRIDE		0x200U
#define XE_PICA_HOTPLUG_TBT		0x00000040U
#define XE_PICA_HOTPLUG_DP_ALT		0x00000004U

/*
 * The hotplug of the fixed connectors in the south display: the interrupt
 * status (a DDI at bit 16 plus its port, a Type-C port's fixed connector
 * at bit 24 plus the Type-C port) and the DDI and Type-C hotplug controls
 * with a detection enable per port, four bits apart.
 *
 * Values referenced: Linux 6.8.12
 * drivers/gpu/drm/i915/i915_reg.h (SDEISR) and Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h
 * (SDE_DDI_HOTPLUG_ICP(), SDE_TC_HOTPLUG_ICP(), SHOTPLUG_CTL_DDI,
 * SHOTPLUG_CTL_DDI_HPD_ENABLE(), SHOTPLUG_CTL_TC, ICP_TC_HPD_ENABLE()) and
 * intel_hotplug_irq.c (hpd_mtp, mtp_ddi_hpd_detection_setup(),
 * mtp_tc_hpd_detection_setup()).
 */
#define XE_SOUTH_STATUS			0xc4000U
#define XE_SOUTH_DDI_SHIFT		16U
#define XE_SOUTH_TC_SHIFT		24U
#define XE_SOUTH_HOTPLUG_DDI		0xc4030U
#define XE_SOUTH_HOTPLUG_TC		0xc4034U
#define XE_SOUTH_HOTPLUG_ENABLE		0x8U
#define XE_SOUTH_HOTPLUG_SHIFT		4U

/*
 * The south display's hotplug filter (the longest pulse it ignores, 250
 * microseconds) and the inversion of the pins' sense in its first
 * chicken register (the DDI ports' bits 15 to 17 and the Type-C ports'
 * bits 23 to 28), which a display with XE_DISPLAY_HPD_FILTER needs before
 * its live status follows the pin.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_display_regs.h lines 1986 to 1988 (SHPD_FILTER_CNT) and 3108 to
 * 3120 (SOUTH_CHICKEN1, the invert bits) and intel_hotplug_irq.c lines
 * 1034 to 1073 (mtp_hpd_invert(), mtp_hpd_irq_setup()).
 */
#define XE_SOUTH_FILTER			0xc4038U
#define XE_SOUTH_FILTER_250		0x000000f8U
#define XE_SOUTH_CHICKEN1		0xc2000U
#define XE_SOUTH_INVERT			0x1f838000U

/* How many polls in a row must read a live status before it is the port's state. */
#define XE_PORTS_DEBOUNCE_READS		2U

static int xe_ports_child(const uint8_t *child, uint32_t version, struct xe_port *port);
static unsigned xe_ports_ddi(unsigned dvo_port);
static unsigned xe_ports_aux(unsigned code);
static unsigned xe_ports_ddc(unsigned code);
static uint32_t xe_ports_link_khz(unsigned code, uint32_t version);
static uint32_t xe_ports_tmds_khz(unsigned code);
static const char *xe_ports_name(unsigned ddi);

/*
 * Reads the external ports from the firmware's VBT.
 */
int
drv_xe_ports_read(
	struct xe_device *device,
	struct xe_ports *ports)
{
	const struct xe_port *port;
	uint8_t *vbt;
	uint32_t size;
	unsigned index;
	int error;

	kern_memset(ports, 0, sizeof(*ports));

	/* The firmware's VBT, copied. */
	error = drv_xe_vbt_read(device, &vbt, &size);
	if (error != 0) {
		kern_logf("xe: ports: no VBT; no external outputs\n");
		return ENOENT;
	}

	/* Its child devices. */
	error = drv_xe_ports_parse(vbt, size, ports);
	kern_free(vbt);
	if (error != 0) {
		kern_logf("xe: ports: the VBT does not check or lacks its child devices; no external outputs\n");
		return ENOENT;
	}

	/* Says what each port is wired to. */
	for (index = 0U; index < ports->count; index++) {
		port = &ports->port[index];
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: ports: %s: %s%s%s, AUX %u, DDC pin %u%s%s%s%s, lanes %u, link %u kHz, TMDS %u kHz\n",
				xe_ports_name(port->ddi),
				(port->signals & XE_SIGNAL_DP) != 0U ? "DP " : "",
				(port->signals & XE_SIGNAL_HDMI) != 0U ? "HDMI " : "",
				(port->signals & XE_SIGNAL_DVI) != 0U ? "DVI" : "",
				port->aux,
				port->ddc_pin,
				port->usb_type_c ? ", USB Type-C" : "",
				port->tbt ? ", Thunderbolt" : "",
				port->legacy ? ", fixed connector" : "",
				port->lane_reversal ? ", lanes reversed" : "",
				port->max_lanes,
				(unsigned)port->max_link_khz,
				(unsigned)port->max_tmds_khz);
	}

	/* Succeeded: the ports the VBT names, possibly none. */
	return 0;
}

/*
 * Enables the hotplug detection of every listed port: the PICA's DP
 * alternate mode and Thunderbolt detection of a Type-C port, and the
 * south display's detection of a fixed connector.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_hotplug_irq.c
 * (xelpdp_hpd_irq_setup(), xelpdp_pica_hpd_detection_setup(),
 * xe2lpd_sde_hpd_irq_setup()).
 */
void
drv_xe_ports_detect_enable(
	struct xe_de *de,
	const struct xe_ports *ports)
{
	const struct xe_port *port;
	uint32_t enable;
	unsigned index;

	/* The south display's 250 us hotplug filter and the inverted sense of every port (display 14). */
	if ((drv_xe_de_traits(de) & XE_DISPLAY_HPD_FILTER) != 0U) {
		drv_xe_de_write(de, XE_SOUTH_FILTER, XE_SOUTH_FILTER_250);
		(void)drv_xe_de_rmw(de, XE_SOUTH_CHICKEN1, 0U, XE_SOUTH_INVERT);
	}

	/* Each port's detection, where its live status is reported. */
	for (index = 0U; index < ports->count; index++) {
		port = &ports->port[index];
		if (port->tc == XE_PORT_NO_TC) {
			/* A DDI's fixed connector in the south display. */
			enable = XE_SOUTH_HOTPLUG_ENABLE << (port->ddi * XE_SOUTH_HOTPLUG_SHIFT);
			(void)drv_xe_de_rmw(de, XE_SOUTH_HOTPLUG_DDI, enable, enable);
			continue;
		}

		/* A Type-C port's alternate modes in the PICA. */
		enable = XE_PICA_HOTPLUG_TBT | XE_PICA_HOTPLUG_DP_ALT;
		(void)drv_xe_de_rmw(de, XE_PICA_HOTPLUG + port->tc * XE_PICA_HOTPLUG_STRIDE, enable, enable);

		/* And its fixed connector, when the board wires one, in the south display. */
		if (port->legacy) {
			enable = XE_SOUTH_HOTPLUG_ENABLE << (port->tc * XE_SOUTH_HOTPLUG_SHIFT);
			(void)drv_xe_de_rmw(de, XE_SOUTH_HOTPLUG_TC, enable, enable);
		}
	}
}

/*
 * Reads the live status of every listed port: both status words once,
 * decoded per port.
 */
void
drv_xe_ports_live(
	struct xe_de *de,
	const struct xe_ports *ports,
	unsigned *live)
{
	uint32_t pica;
	uint32_t south;
	unsigned index;

	/* The two status words, read once for every port. */
	pica = drv_xe_de_read(de, XE_PICA_STATUS);
	south = drv_xe_de_read(de, XE_SOUTH_STATUS);

	/* Each port's share of them. */
	for (index = 0U; index < ports->count; index++)
		live[index] = drv_xe_port_live(&ports->port[index], pica, south);
}

/*
 * Reads the external ports from a VBT's general definitions.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_bios.c (parse_general_definitions(),
 * intel_bios_encoder_port(), map_aux_ch(), map_ddc_pin(),
 * intel_bios_encoder_supports_typec_usb(),
 * intel_bios_encoder_supports_tbt()) and intel_ddi.c
 * (intel_ddi_init(): a Type-C port that is neither USB Type-C nor
 * Thunderbolt is a legacy port).
 */
int
drv_xe_ports_parse(
	const uint8_t *vbt,
	size_t size,
	struct xe_ports *ports)
{
	uint8_t child[XE_CHILD_BYTES];
	const uint8_t *block;
	struct xe_port port;
	uint32_t block_size;
	uint32_t version;
	uint32_t child_size;
	uint32_t children;
	uint32_t copied;
	uint32_t index;
	unsigned listed;
	int duplicate;
	int error;

	kern_memset(ports, 0, sizeof(*ports));

	/* The general definitions and the size of a child. */
	error = drv_xe_vbt_block(vbt, size, XE_BDB_GENERAL_DEFINITIONS, &block, &block_size, &version);
	if (error != 0 || block_size < XE_BDB_CHILDREN_AT)
		return EINVAL;
	child_size = block[XE_BDB_CHILD_SIZE_AT];
	if (child_size < XE_CHILD_LEGACY_BYTES)
		return EINVAL;
	children = (block_size - XE_BDB_CHILDREN_AT) / child_size;

	/* Every child: the bytes it has, the rest zero. */
	copied = child_size;
	if (copied > XE_CHILD_BYTES)
		copied = XE_CHILD_BYTES;
	for (index = 0U; index < children; index++) {
		kern_memset(child, 0, sizeof(child));
		kern_memcpy(child, block + XE_BDB_CHILDREN_AT + index * child_size, copied);

		/* A child that is not an external port of the display. */
		error = xe_ports_child(child, version, &port);
		if (error != 0)
			continue;

		/* A port the VBT names twice keeps its first child, as Linux does. */
		duplicate = 0;
		for (listed = 0U; listed < ports->count; listed++) {
			if (ports->port[listed].ddi == port.ddi)
				duplicate = 1;
		}
		if (duplicate || ports->count == XE_PORTS_MAX)
			continue;
		ports->port[ports->count] = port;
		ports->count++;
	}

	/* Succeeded: the external ports, possibly none. */
	return 0;
}

/*
 * Decodes a port's live status: on a Type-C port the PICA's DP
 * alternate mode and Thunderbolt bits, and the south display's bit for
 * the fixed connector of a legacy port; on a DDI the south display's bit.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_tc.c
 * (xelpdp_tc_phy_hpd_live_status()) and intel_hotplug_irq.c (hpd_xelpdp,
 * hpd_mtp).
 */
unsigned
drv_xe_port_live(
	const struct xe_port *port,
	uint32_t pica_status,
	uint32_t south_status)
{
	unsigned live;

	/* A DDI's fixed connector. */
	live = 0U;
	if (port->tc == XE_PORT_NO_TC) {
		if ((south_status & (1U << (XE_SOUTH_DDI_SHIFT + port->ddi))) != 0U)
			live |= XE_LIVE_FIXED;
		return live;
	}

	/* A Type-C port's alternate modes, and the fixed connector of a legacy port. */
	if ((pica_status & (1U << (XE_PICA_DP_ALT_SHIFT + port->tc))) != 0U)
		live |= XE_LIVE_DP_ALT;
	if ((pica_status & (1U << (XE_PICA_TBT_SHIFT + port->tc))) != 0U)
		live |= XE_LIVE_TBT;
	if (port->legacy && (south_status & (1U << (XE_SOUTH_TC_SHIFT + port->tc))) != 0U)
		live |= XE_LIVE_FIXED;

	/* Succeeded: what the pins say is connected. */
	return live;
}

/*
 * Feeds one poll through the filter: a status that differs from the
 * port's state becomes the candidate, and the state once it is read
 * XE_PORTS_DEBOUNCE_READS polls in a row.
 */
unsigned
drv_xe_ports_debounce(
	struct xe_ports_debounce *debounce,
	const unsigned *live,
	unsigned count)
{
	unsigned changed;
	unsigned index;

	/* Each port's status against its state and its candidate. */
	changed = 0U;
	for (index = 0U; index < count && index < XE_PORTS_MAX; index++) {
		if (live[index] == debounce->state[index]) {
			/* The state holds; a candidate seen since is forgotten. */
			debounce->candidate[index] = live[index];
			debounce->seen[index] = 0U;
			continue;
		}
		if (live[index] != debounce->candidate[index] || debounce->seen[index] == 0U) {
			/* A new candidate, read once. */
			debounce->candidate[index] = live[index];
			debounce->seen[index] = 1U;
			continue;
		}

		/* The candidate read again: the state once it was read enough. */
		debounce->seen[index]++;
		if (debounce->seen[index] >= XE_PORTS_DEBOUNCE_READS) {
			debounce->state[index] = live[index];
			debounce->seen[index] = 0U;
			changed |= 1U << index;
		}
	}

	/* Succeeded: the ports whose state changed. */
	return changed;
}

/*
 * Reads one child device as an external port: DisplayPort or TMDS
 * signalling, not inside the case, on a port of the display.  Returns 0
 * with the port, or ENOENT.
 */
static int
xe_ports_child(
	const uint8_t *child,
	uint32_t version,
	struct xe_port *port)
{
	uint32_t type;
	unsigned flags;

	kern_memset(port, 0, sizeof(*port));

	/* The signals; a child with neither is no port, and the built-in panel is the native display's. */
	type = (uint32_t)child[XE_CHILD_TYPE] | ((uint32_t)child[XE_CHILD_TYPE + 1U] << 8);
	if (type == 0U)
		return ENOENT;
	if ((type & XE_TYPE_DP) != 0U) {
		if ((type & XE_TYPE_INTERNAL) != 0U)
			return ENOENT;
		port->signals |= XE_SIGNAL_DP;
	}
	if ((type & XE_TYPE_TMDS) != 0U) {
		port->signals |= XE_SIGNAL_DVI;
		if ((type & XE_TYPE_NOT_HDMI) == 0U)
			port->signals |= XE_SIGNAL_HDMI;
	}
	if (port->signals == 0U)
		return ENOENT;

	/* The port. */
	port->ddi = xe_ports_ddi(child[XE_CHILD_DVO_PORT]);
	if (port->ddi == XE_PORT_NONE)
		return ENOENT;
	port->tc = XE_PORT_NO_TC;
	if (port->ddi >= XE_PORT_TC1)
		port->tc = port->ddi - XE_PORT_TC1;

	/* Its AUX channel and DDC pin. */
	port->aux = xe_ports_aux(child[XE_CHILD_AUX]);
	port->ddc_pin = xe_ports_ddc(child[XE_CHILD_DDC_PIN]);

	/* The lanes, and the VBT's limits where its version has them. */
	flags = child[XE_CHILD_FLAGS];
	if ((flags & XE_CHILD_LANE_REVERSAL) != 0U)
		port->lane_reversal = 1U;
	if (version >= XE_BDB_LANES)
		port->max_lanes = (flags >> XE_CHILD_LANES_SHIFT) + 1U;
	if (version >= XE_BDB_LINK_RATE)
		port->max_link_khz = xe_ports_link_khz(child[XE_CHILD_LINK_RATE] & XE_CHILD_LINK_RATE_MASK, version);
	if (version >= XE_BDB_HDMI_RATE)
		port->max_tmds_khz = xe_ports_tmds_khz(child[XE_CHILD_HDMI_RATE] >> XE_CHILD_HDMI_RATE_SHIFT);

	/* A Type-C port's connector: USB Type-C, Thunderbolt, or else a fixed one. */
	if (port->tc != XE_PORT_NO_TC) {
		if (version >= XE_BDB_TYPE_C && (child[XE_CHILD_TYPE_C_FLAGS] & XE_CHILD_USB_TYPE_C) != 0U)
			port->usb_type_c = 1U;
		if (version >= XE_BDB_TBT && (child[XE_CHILD_TYPE_C_FLAGS] & XE_CHILD_TBT) != 0U)
			port->tbt = 1U;
		if (!port->usb_type_c && !port->tbt)
			port->legacy = 1U;
	}

	/* Succeeded: an external port. */
	return 0;
}

/* Reports the DDI of a DVO port number of display 13 and later, or XE_PORT_NONE. */
static unsigned
xe_ports_ddi(
	unsigned dvo_port)
{
	/* Each DDI by its HDMI and DP numbers. */
	switch (dvo_port) {
	case XE_DVO_HDMI_A:
	case XE_DVO_DP_A:
		return XE_PORT_A;
	case XE_DVO_HDMI_B:
	case XE_DVO_DP_B:
		return XE_PORT_B;
	case XE_DVO_HDMI_F:
	case XE_DVO_DP_F:
		return XE_PORT_TC1;
	case XE_DVO_HDMI_G:
	case XE_DVO_DP_G:
		return XE_PORT_TC1 + 1U;
	case XE_DVO_HDMI_H:
	case XE_DVO_DP_H:
		return XE_PORT_TC1 + 2U;
	case XE_DVO_HDMI_I:
	case XE_DVO_DP_I:
		return XE_PORT_TC4;
	default:
		break;
	}

	/* A port the display does not have (C, D, E, the analog and MIPI ones). */
	return XE_PORT_NONE;
}

/* Reports the AUX channel of a VBT AUX code, or XE_PORT_NO_AUX. */
static unsigned
xe_ports_aux(
	unsigned code)
{
	/* A and B. */
	if (code == XE_VBT_AUX_A)
		return XE_AUX_A;
	if (code == XE_VBT_AUX_B)
		return XE_AUX_B;

	/* F to I: the Type-C channels, 0x10 apart. */
	if (code >= XE_VBT_AUX_F && code <= XE_VBT_AUX_I && (code & 0x0fU) == 0U)
		return XE_AUX_USBC1 + ((code - XE_VBT_AUX_F) >> 4);

	/* A channel the display does not have. */
	return XE_PORT_NO_AUX;
}

/* Reports the GMBUS pin of a VBT DDC code, or XE_PORT_NO_DDC. */
static unsigned
xe_ports_ddc(
	unsigned code)
{
	/* DDI A and B on pins 1 and 2. */
	if (code == XE_VBT_DDC_A || code == XE_VBT_DDC_B)
		return code;

	/* The Type-C ports on pins 9 to 12. */
	if (code >= XE_VBT_DDC_TC1 && code <= XE_VBT_DDC_TC4)
		return XE_GMBUS_PIN_TC1 + (code - XE_VBT_DDC_TC1);

	/* None, or a pin the south display does not have. */
	return XE_PORT_NO_DDC;
}

/* Reports the link rate limit in kHz of a VBT code, 0 for none. */
static uint32_t
xe_ports_link_khz(
	unsigned code,
	uint32_t version)
{
	/* Before BDB 230: HBR3 down to RBR. */
	if (version < XE_BDB_LINK_RATE_230) {
		switch (code) {
		case 1U:
			return XE_RATE_HBR2_KHZ;
		case 2U:
			return XE_RATE_HBR_KHZ;
		case 3U:
			return XE_RATE_RBR_KHZ;
		default:
			break;
		}
		return XE_RATE_HBR3_KHZ;
	}

	/* From BDB 230: no limit, then RBR up; the UHBR rates allow all the driver drives. */
	switch (code) {
	case 0U:
		return 0U;
	case 1U:
		return XE_RATE_RBR_KHZ;
	case 2U:
		return XE_RATE_HBR_KHZ;
	case 3U:
		return XE_RATE_HBR2_KHZ;
	default:
		break;
	}
	return XE_RATE_HBR3_KHZ;
}

/* Reports the TMDS clock limit in kHz of a VBT HDMI rate code, 0 for none. */
static uint32_t
xe_ports_tmds_khz(
	unsigned code)
{
	/* Each code's limit; 0 and the unknown ones are the platform's own. */
	switch (code) {
	case 1U:
		return 297000U;
	case 2U:
		return 165000U;
	case 3U:
		return 594000U;
	case 4U:
		return 340000U;
	case 5U:
		return 300000U;
	default:
		break;
	}

	/* No limit from the VBT. */
	return 0U;
}

/* Reports a port's name for the log. */
static const char *
xe_ports_name(
	unsigned ddi)
{
	static const char *const names[] = { "port A", "port B", "port C", "TC1", "TC2", "TC3", "TC4" };

	/* A DDI past the table. */
	if (ddi >= sizeof(names) / sizeof(names[0]))
		return "port ?";

	/* Succeeded: the name. */
	return names[ddi];
}
