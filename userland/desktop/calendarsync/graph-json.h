/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is sent to Microsoft Graph for a waiting change: the neutral fields of
 * Calendar as the members of a request's body (graph-json.c).  Neither the
 * network nor the table is used here.
 */

#ifndef CALENDARSYNC_GRAPH_JSON_H
#define CALENDARSYNC_GRAPH_JSON_H

#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/mediastorage/json.h"

/* One neutral field set, as a change carries it, put into a body for the service. */
struct cg_form {
	const struct ce_time *start;		/* the clock the rule counts from */
	const struct ce_zone *zone;		/* and its zone; NULL: a day-long event, or a moment */
	int all_day;
	int remove_rule;			/* 1: no rule is written as null; 0: it is left out */
};

/*
 * Fills form with the start of a "when", its clock kept in clock: what a rule
 * of the same change counts from.
 */
int cg_form_of(struct mj_value *when, struct ce_time *clock, struct cg_form *form, const char **word);	/* ENOTSUP, EINVAL, ENOMEM */

/*
 * The zone name a rule of the form is sent with; NULL: a day-long one.
 */
const char *cg_form_zone_name(const struct cg_form *form);

/*
 * Puts the fields of set that are there into body.  *word is the reason to
 * refuse with when ENOTSUP is returned, else NULL.
 */
int cg_put_fields(struct mj_value *set, const struct cg_form *form, struct mj_value *body, const char **word);	/* ENOTSUP, ENOMEM, EINVAL */

/*
 * The body that creates the event of a waiting change, with the change's uuid
 * as its transactionId.  *body is the caller's, NULL unless 0.
 */
int cg_create_body(struct mj_value *event, const char *uuid, struct mj_value **body, const char **word);	/* ENOTSUP, ENOMEM, EINVAL */

#endif
