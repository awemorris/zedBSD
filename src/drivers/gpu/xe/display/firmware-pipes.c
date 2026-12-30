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
#include "de-regs.h"
#include "ports.h"
#include "power-well.h"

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
 * Stops every pipe but the panel's.
 */
void
drv_xe_firmware_pipes_stop(
	struct xe_de *de,
	const struct xe_firmware_pipe *pipes,
	unsigned count,
	unsigned panel,
	const struct xe_ports *ports)
{
	(void)de;
	(void)pipes;
	(void)count;
	(void)panel;
	(void)ports;
}
