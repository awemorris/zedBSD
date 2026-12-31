/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pipes the firmware left lit (see firmware-pipes.h).
 */

#include "firmware-pipes.h"
#include "cx0.h"
#include "de-regs.h"
#include "dp-aux.h"
#include "hdmi.h"
#include "pipe.h"
#include "ports.h"
#include "power-well.h"
#include "tc.h"
#include "../memory.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>

#include <stdint.h>

/*
 * The DDI function word's port: bits 30:27 hold the DDI plus one.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h
 * (TRANS_DDI_FUNC_ENABLE, TGL_TRANS_DDI_SELECT_PORT()).
 */
#define XE_FIRMWARE_PORT_SHIFT		27U
#define XE_FIRMWARE_PORT_MASK		0x0fU

/* What a register of a pipe or transcoder without power reads. */
#define XE_FIRMWARE_UNPOWERED		0xffffffffU

static int xe_firmware_pipe_stops(const struct xe_firmware_pipe *pipes, unsigned pipe, unsigned panel);
static int xe_firmware_port_stopped_before(const struct xe_firmware_pipe *pipes, unsigned pipe, unsigned panel);
static void xe_firmware_port_stop(struct xe_de *de, unsigned ddi, const struct xe_ports *ports, struct xe_pica *pica, unsigned *pica_held);

/*
 * Reads every pipe's first plane, transcoder and port, writing nothing.
 */
void
drv_xe_firmware_pipes_read(
	struct xe_de *de,
	struct xe_firmware_pipe *pipes,
	unsigned count)
{
	uint32_t control;
	uint32_t transcoder;
	uint32_t function;
	uint32_t port;
	uint32_t at;
	unsigned pipe;

	/* Reads each pipe; a pipe's transcoder sits at the same distance from A's. */
	for (pipe = 0U; pipe < count; pipe++) {
		pipes[pipe].plane_on = 0U;
		pipes[pipe].transcoder_on = 0U;
		pipes[pipe].ddi = XE_PORT_NONE;
		at = pipe * XE_DE_PLANE_PIPE_STRIDE;

		/* A pipe whose power is off reads all ones and lights nothing. */
		control = drv_xe_de_read(de, XE_DE_PLANE_CONTROL + at);
		if (control == XE_FIRMWARE_UNPOWERED)
			continue;

		/* The first plane's state. */
		if ((control & XE_DE_PLANE_ENABLE) != 0U)
			pipes[pipe].plane_on = 1U;

		/* The transcoder's state and its DDI function; a dark one reads nothing. */
		transcoder = drv_xe_de_read(de, XE_DE_TRANSCODER_CONFIG + at);
		if (transcoder == XE_FIRMWARE_UNPOWERED)
			transcoder = 0U;
		function = drv_xe_de_read(de, XE_DE_DDI_FUNCTION + at);
		if (function == XE_FIRMWARE_UNPOWERED)
			function = 0U;

		/* A transcoder that is off drives no port. */
		if ((transcoder & XE_DE_TRANSCODER_ENABLE) == 0U)
			continue;
		pipes[pipe].transcoder_on = 1U;

		/* The port the transcoder drives, when the DDI function names one. */
		if ((function & XE_DE_DDI_FUNCTION_ENABLE) == 0U)
			continue;
		port = (function >> XE_FIRMWARE_PORT_SHIFT) & XE_FIRMWARE_PORT_MASK;
		if (port != 0U)
			pipes[pipe].ddi = port - 1U;
	}
}

/*
 * Chooses the pipe that shows the built-in panel.
 *
 * A lit pipe has its first plane and its transcoder on.  The only lit pipe
 * on port A is the panel's.  One lit pipe that names no port is taken as
 * the panel's, as a single lit pipe was before the port was read.
 */
unsigned
drv_xe_firmware_pipes_panel(
	const struct xe_firmware_pipe *pipes,
	unsigned count)
{
	unsigned lit_count;
	unsigned lit_pipe;
	unsigned port_a_count;
	unsigned port_a_pipe;
	unsigned pipe;

	/* Counts the lit pipes, and those of them on port A. */
	lit_count = 0U;
	lit_pipe = XE_FIRMWARE_PIPE_NONE;
	port_a_count = 0U;
	port_a_pipe = XE_FIRMWARE_PIPE_NONE;
	for (pipe = 0U; pipe < count; pipe++) {
		if (pipes[pipe].plane_on == 0U)
			continue;
		if (pipes[pipe].transcoder_on == 0U)
			continue;

		lit_count++;
		lit_pipe = pipe;
		if (pipes[pipe].ddi == XE_PORT_A) {
			port_a_count++;
			port_a_pipe = pipe;
		}
	}

	/* The one pipe on port A is the panel's. */
	if (port_a_count == 1U)
		return port_a_pipe;

	/* Two pipes on port A cannot be told apart. */
	if (port_a_count != 0U)
		return XE_FIRMWARE_PIPE_NONE;

	/* Without port A, only a single pipe that names no port can be the panel's. */
	if (lit_count != 1U)
		return XE_FIRMWARE_PIPE_NONE;
	if (pipes[lit_pipe].ddi != XE_PORT_NONE)
		return XE_FIRMWARE_PIPE_NONE;

	/* Succeeded: the single pipe whose port cannot be read. */
	return lit_pipe;
}

