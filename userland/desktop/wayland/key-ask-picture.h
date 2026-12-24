/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog's picture of the key and its port
 * (key-ask-picture.c): what the state asks for, drawn from rounded boxes.
 */

#ifndef KWL_KEY_ASK_PICTURE_H
#define KWL_KEY_ASK_PICTURE_H

#include "kwl.h"

#include <stdint.h>

/* Draws a picture (enum kwl_key_picture, key-states.h) in the rectangle (x, y, width, height) given. */
void kwl_key_picture_draw(struct kwl_server *server, struct kwl_list *command, unsigned picture, const int32_t *rect);

#endif
