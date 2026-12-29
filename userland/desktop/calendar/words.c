/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of Calendar's notifications (words.h).  The core does not look
 * up translations, so the words are handed to it from here.
 */

#include "words.h"

#include <keiland/keiland.h>

/*
 * Fills in the words of the notifications.
 */
void
cal_words(
	struct ce_words *words)
{
	words->span = kl_tr("{1}\xe2\x80\x93{2}");
	words->span_place = kl_tr("{1}\xe2\x80\x93{2} \xc2\xb7 {3}");
	words->started = kl_tr("Started at {1}");
	words->all_day = kl_tr("All day");
	words->all_day_place = kl_tr("{1} \xc2\xb7 {2}");
	words->many = kl_tr("{1} events");
	words->locked = kl_tr("You have an event");
	words->open = kl_tr("Open Calendar to see them");
}
