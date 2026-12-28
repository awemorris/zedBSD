/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of <keiland/keiland_secret.h>.  The library cannot yet talk to the
 * account daemon, so each call reports ENOTSUP and the program keeps its own
 * way of storing secrets.
 */

#include <keiland/keiland.h>

#include <errno.h>

/*
 * Refuses to keep a secret.
 */
int
kl_secret_save(
	const char *label,
	const void *secret,
	size_t size)
{
	(void)label;
	(void)secret;
	(void)size;

	/* The system has no secret store for the program. */
	return ENOTSUP;
}

/*
 * Refuses to load a secret; *size is left as it was.
 */
int
kl_secret_load(
	const char *label,
	void *secret,
	size_t *size)
{
	(void)label;
	(void)secret;
	(void)size;

	/* The system has no secret store for the program. */
	return ENOTSUP;
}

/*
 * Refuses to erase a secret.
 */
int
kl_secret_erase(
	const char *label)
{
	(void)label;

	/* The system has no secret store for the program. */
	return ENOTSUP;
}
