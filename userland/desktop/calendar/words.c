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

/*
 * Fills in the words of the notifications.
 */
void
cal_words(
	struct ce_words *words)
{
	words->span = "{1}\xe2\x80\x93{2}";
	words->span_place = "{1}\xe2\x80\x93{2} \xc2\xb7 {3}";
	words->started = "Started at {1}";
	words->all_day = "All day";
	words->all_day_place = "{1} \xc2\xb7 {2}";
	words->many = "{1} events";
	words->locked = "You have an event";
	words->open = "Open Calendar to see them";
}
