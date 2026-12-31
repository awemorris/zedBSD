/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words for a refusal of the PIN that is not the person's mistake
 * (pin-words.c): the security chip that keeps a Secure PIN could not judge
 * it.  The login and locked screens (greeter.c) and the dialog that
 * confirms who the person is (confirm-form.c) say the same.
 *
 * It knows nothing of the server, the backend or the fonts, so the host
 * tests run it alone.  Its texts are the English msgids that the callers
 * translate when they draw.
 */

#ifndef KWL_PIN_WORDS_H
#define KWL_PIN_WORDS_H

/* What is left to sign in with when the PIN cannot be used, as bits. */
#define KWL_PIN_LEFT_PASSWORD	0x1U
#define KWL_PIN_LEFT_RECOVERY	0x2U
#define KWL_PIN_LEFT_OTHER	0x4U

/*
 * Words a refusal of the PIN that is not the person's mistake: the message
 * (a message ID), or NULL for a reason that is not one of these.  *lost is 1
 * when the PIN cannot be used now and goes from the ways offered.
 */
const char *kwl_pin_words(const char *reason, unsigned left, int *lost);

#endif
