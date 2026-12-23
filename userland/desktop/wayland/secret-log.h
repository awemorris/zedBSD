/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The part of keeping a secret out of the log (secret-log.c) that needs
 * neither the server nor Vulkan: which keys were pressed while a secret
 * was being typed, and the text of a place a log line may leave out.  The
 * host's tests run it directly; whether a secret is being typed now is the
 * server's to say (input-secret.c).
 */

#ifndef KWL_SECRET_LOG_H
#define KWL_SECRET_LOG_H

#include <stdint.h>

/* The evdev key codes there are (KEY_CNT). */
#define KWL_SECRET_KEYS		768U

/* The room of a place's text: " x=-2147483648 y=-2147483648" and its end. */
#define KWL_SECRET_PLACE	32U

/*
 * The keys whose lines stay out of the log: those pressed while a secret
 * was being typed, a bit for each key code.  A bit stays through the key's
 * release, so that the release after the secret ended is left out too, and
 * goes at the next ordinary press.
 */
struct kwl_secret_keys {
	uint8_t pressed[KWL_SECRET_KEYS / 8U];
};

void kwl_secret_key(struct kwl_secret_keys *keys, uint32_t key, uint32_t state, int secret);
int kwl_secret_key_hidden(const struct kwl_secret_keys *keys, uint32_t key);
const char *kwl_secret_place(char *text, int hidden, int32_t x, int32_t y);

#endif
