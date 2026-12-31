/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations of the user on an account's event (wish.h): made empty by
 * the editor, filled, and released by whoever holds them last.
 */

#include "wish.h"

#include <stdlib.h>

/*
 * Makes an empty wish for the editor to fill; NULL without memory.
 */
struct cal_wish *
cal_wish_new(void)
{
	struct cal_wish *wish;

	wish = calloc(1U, sizeof(*wish));

	/* Succeeded or not, the pointer says it. */
	return wish;
}

/*
 * Releases a wish with the event it was opened as and its new values.
 */
void
cal_wish_free(
	struct cal_wish *wish)
{
	/* Nothing was made. */
	if (wish == NULL)
		return;

	free(wish->key);
	free(wish->etag);
	free(wish->raw);
	ce_group_free(wish->group);
	ce_event_free(wish->event);
	free(wish);
}
