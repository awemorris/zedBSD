/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendars kept by Microsoft Graph: how a request is made and the list of an
 * account's calendars (graph.c).
 */

#ifndef CALENDARSYNC_GRAPH_H
#define CALENDARSYNC_GRAPH_H

#include "userland/desktop/calendarsync/calendarsync.h"
#include "userland/desktop/libonline/json.h"

const struct cs_service *cg_service(void);	/* for accounts of a company or a school and for personal ones */
void cg_get(struct ol_worker *worker, const char *url, unsigned flags, unsigned most, struct mj_value **root, struct ol_outcome *outcome);	/* most: items of one page */

#endif
