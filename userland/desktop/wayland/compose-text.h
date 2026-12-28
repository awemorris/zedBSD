/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compositor's drawing of text an input method is composing
 * (compose-text.c), for the fields it draws itself: the title bar's text
 * field and Home's search.
 */

#ifndef KWL_COMPOSE_TEXT_H
#define KWL_COMPOSE_TEXT_H

#include "glass.h"
#include "../artwork/compose.h"

#include <stdint.h>

/* Where composed text is drawn: its size, its start and baseline, the room it has across, and its ground's and its cursor's places over the baseline. */
struct kwl_compose_place {
	enum glass_size size;
	int32_t x;
	int32_t baseline;
	int32_t room;
	int32_t ground_above;
	int32_t ground_height;
	int32_t caret_above;
	int32_t caret_height;
};

/* Draws composed text within its room: the grounds, the characters over them, and the input method's cursor.  Returns the width drawn. */
int32_t kwl_compose_text_draw(struct kwl_server *server, struct kwl_list *command, const struct kwl_compose_place *place, const char *text, const struct ka_compose_range *range, const float *ink);

#endif
