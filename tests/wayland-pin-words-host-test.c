/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the words for a refusal of the PIN that is not the
 * person's mistake (pin-words.c): each reason word against what is left to
 * sign in with.
 *
 *   sh tests/wayland-pin-words-host-test.sh
 */

#include "userland/desktop/wayland/pin-words.h"

#include <stdio.h>
#include <string.h>

/* What the three messages say. */
#define SAY_PASSWORD	"The Secure PIN cannot be used now. Use your password."
#define SAY_RECOVERY	"The Secure PIN cannot be used now. Use your recovery code."
#define SAY_OTHER	"The Secure PIN cannot be used now. Use another way to sign in."
#define SAY_BUSY	"Busy. Try again."

static unsigned test_checks;
static unsigned test_failed;

static void test_words(const char *reason, unsigned left, const char *wanted, int lost, int line);

int
main(
	void)
{
	static const struct {
		unsigned left;
		const char *wanted;
	} rows[] = {
		{ 0U, SAY_OTHER },
		{ KWL_PIN_LEFT_PASSWORD, SAY_PASSWORD },
		{ KWL_PIN_LEFT_RECOVERY, SAY_RECOVERY },
		{ KWL_PIN_LEFT_OTHER, SAY_OTHER },
		{ KWL_PIN_LEFT_PASSWORD | KWL_PIN_LEFT_OTHER, SAY_PASSWORD },
		{ KWL_PIN_LEFT_RECOVERY | KWL_PIN_LEFT_OTHER, SAY_RECOVERY },
		{ KWL_PIN_LEFT_PASSWORD | KWL_PIN_LEFT_RECOVERY, SAY_PASSWORD },
		{ KWL_PIN_LEFT_PASSWORD | KWL_PIN_LEFT_RECOVERY | KWL_PIN_LEFT_OTHER, SAY_PASSWORD }
	};
	static const char *const others[] = {
		"bad-secret", "pin-off", "timeout", "internal", "locked", "style-off",
		"chip-changed", "chip-locked", "chip-owned", "chip-none", ""
	};
	size_t index;

	/* The chip gone, and the device that did not answer, against what is left. */
	for (index = 0U; index < sizeof(rows) / sizeof(rows[0]); index++) {
		test_words("chip-gone", rows[index].left, rows[index].wanted, 1, __LINE__);
		test_words("device", rows[index].left, rows[index].wanted, 1, __LINE__);
		test_words("busy", rows[index].left, SAY_BUSY, 0, __LINE__);
	}

	/* Any other reason is not one of these. */
	for (index = 0U; index < sizeof(others) / sizeof(others[0]); index++)
		test_words(others[index], KWL_PIN_LEFT_PASSWORD, NULL, 0, __LINE__);
	test_words(NULL, KWL_PIN_LEFT_PASSWORD, NULL, 0, __LINE__);

	printf("wayland-pin-words-host-test: %u checks, %u failed\n", test_checks, test_failed);
	return test_failed != 0U;
}

/* Checks the message and lost for a reason against what is left. */
static void
test_words(
	const char *reason,
	unsigned left,
	const char *wanted,
	int lost,
	int line)
{
	const char *said;
	int differs;
	int got;

	/* lost starts at neither answer, so that a call that leaves it alone is seen. */
	got = -1;
	said = kwl_pin_words(reason, left, &got);

	/* The message, or none. */
	test_checks++;
	differs = 1;
	if (said == NULL && wanted == NULL)
		differs = 0;
	if (said != NULL && wanted != NULL)
		differs = strcmp(said, wanted);
	if (differs != 0) {
		test_failed++;
		printf("FAIL: line %d: reason %s left %u says %s, wanted %s\n", line, reason != NULL ? reason : "(null)", left,
		    said != NULL ? said : "(null)", wanted != NULL ? wanted : "(null)");
	}

	/* Whether the PIN goes. */
	test_checks++;
	if (got != lost) {
		test_failed++;
		printf("FAIL: line %d: reason %s left %u lost %d, wanted %d\n", line, reason != NULL ? reason : "(null)", left, got, lost);
	}
}
