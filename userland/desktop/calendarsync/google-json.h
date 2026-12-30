/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is sent to Google Calendar for a waiting change: the neutral fields of
 * Calendar as the body of a request (google-json.c).  Neither the network nor
 * the table is used here.
 */

#ifndef CALENDARSYNC_GOOGLE_JSON_H
#define CALENDARSYNC_GOOGLE_JSON_H

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/mediastorage/json.h"

#include <stddef.h>

/*
 * One waiting change of an event, as it is put into a request.
 *
 * items is the event as the service has it, first the event or the master and
 * after it the removed turns the table holds of that series.  All borrowed.
 */
struct gc_edit {
	const struct ce_item *const *items;
	size_t count;
	struct mj_value *raw;	/* the first item as the service said it, or NULL */
	struct mj_value *set;	/* only what is still to be sent */
	const char *cut;	/* the first turn no longer in the series, or NULL */
};

int gc_event_id(const char *uuid, char id[35]);										/* EINVAL */
int gc_create_body(struct mj_value *event, const char *uuid, struct mj_value **body, const char **word);		/* ENOTSUP with the word to refuse with; EINVAL, ENOMEM */
int gc_edit_body(const struct gc_edit *edit, struct mj_value **body, int *quiet, const char **word);			/* the same; quiet: nobody else needs to hear of it */
int gc_answer_body(const char *mail, unsigned answer, struct mj_value **body);						/* CE_ANSWER_* ; EINVAL */
int gc_original_text(const char *name, const struct ce_when *series, char *text, size_t room);				/* EINVAL */

#endif
