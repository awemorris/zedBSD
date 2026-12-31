/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turns one operation of the user on an account's event into the changes that
 * wait to be sent (change.c).
 *
 * A change holds the new values of the fields it changes, "set", and the values
 * they had when it was made, "was".  A series parted at a turn makes two
 * changes: the new series first, and after it the old one cut short, so that
 * stopping between them can leave turns twice but never loses them.  The new
 * series carries the added and removed days from the cut on.
 */

#ifndef CALENDAR_CORE_CHANGE_H
#define CALENDAR_CORE_CHANGE_H

#include "event.h"
#include "userland/desktop/libonline/queue.h"

#include <stddef.h>

/* What a waiting change does (ol_change.op). */
#define CE_OP_CREATE 1U
#define CE_OP_CHANGE 2U		/* the event, or the whole series */
#define CE_OP_CHANGE_ONE 3U	/* one turn; the object is the series */
#define CE_OP_DELETE 4U
#define CE_OP_DELETE_ONE 5U
#define CE_OP_ANSWER 6U

/* The event an operation is on. */
struct ce_target {
	const struct ce_group *group;	/* as it is shown: the changes that wait are in it */
	const char *key;		/* of its item, i/<stream>/<id>; of a series, the master's */
	const char *etag;		/* of the item as the service has it, or NULL */
	const char *last;		/* the uuid of the last change that waits for key, or NULL */
};

/* The changes of one operation, to be stored in this order. */
struct ce_changes {
	struct ol_change change[2];
	size_t count;
	size_t lost;		/* of a parted series: turns changed on their own that become as the others again; the user is asked first */
};

/*
 * Each empties changes first and leaves it empty on an error.  tell is 1 only
 * when the user was asked and agreed that others are told.
 */
int ce_change_create(const char *stream, const struct ce_event *event, const char *rule, const char *from, struct ce_changes *changes);	/* rule without "RRULE:", NULL: once; from: NULL or "copy" */
/* A new event that is a whole series, with its added and removed days; its turns changed on their own are left out. */
int ce_change_create_series(const char *stream, const struct ce_group *group, const char *from, struct ce_changes *changes);	/* from: NULL or "copy" */
int ce_change_edit(const struct ce_target *target, unsigned reach, const char *name, const struct ce_edit *edit, int tell, struct ce_changes *changes);	/* EACCES, ENOTSUP, EDOM, ENOENT, EMSGSIZE, EINVAL, ENOMEM; 0 with no change: nothing differs */
int ce_change_remove(const struct ce_target *target, unsigned reach, const char *name, int tell, struct ce_changes *changes);
int ce_change_answer(const struct ce_target *target, const char *name, unsigned answer, int tell, struct ce_changes *changes);	/* name NULL: the whole series */
int ce_change_again(const struct ol_change *refused, const struct ce_group *now, const char *etag, int tell, struct ce_changes *changes);	/* a refused CHANGE or DELETE against the event as it is now; ENOENT: the turn is no more; EINVAL, ENOTSUP, ENOMEM */
void ce_changes_clear(struct ce_changes *changes);

#endif