/*
 * Reports whether the panel's plane may be taken with the loader's
 * framebuffer.
 */
int
drv_xe_firmware_pipes_framebuffer(
	unsigned found,
	unsigned plane_count,
	unsigned stolen_known,
	uint64_t stolen_offset,
	uint64_t framebuffer_offset)
{
	uint64_t named;
	uint64_t drawn;

	/* The only lit plane is the one the framebuffer was found with. */
	if (found == 0U && plane_count < 2U)
		return 1;

	/* A plane whose pages were not read cannot be told apart. */
	if (stolen_known == 0U)
		return 1;

	/* The first pages of the plane and of the framebuffer. */
	named = stolen_offset & ~((uint64_t)XE_PAGE_BYTES - 1U);
	drawn = framebuffer_offset & ~((uint64_t)XE_PAGE_BYTES - 1U);
	if (named != drawn)
		return 0;

	/* Succeeded: the plane shows the framebuffer. */
	return 1;
}

/*
 * Stops every pipe but the panel's.
 *
 * The steps are those of a lit output's end (outputs.c), each run over
 * every pipe before the next one, so that every transcoder on a shared
 * port has stopped before the port's buffer is turned off.  A step that
 * times out is logged by the function that ran it, and the next one goes
 * on.
 */
void
drv_xe_firmware_pipes_stop(
	struct xe_de *de,
	const struct xe_firmware_pipe *pipes,
	unsigned count,
	unsigned panel,
	const struct xe_ports *ports)
{
	struct xe_pica pica;
	uint32_t at;
	unsigned pica_held;
	unsigned pipe;
	int stops;
	int before;

	/* The PICA's well every Type-C port shares: nothing else uses it yet. */
	pica.de = de;
	pica.users = 0U;
	pica_held = 0U;

	/* Turns each pipe's first plane off, armed by its surface. */
	for (pipe = 0U; pipe < count; pipe++) {
		stops = xe_firmware_pipe_stops(pipes, pipe, panel);
		if (!stops)
			continue;
		at = pipe * XE_DE_PLANE_PIPE_STRIDE;
		drv_xe_de_write(de, XE_DE_PLANE_CONTROL + at, 0U);
		drv_xe_de_write(de, XE_DE_PLANE_SURFACE + at, 0U);
	}

	/* Stops each running transcoder, which clears its DDI function too. */
	for (pipe = 0U; pipe < count; pipe++) {
		stops = xe_firmware_pipe_stops(pipes, pipe, panel);
		if (!stops)
			continue;
		if (pipes[pipe].transcoder_on != 0U)
			drv_xe_pipe_transcoder_disable(de, pipe);
	}

	/* Stops each transcoder's AVI InfoFrame. */
	for (pipe = 0U; pipe < count; pipe++) {
		stops = xe_firmware_pipe_stops(pipes, pipe, panel);
		if (!stops)
			continue;
		drv_xe_hdmi_avi(de, pipe, 0);
	}

	/* Turns each port's DDI buffer off. */
	for (pipe = 0U; pipe < count; pipe++) {
		stops = xe_firmware_pipe_stops(pipes, pipe, panel);
		if (!stops)
			continue;
		if (pipes[pipe].ddi != XE_PORT_NONE)
			drv_xe_pipe_transcoder_buffer_off(de, pipe, pipes[pipe].ddi);
	}

	/* Deselects each transcoder's clock. */
	for (pipe = 0U; pipe < count; pipe++) {
		stops = xe_firmware_pipe_stops(pipes, pipe, panel);
		if (!stops)
			continue;
		if (pipes[pipe].ddi != XE_PORT_NONE)
			drv_xe_pipe_transcoder_clock(de, pipe, pipes[pipe].ddi, 0);
	}

	/* Stops each port once: its PHY, its AUX power and its Type-C ownership. */
	for (pipe = 0U; pipe < count; pipe++) {
		stops = xe_firmware_pipe_stops(pipes, pipe, panel);
		if (!stops)
			continue;
		if (pipes[pipe].ddi == XE_PORT_NONE)
			continue;
		before = xe_firmware_port_stopped_before(pipes, pipe, panel);
		if (!before)
			xe_firmware_port_stop(de, pipes[pipe].ddi, ports, &pica, &pica_held);
	}

	/* Lets the hold of the PICA's well go, now that no port needs it. */
	if (pica_held != 0U)
		drv_xe_pica_put(&pica);

	/* Turns each pipe's power well off. */
	for (pipe = 0U; pipe < count; pipe++) {
		stops = xe_firmware_pipe_stops(pipes, pipe, panel);
		if (!stops)
			continue;
		(void)drv_xe_de_well_off(de, XE_DE_WELL_PIPE_A + pipe);
	}

	/* Says which pipes were stopped. */
	for (pipe = 0U; pipe < count; pipe++) {
		stops = xe_firmware_pipe_stops(pipes, pipe, panel);
		if (!stops)
			continue;
		if (pipes[pipe].ddi == XE_PORT_NONE) {
			kern_logf("xe: display: pipe %c, which the firmware left on without a port, is stopped\n", 'A' + (int)pipe);
		} else {
			kern_logf("xe: display: pipe %c, which the firmware lit on DDI %u, is stopped; its port is an external output's\n", 'A' + (int)pipe, pipes[pipe].ddi);
		}
	}
}

