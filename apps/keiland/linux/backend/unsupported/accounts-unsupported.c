/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The online accounts where the backend does not offer them yet: Linux and
 * FreeBSD.  There is no account daemon here; the list stays empty and
 * nothing ever changes.
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <stdlib.h>

/* The record of an empty following; it holds nothing. */
struct kl_backend_online_accounts {
	unsigned unused;
};

/*
 * Starts following nothing.
 */
struct kl_backend_online_accounts *
kl_backend_online_accounts_open(
	void)
{
	/* A record, so that the caller can tell an empty list from no memory. */
	return calloc(1U, sizeof(struct kl_backend_online_accounts));
}

/*
 * Stops following nothing.
 */
void
kl_backend_online_accounts_close(
	struct kl_backend_online_accounts *accounts)
{
	/* The record. */
	free(accounts);
}

/*
 * Nothing ever changes.
 */
int
kl_backend_online_accounts_update(
	struct kl_backend_online_accounts *accounts,
	unsigned *changed)
{
	/* A record and somewhere to say what changed. */
	if (accounts == NULL || changed == NULL)
		return EINVAL;

	/* Nothing changed. */
	*changed = 0U;
	return 0;
}

/*
 * No account.
 */
size_t
kl_backend_online_accounts_get(
	const struct kl_backend_online_accounts *accounts,
	struct kl_backend_online_account *list,
	size_t capacity)
{
	/* The list is empty. */
	(void)accounts;
	(void)list;
	(void)capacity;
	return 0U;
}
