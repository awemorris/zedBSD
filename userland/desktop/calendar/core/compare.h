/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compares a waiting change of an account's event with the event as the
 * service has it now.
 *
 * A change holds the new values of the fields it changes, "set", and the
 * values they had when it was made, "was".  Field by field the two and the
 * value of now tell whether the change can still be sent, is there already or
 * clashes with someone else's.
 */

#ifndef CALENDAR_CORE_COMPARE_H
#define CALENDAR_CORE_COMPARE_H

#include "item.h"

/* What a waiting change is to the event as the service has it now. */
#define CE_FREE 0U	/* what is left can be sent */
#define CE_DONE 1U	/* it is all there already */
#define CE_CLASH 2U	/* someone else changed the same thing */

/*
 * The value of one field as a change carries it.  rules are the lines of the
 * series, as in struct ce_item; only the RRULE lines are part of the value.
 * The value is the caller's.
 */
int ce_field_value(const struct ce_event *event, const char *const *rules, size_t rule_count, const char *field, struct mj_value **value);	/* EINVAL: no such field; ENOMEM */

/*
 * Whether two values of a field mean the same.  The clocks are the starts of
 * the events the values are of; NULL when not known.  The values are not
 * changed.
 */
int ce_field_same(const char *field, struct mj_value *a, const struct ce_time *a_start, struct mj_value *b, const struct ce_time *b_start, int *same);	/* EINVAL, ENOMEM */

/*
 * Compares a change with the event as it is now.  left is the part still to
 * send, as {"set","was"}; fields are the names that clash.  Both are the
 * caller's, or NULL.  patch is not changed.
 */
int ce_compare(const struct ce_item *now, struct mj_value *patch, unsigned *answer, struct mj_value **left, struct mj_value **fields);	/* EINVAL, ENOMEM */

#endif
