/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PIN's field of the security key dialog (key-ask-secret.c): one page,
 * mapped once and locked into memory, that holds what the person types and
 * is zeroed as soon as it has been handed to the keys.  Nothing else copies
 * it; the drawing is given its length alone.
 */

#ifndef KWL_KEY_ASK_SECRET_H
#define KWL_KEY_ASK_SECRET_H

/* The fewest characters CTAP lets a PIN have, and the most. */
#define KWL_KEY_SECRET_MIN	4U
#define KWL_KEY_SECRET_MAX	63U

int kwl_key_secret_open(void);
void kwl_key_secret_wipe(void);
int kwl_key_secret_add(char character);
void kwl_key_secret_erase(void);
unsigned kwl_key_secret_length(void);
const char *kwl_key_secret_text(void);

#endif
