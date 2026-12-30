/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The alarms told by calendarsync while no window of Calendar looks
 * (alarms.c): the events of this computer's calendars and of every account,
 * read by a thread of its own, the ones due worded with calendar/core's
 * alarms.  The main thread takes the notifications, gives them to the
 * desktop and answers; only then is an alarm marked as told, so that the
 * window and the daemon tell each one once.
 */

#ifndef CALENDARSYNC_ALARMS_H
#define CALENDARSYNC_ALARMS_H

#include "userland/desktop/calendar/core/alarm.h"

#include <stddef.h>
#include <stdint.h>

struct cs_alarms;

int cs_alarms_open(const char *kind_directory, const char *local_root, struct cs_alarms **alarms);	/* starts its thread */
void cs_alarms_changed(struct cs_alarms *alarms);					/* a table was written: look again */
int cs_alarms_take(struct cs_alarms *alarms, struct ce_say says[CE_SAY_MAX], size_t *count);	/* 1: these are to be shown now, then answered */
void cs_alarms_answer(struct cs_alarms *alarms, int refused);			/* 0: every one was given to the desktop */
int64_t cs_alarms_next(struct cs_alarms *alarms);					/* the wall clock of the next alarm or retry; INT64_MAX: none */
void cs_alarms_words(struct cs_alarms *alarms, const struct ce_words *words);		/* copied; the thread looks only once it has them */

#ifdef CS_ALARMS_TEST_CLOCK
/* A test's build reads the clock here, counts the files read and tells which change was last looked at. */
extern _Atomic int64_t cs_alarms_test_clock;
unsigned cs_alarms_test_reads(struct cs_alarms *alarms);
unsigned cs_alarms_test_seen(struct cs_alarms *alarms);
#endif

#endif
