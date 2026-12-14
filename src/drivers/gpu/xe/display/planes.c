/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plan of the universal planes of the panel's pipe (see planes.h).
 *
 * XXX: not implemented yet; every function refuses with ENOSYS (or
 * reports 0) and writes nothing, and nothing calls them.
 */

#include "planes.h"

#include <uapi/errno.h>
#include <stddef.h>

/*
 * Plans the pipe's planes for the desktop and one NV12 picture.
 */
int
drv_xe_planes_plan(
	const struct xe_planes_pipe *pipe,
	unsigned desktop_layout,
	const struct xe_planes_video *video,
	struct xe_plane_arrangement *arrangement)
{
	(void)pipe;
	(void)desktop_layout;
	(void)video;
	(void)arrangement;

	/* Not implemented: no plan. */
	return ENOSYS;
}

/*
 * Computes one surface's watermarks on the pipe.
 */
int
drv_xe_planes_wm(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_surface *surface,
	struct xe_planes_wm *wm)
{
	(void)pipe;
	(void)surface;
	(void)wm;

	/* Not implemented: no watermarks. */
	return ENOSYS;
}

/*
 * Splits the planes' range of the display buffer between the surfaces.
 */
int
drv_xe_planes_ddb(
	const struct xe_planes_pipe *pipe,
	unsigned count,
	struct xe_planes_wm *wm,
	const uint64_t *rate,
	uint32_t *start,
	uint32_t *end,
	unsigned *level)
{
	(void)pipe;
	(void)count;
	(void)wm;
	(void)rate;
	(void)start;
	(void)end;
	(void)level;

	/* Not implemented: no split. */
	return ENOSYS;
}

/*
 * Reports a surface's pixel rate in kHz.
 */
uint32_t
drv_xe_planes_pixel_rate(
	uint32_t pipe_pixel_rate_khz,
	const struct xe_planes_surface *surface)
{
	(void)pipe_pixel_rate_khz;
	(void)surface;

	/* Not implemented: no rate. */
	return 0U;
}

/*
 * Reports a surface's relative data rate.
 */
uint64_t
drv_xe_planes_data_rate(
	const struct xe_planes_surface *surface)
{
	(void)surface;

	/* Not implemented: no rate. */
	return 0U;
}

/*
 * Picks the pipe scaler that shows the picture at its destination size.
 */
int
drv_xe_planes_scaler_pick(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_video *video,
	int *scaler)
{
	(void)pipe;
	(void)video;
	(void)scaler;

	/* Not implemented: no scaler. */
	return ENOSYS;
}
