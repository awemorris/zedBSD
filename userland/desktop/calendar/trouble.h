/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Makes the words of a change that could not be made (trouble.c): which
 * choices it has, what each side holds where they differ, and whom using this
 * computer's side tells.  The texts are copies, so the item outlives the
 * snapshot it was made from.
 */

#ifndef CALENDAR_TROUBLE_H
#define CALENDAR_TROUBLE_H

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/sheet.h"

int cal_trouble_make(const struct ca_refused *refused, const char *account, const char *calendar, struct cal_trouble *trouble);	/* ENOMEM; calendar: its name, or "" */

#endif
