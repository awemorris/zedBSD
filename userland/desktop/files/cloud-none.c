/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Empty cloud storage integration for builds without libonline.
 */

#include "files.h"

#include <errno.h>

/*
 * Starts cloud integration (no-op when libonline is absent).
 */
int
fm_cloud_begin(
	struct fm_app *app)
{
	/* Nothing to connect. */
	(void)app;
	return 0;
}

/*
 * Reports zero cloud storage places when libonline is absent.
 */
size_t
fm_cloud_places(
	const struct fm_app *app,
	struct fm_cloud_place *places,
	size_t capacity)
{
	/* No cloud mounts exist without the daemon. */
	(void)app;
	(void)places;
	(void)capacity;
	return 0U;
}

/*
 * Reports zero because no cloud folders are known without the daemon.
 */
int
fm_cloud_inside(
	const struct fm_app *app,
	const char *path)
{
	/* Nothing is inside a cloud folder. */
	(void)app;
	(void)path;
	return 0;
}

/*
 * Reports zero because no folder is a cloud folder's without the daemon.
 */
int
fm_cloud_folder(
	const struct fm_app *app,
	const struct fm_entry *entry)
{
	/* No folder is downloaded or freed as a whole. */
	(void)app;
	(void)entry;
	return 0;
}

/*
 * Reports FM_CLOUD_NONE because no cloud integration is active.
 */
unsigned
fm_cloud_mark(
	const struct fm_app *app,
	const struct fm_entry *entry)
{
	/* No badge is shown. */
	(void)app;
	(void)entry;
	return FM_CLOUD_NONE;
}

/*
 * Performs no cloud polling when libonline is absent.
 */
void
fm_cloud_tick(
	struct fm_app *app)
{
	/* Nothing to poll. */
	(void)app;
}

/*
 * Releases cloud state (no-op when libonline is absent).
 */
void
fm_cloud_end(
	struct fm_app *app)
{
	/* Nothing to release. */
	(void)app;
}

/*
 * Reports zero because no file is away without cloud mounts.
 */
int
fm_cloud_away(
	const struct fm_app *app,
	const struct fm_entry *entry)
{
	/* No file is away. */
	(void)app;
	(void)entry;
	return 0;
}

/*
 * Reports zero because no path is inside a cloud mount.
 */
int
fm_cloud_path_away(
	const struct fm_app *app,
	const char *path)
{
	/* No path is away. */
	(void)app;
	(void)path;
	return 0;
}

/*
 * Rejects download requests when cloud integration is absent.
 */
int
fm_cloud_download(
	struct fm_app *app,
	const char *path)
{
	/* No daemon to contact. */
	(void)app;
	(void)path;
	return ENOTSUP;
}

/*
 * Rejects free-space requests when cloud integration is absent.
 */
int
fm_cloud_free(
	struct fm_app *app,
	const char *path)
{
	/* No daemon to contact. */
	(void)app;
	(void)path;
	return ENOTSUP;
}

/*
 * Rejects opening cloud sync details when cloud integration is absent.
 */
int
fm_cloud_details(
	struct fm_app *app)
{
	/* No cloud integration is built in. */
	(void)app;
	return ENOTSUP;
}

/*
 * Falls back immediately with ENOTSUP when cloud integration is absent.
 */
int
fm_cloud_trash(
	struct fm_app *app,
	char *const *paths,
	size_t count)
{
	/* Nothing is sent to a service trash without libonline. */
	(void)app;
	(void)paths;
	(void)count;
	return ENOTSUP;
}

/*
 * Reports no download error when cloud integration is absent.
 */
const char *
fm_cloud_download_error(
	const struct fm_app *app,
	const char *path)
{
	/* No error text. */
	(void)app;
	(void)path;
	return NULL;
}

/*
 * Ignores wake callback registration when cloud integration is absent.
 */
void
fm_cloud_set_wake(
	struct fm_app *app,
	void (*wake)(void *context),
	void *context)
{
	/* No background thread exists. */
	(void)app;
	(void)wake;
	(void)context;
}

/*
 * Reports no timed cloud work when libonline is absent.
 */
int
fm_cloud_due(
	const struct fm_app *app,
	uint64_t now)
{
	/* Never due. */
	(void)app;
	(void)now;
	return -1;
}

/*
 * Draws nothing for the cloud sidebar icon when libonline is absent.
 */
void
fm_cloud_draw_icon(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size,
	kl_color color)
{
	/* Unused without cloud places. */
	(void)canvas;
	(void)x;
	(void)y;
	(void)size;
	(void)color;
}

/*
 * Draws nothing for a cloud badge when libonline is absent.
 */
void
fm_cloud_draw_badge(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size,
	unsigned mark)
{
	/* Unused without cloud marks. */
	(void)canvas;
	(void)x;
	(void)y;
	(void)size;
	(void)mark;
}

/*
 * Draws nothing for an entry badge when libonline is absent.
 */
void
fm_cloud_draw_entry_badge(
	const struct fm_app *app,
	struct kl_canvas *canvas,
	const struct fm_entry *entry,
	float x,
	float y,
	float size)
{
	/* Unused without cloud marks. */
	(void)app;
	(void)canvas;
	(void)entry;
	(void)x;
	(void)y;
	(void)size;
}
