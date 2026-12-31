/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pipes the firmware left lit (firmware-pipes.c).
 *
 * The firmware may light an external screen together with the built-in
 * panel, or alone.  The native display takes only the panel's pipe over
 * (the one that drives port A) and stops every other lit pipe, so that
 * the external outputs (outputs.c) can light their ports as they do
 * after a hotplug.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_FIRMWARE_PIPES_H
#define DRIVERS_GPU_XE_DISPLAY_FIRMWARE_PIPES_H

#include <stdint.h>

struct xe_de;
struct xe_ports;

/* No pipe. */
#define XE_FIRMWARE_PIPE_NONE		0xffU

/*
 * What a pipe shows as the firmware left it.
 *
 * Filled by drv_xe_firmware_pipes_read() before the driver writes to the
 * display, and never changed.
 */
struct xe_firmware_pipe {
	/* Nonzero when the first plane is on, and when the transcoder is. */
	unsigned plane_on;
	unsigned transcoder_on;

	/* The port the transcoder drives (XE_PORT_A ...), or XE_PORT_NONE. */
	unsigned ddi;
};

/*
 * Reads every pipe's first plane, transcoder and port, writing nothing.
 * count is at most XE_FIRMWARE_PLANES_MAX.
 */
void
drv_xe_firmware_pipes_read(
	struct xe_de *de,
	struct xe_firmware_pipe *pipes,
	unsigned count);

/*
 * Chooses the pipe that shows the built-in panel: the only lit pipe whose
 * port is A.  One lit pipe that names no port is taken as the panel's.
 * Returns the pipe, or XE_FIRMWARE_PIPE_NONE.  Pure.
 */
unsigned
drv_xe_firmware_pipes_panel(
	const struct xe_firmware_pipe *pipes,
	unsigned count);

/*
 * Reports nonzero when the panel's plane may be taken with the loader's
 * framebuffer.  found is its place among the plane_count lit planes the
 * start kept, stolen_known and stolen_offset the stolen pages it reads, and
 * framebuffer_offset the framebuffer's place in the stolen memory.  The only
 * lit plane is taken as it is.  With another lit plane, the panel's must
 * read the framebuffer's first page, or the console would draw on another
 * screen; a plane whose pages are not known is taken.  Pure.
 */
int
drv_xe_firmware_pipes_framebuffer(
	unsigned found,
	unsigned plane_count,
	unsigned stolen_known,
	uint64_t stolen_offset,
	uint64_t framebuffer_offset);

/*
 * Stops every pipe but the panel's and leaves their ports as an external
 * output's lighting expects them.  A step that times out is logged and the
 * next one goes on.  Precondition: the DC states are held off and the
 * power wells are the driver's.  May sleep.
 */
void
drv_xe_firmware_pipes_stop(
	struct xe_de *de,
	const struct xe_firmware_pipe *pipes,
	unsigned count,
	unsigned panel,
	const struct xe_ports *ports);

#endif /* DRIVERS_GPU_XE_DISPLAY_FIRMWARE_PIPES_H */
