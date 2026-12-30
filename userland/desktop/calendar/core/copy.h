/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's copies (copy.c): one event or series of an account made
 * into an iCalendar of one's own, the name of a calendar made here, and the
 * writing of a copy that is read back before it is kept.
 */

#ifndef CALENDAR_CORE_COPY_H
#define CALENDAR_CORE_COPY_H

#include "event.h"

#include <stddef.h>
#include <stdint.h>

/* The longest name of a calendar made here, in bytes, without its NUL. */
#define CE_COPY_NAME_MAX	120U

/* What a copy lacks of the event it was made from. */
#define CE_COPY_SPAN	1U	/* a series without its rule: only the turns held here */
#define CE_COPY_CUT	2U	/* the notes are cut */
#define CE_COPY_PEOPLE	4U	/* the others in it are left out */
#define CE_COPY_MORE	8U	/* attachments and the like are left out */

int ce_copy_name(const char *wanted, char name[CE_COPY_NAME_MAX + 1U]);	/* EINVAL: nothing is left of it, or it is the memos' */
int ce_copy_ics(const struct ce_group *group, const char *raw, const char *new_uid, int64_t stamp, char **text, size_t *length, unsigned *lacks);	/* raw: the service's own iCalendar, or NULL; ENOTSUP: it cannot be copied; ENOMEM, EINVAL */
int ce_copy_write(const char *folder, const char *file, const char *text, size_t length);	/* EEXIST; EIO: what was read back differs; errno values */

#endif
