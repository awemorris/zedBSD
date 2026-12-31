/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words for a refusal of the PIN that is not the person's mistake
 * (pin-words.h).
 */

#include "pin-words.h"

#include <stddef.h>
#include <string.h>

static const char *pin_lost_message(unsigned left);

/*
 * Words a refusal of the PIN that is not the person's mistake.  The reason is
 * sessiond's word: "chip-gone" and "device" take the PIN away, "busy" leaves
 * it, and any other word is not said here.
 */
const char *
kwl_pin_words(
	const char *reason,
	unsigned left,
	int *lost)
{
	const char *message;
	int differs;

	/* Nothing is lost until a reason says so. */
	*lost = 0;
	if (reason == NULL)
		return NULL;

	/* The chip is busy: the same PIN may be tried again. */
	differs = strcmp(reason, "busy");
	if (differs == 0)
		return "Busy. Try again.";

	/* The chip is gone, or did not answer: the PIN cannot be used now. */
	differs = strcmp(reason, "chip-gone");
	if (differs != 0)
		differs = strcmp(reason, "device");
	if (differs != 0)
		return NULL;

	/* The PIN goes, and the message names what is left. */
	*lost = 1;
	message = pin_lost_message(left);

	/* Succeeded: the message for a PIN that cannot be used. */
	return message;
}

/* Gives the message for a PIN that is lost, by the first way left of the password, the recovery code and any other. */
static const char *
pin_lost_message(
	unsigned left)
{
	/* The password, when the account has it. */
	if ((left & KWL_PIN_LEFT_PASSWORD) != 0U)
		return "The Secure PIN cannot be used now. Use your password.";

	/* The recovery code of an account without a password. */
	if ((left & KWL_PIN_LEFT_RECOVERY) != 0U)
		return "The Secure PIN cannot be used now. Use your recovery code.";

	/* Anything else there is. */
	return "The Secure PIN cannot be used now. Use another way to sign in.";
}
