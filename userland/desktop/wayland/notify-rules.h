/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the notifications as they are listed (notify-rules.c): the
 * log grouped by application, and the words of when one came.  Nothing is
 * drawn and nothing is kept, so the host tests run it without the server.
 */

#ifndef KWL_NOTIFY_RULES_H
#define KWL_NOTIFY_RULES_H

#include "notify.h"

#include <stddef.h>
#include <stdint.h>

/*
 * One line of the list: a notification that either stands for the others of
 * its application, which are hidden under it, or is one of the application
 * that was opened.  It lasts only as long as the log it was made from.
 */
struct kwl_notify_line {
	const struct kwl_notification *item;	/* valid as the log it came from */
	unsigned more;				/* others of its application hidden under it */
	unsigned member;			/* one of an opened application's, after its first */
};

uint32_t kwl_notify_group_key(const struct kwl_notification *item);	/* never 0 */
size_t kwl_notify_lines(const struct kwl_notification *const *log, size_t count, uint32_t opened, struct kwl_notify_line *lines, size_t capacity);
void kwl_notify_when(int64_t at, int64_t now, char *text, size_t size);

#endif
