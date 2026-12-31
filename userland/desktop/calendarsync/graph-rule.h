/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Microsoft Graph's recurrence (a pattern and a range) and the RRULE lines of
 * Calendar's records, both ways (graph-rule.c).  Neither the network nor a
 * file is used here.
 */

#ifndef CALENDARSYNC_GRAPH_RULE_H
#define CALENDARSYNC_GRAPH_RULE_H

#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/mediastorage/json.h"

#include <stddef.h>

/*
 * Microsoft Graph's recurrence as one RRULE line, with "RRULE:" in front.
 * zone is the event's; NULL: not known.
 */
int cg_rule_read(struct mj_value *recurrence, const struct ce_zone *zone, int all_day, char *line, size_t room);	/* ENOTSUP: no line says it; EMSGSIZE */

/*
 * And back.  start is the clock of the first turn in zone; zone_name is what
 * the service calls the zone, or NULL for a day-long event.
 */
int cg_rule_write(const struct ce_rule *rule, const struct ce_time *start, int all_day, const struct ce_zone *zone, const char *zone_name, struct mj_value **recurrence);	/* ENOTSUP; ENOMEM; the caller's */

#endif