/* Reports whether a pipe is one the stop turns off: not the panel's, and on. */
static int
xe_firmware_pipe_stops(
	const struct xe_firmware_pipe *pipes,
	unsigned pipe,
	unsigned panel)
{
	/* The panel's pipe is kept. */
	if (pipe == panel)
		return 0;

	/* A dark pipe has nothing to stop. */
	if (pipes[pipe].plane_on == 0U && pipes[pipe].transcoder_on == 0U)
		return 0;

	/* Succeeded: it is stopped. */
	return 1;
}

/* Reports whether an earlier stopped pipe drives the same port as this one. */
static int
xe_firmware_port_stopped_before(
	const struct xe_firmware_pipe *pipes,
	unsigned pipe,
	unsigned panel)
{
	unsigned earlier;
	int stops;

	/* Looks at each pipe before this one. */
	for (earlier = 0U; earlier < pipe; earlier++) {
		stops = xe_firmware_pipe_stops(pipes, earlier, panel);
		if (!stops)
			continue;
		if (pipes[earlier].ddi == pipes[pipe].ddi)
			return 1;
	}

	/* Succeeded: this pipe is the port's first. */
	return 0;
}

/*
 * Stops one port as an external output's end does: the PHY's PLL, the AUX
 * power, and for a Type-C port the ownership and the TCSS power.  The first
 * Type-C port given back takes a hold of the PICA's well (*pica_held),
 * which keeps the well on for the ports after it; the caller lets it go.
 */
static void
xe_firmware_port_stop(
	struct xe_de *de,
	unsigned ddi,
	const struct xe_ports *ports,
	struct xe_pica *pica,
	unsigned *pica_held)
{
	struct xe_port bare;
	const struct xe_port *port;
	struct xe_tc tc;
	struct xe_cx0 phy;
	struct xe_aux aux;
	unsigned index;
	int error;

	/* What the DDI alone says of the port, for a VBT that does not name it. */
	kern_memset(&bare, 0, sizeof(bare));
	bare.ddi = ddi;
	bare.tc = XE_PORT_NO_TC;
	if (ddi >= XE_PORT_TC1 && ddi <= XE_PORT_TC4)
		bare.tc = ddi - XE_PORT_TC1;
	bare.aux = XE_PORT_NO_AUX;

	/* The VBT's description, when it names the port. */
	port = &bare;
	for (index = 0U; index < ports->count; index++) {
		if (ports->port[index].ddi == ddi)
			port = &ports->port[index];
	}

	/* A Type-C port the firmware owns is recorded as connected, so it can be given back. */
	if (port->tc != XE_PORT_NO_TC) {
		drv_xe_tc_init(&tc, de, pica, port);
		error = drv_xe_tc_adopt(&tc);

		/* A Thunderbolt connection's PHY, ownership and power are left alone. */
		if (error == ENOTSUP) {
			kern_logf("xe: display: DDI %u carries Thunderbolt; its PHY is left alone\n", ddi);
			return;
		}

		/* The PICA's well stays on until every port is stopped. */
		if (error == 0 && *pica_held == 0U) {
			pica->users++;
			*pica_held = 1U;
		}
	}

	/* The PHY's PLL off, while the port is still the display's. */
	error = drv_xe_cx0_init(&phy, de, ddi, XE_CX0_BOTH_LANES, port->lane_reversal);
	if (error == 0)
		drv_xe_cx0_disable(&phy);

	/* The AUX channel's power. */
	if (port->aux != XE_PORT_NO_AUX) {
		error = drv_xe_aux_init(&aux, de, port->aux);
		if (error == 0)
			drv_xe_aux_power(&aux, 0);
	}

	/* The Type-C ownership and the TCSS power, after the PHY; nothing for a port not recorded. */
	if (port->tc != XE_PORT_NO_TC)
		drv_xe_tc_disconnect(&tc);
}
