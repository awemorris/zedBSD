/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader of the compositor's XKB keymap (keymap-read.c), which turns a
 * key and the modifiers into the characters they type without libxkbcommon.
 *
 * It reads only the forms the compositor's keymap writes, not any XKB text:
 * keys it cannot read type nothing.  The source is compiled into each
 * program that uses it.  Nothing here allocates memory, so a password field
 * can read a keymap when memory is short.
 */

#ifndef KEILAND_KEYMAP_READ_H
#define KEILAND_KEYMAP_READ_H

#include <stddef.h>
#include <stdint.h>

#define KMR_KEYS	256U		/* evdev codes */
#define KMR_LEVELS	4U
#define KMR_DEAD	0x80000000U	/* a dead key: the rest is the accent alone */

/* The modifiers in effect, as wl_keyboard.modifiers numbers them (held, latched and locked together). */
#define KMR_SHIFT	0x01U
#define KMR_LOCK	0x02U
#define KMR_CONTROL	0x04U
#define KMR_NUM		0x10U
#define KMR_LEVEL3	0x80U

/*
 * One keymap as read: what each evdev code types at each level, and the type
 * that picks the level from the modifiers.  All zero types nothing.
 */
struct kmr_keymap {
	unsigned char type[KMR_KEYS];
	uint32_t level[KMR_KEYS][KMR_LEVELS];
};

/* A dead key waiting for the next character. */
struct kmr_pending {
	uint32_t accent;
};

int kmr_read(struct kmr_keymap *keymap, const char *text, size_t length);
uint32_t kmr_character(const struct kmr_keymap *keymap, uint32_t key, uint32_t modifiers);
size_t kmr_type(const struct kmr_keymap *keymap, struct kmr_pending *pending, uint32_t key, uint32_t modifiers, char *text, size_t size);
int kmr_find(const struct kmr_keymap *keymap, uint32_t character, uint32_t *key, uint32_t *modifiers);
size_t kmr_utf8(uint32_t character, char text[5]);

#endif
