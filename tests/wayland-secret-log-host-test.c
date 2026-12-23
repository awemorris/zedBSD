/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the marks that keep a secret out of the compositor's log
 * (userland/desktop/wayland/secret-log.c): a key pressed while a secret is
 * typed stays hidden through its release and its repeats until it is pressed
 * again in the ordinary way, key codes out of range are left alone, and a
 * place is written as " x=.. y=.." or as nothing.
 *
 * sh tests/wayland-secret-log-host-test.sh
 */

#include "userland/desktop/wayland/secret-log.h"

#include <stdio.h>
#include <string.h>

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL %s\n", what);
	}
}

int
main(void)
{
	static struct kwl_secret_keys keys;
	char text[KWL_SECRET_PLACE];
	const char *place;

	/* A press while secret hides the key, through its release and repeats. */
	kwl_secret_key(&keys, 28U, 1U, 1);
	check(kwl_secret_key_hidden(&keys, 28U), "pressed while secret is hidden");
	kwl_secret_key(&keys, 28U, 2U, 0);
	check(kwl_secret_key_hidden(&keys, 28U), "a repeat changes nothing");
	kwl_secret_key(&keys, 28U, 0U, 0);
	check(kwl_secret_key_hidden(&keys, 28U), "the release stays hidden");
	check(!kwl_secret_key_hidden(&keys, 29U), "the neighbour is not hidden");

	/* The next ordinary press shows it again. */
	kwl_secret_key(&keys, 28U, 1U, 0);
	check(!kwl_secret_key_hidden(&keys, 28U), "an ordinary press shows the key");

	/* A repeat or a release does not mark a key. */
	kwl_secret_key(&keys, 30U, 2U, 1);
	kwl_secret_key(&keys, 30U, 0U, 1);
	check(!kwl_secret_key_hidden(&keys, 30U), "only a press marks a key");

	/* The last key code there is, and codes past it. */
	kwl_secret_key(&keys, KWL_SECRET_KEYS - 1U, 1U, 1);
	check(kwl_secret_key_hidden(&keys, KWL_SECRET_KEYS - 1U), "the last code");
	kwl_secret_key(&keys, KWL_SECRET_KEYS, 1U, 1);
	kwl_secret_key(&keys, 0xffffffffU, 1U, 1);
	check(!kwl_secret_key_hidden(&keys, KWL_SECRET_KEYS), "a code out of range");
	check(!kwl_secret_key_hidden(&keys, 0xffffffffU), "a code far out of range");

	/* A place said and a place kept. */
	place = kwl_secret_place(text, 0, -5, 7);
	check(strcmp(place, " x=-5 y=7") == 0, "a place is written");
	place = kwl_secret_place(text, 1, -5, 7);
	check(place[0] == '\0', "a hidden place is empty");
	place = kwl_secret_place(text, 0, -2147483647 - 1, -2147483647 - 1);
	check(strcmp(place, " x=-2147483648 y=-2147483648") == 0, "the longest place fits");

	printf("secret-log host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
