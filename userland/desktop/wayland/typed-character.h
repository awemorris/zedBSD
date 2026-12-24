/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The character a key types on the US layout, with Shift and Caps Lock
 * (typed-character.c), for the compositor's own fields: the login and lock
 * screens' password and the security key's PIN.
 */

#ifndef KWL_TYPED_CHARACTER_H
#define KWL_TYPED_CHARACTER_H

#include <stdint.h>

/* The character the evdev key types under the seat's modifiers and locked modifiers, or 0 for none. */
char kwl_typed_character(uint32_t key, uint32_t modifiers, uint32_t locked_modifiers);

#endif
