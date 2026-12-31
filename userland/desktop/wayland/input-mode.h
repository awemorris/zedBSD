/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The input mode protocol (kl_input_mode_v1): an application that asks for
 * it hears what the keys type in one of its text inputs now.  The values
 * are the input method's (KWL_IME_MODE_*, ime.h).
 */

#ifndef KWL_INPUT_MODE_H
#define KWL_INPUT_MODE_H

#include "kwl.h"

int kwl_input_mode_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_input_mode_object_gone(struct kwl_object *object);
void kwl_input_mode_tick(struct kwl_server *server);
int kwl_input_mode_listening(const struct kwl_text_input *input);

#endif
