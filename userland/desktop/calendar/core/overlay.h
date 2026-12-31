/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shows an account's event as it will be once the changes that wait for it
 * have got through (overlay.c).
 *
 * The table holds only what the service has; what is on the screen is that
 * with the waiting changes laid over it, so that what the user did is seen at
 * once and nothing local is mixed into the service's records.
 */

#ifndef CALENDAR_CORE_OVERLAY_H
#define CALENDAR_CORE_OVERLAY_H

#include "change.h"

/* What became of the changes laid over an event. */
#define CE_WAITING 1U	/* one is not sent yet */
#define CE_REFUSED 2U	/* one could not be sent */

/*
 * Lays the changes that wait for one item over the event the service has.
 *
 * base is NULL when there is no item: the first change then makes the event.
 * The changes are in the order of the queue and all of this one key.  base is
 * not changed; shown is the caller's, or NULL when nothing is to be seen.  A
 * change that no longer fits is left out and still marked.
 */
int ce_overlay(const struct ce_group *base, const struct ol_change *const *changes, size_t count, struct ce_group **shown, unsigned *marks);	/* EINVAL, ENOMEM */

#endif
