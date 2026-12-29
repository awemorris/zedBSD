/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Online synchronization status where the backend does not offer it yet:
 * Linux and FreeBSD.  kl_backend_online_status_open returns NULL and the
 * other calls answer ENOTSUP or 0.
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <string.h>

/*
 * Always returns NULL because online sync status is unsupported here.
 */
struct kl_backend_online_status_watch *
kl_backend_online_status_open(
	void)
{
	/* Not supported on this platform. */
	return NULL;
}

/*
 * Ignores close on an unsupported watcher.
 */
void
kl_backend_online_status_close(
	struct kl_backend_online_status_watch *watch)
{
	(void)watch;
}

/*
 * Reports nothing changed and returns ENOTSUP.
 */
int
kl_backend_online_status_update(
	struct kl_backend_online_status_watch *watch,
	unsigned *changed)
{
	(void)watch;
	if (changed != NULL)
		*changed = 0U;

	/* Not supported on this platform. */
	return ENOTSUP;
}

/*
 * Clears status and returns ENOTSUP.
 */
int
kl_backend_online_status_get(
	const struct kl_backend_online_status_watch *watch,
	unsigned kind,
	struct kl_backend_online_status *status)
{
	(void)watch;
	(void)kind;
	if (status != NULL)
		memset(status, 0, sizeof(*status));

	/* Not supported on this platform. */
	return ENOTSUP;
}

/*
 * Refuses PAUSE/RESUME with ENOTSUP.
 */
int
kl_backend_online_status_pause(
	struct kl_backend_online_status_watch *watch,
	unsigned paused)
{
	(void)watch;
	(void)paused;

	/* Not supported on this platform. */
	return ENOTSUP;
}

/*
 * Reports no pending pause reply.
 */
int
kl_backend_online_status_take_pause(
	struct kl_backend_online_status_watch *watch,
	int *error)
{
	(void)watch;
	(void)error;

	/* No reply available. */
	return 0;
}
