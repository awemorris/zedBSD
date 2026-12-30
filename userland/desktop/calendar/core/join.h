/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Puts two changes of an event made one after the other into one (join.c).
 *
 * A change that waits has not reached the service, so an edit made after it
 * can be sent with it: the service sees the last values only, and what was
 * there before the first edit stays the value the change was made from.
 */

#ifndef CALENDAR_CORE_JOIN_H
#define CALENDAR_CORE_JOIN_H

#include "change.h"

/*
 * Puts a later change of an event into the one that waits before it.  1:
 * earlier holds both now.  0: the two stay two, and earlier is as it was.
 */
int ce_change_join(struct ol_change *earlier, const struct ol_change *later);

#endif
