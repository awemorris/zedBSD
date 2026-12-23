/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the titlebar presentation's two small rules
 * (userland/desktop/wayland/titlebar-policy.h): the colour a control's
 * ground is built from, and what becomes of a keyboard request a client made
 * for a text control.
 *
 * It checks that the ground is white in the light appearance; that in the dark
 * one it is the system bar's black once it is drawn, whether the glass turns
 * its lightness over (a floating titlebar) or keeps it (a window docked in the
 * system bar); and that the opacity is carried through;
 * and that a request runs while its window has the keyboard, is dropped
 * when a window that had the keyboard has not now (a window the user left),
 * and waits while a window that has not had it yet (a new one) does not.
 *
 * cc -std=gnu11 -Wall -Wextra -Werror -Iuserland/desktop/wayland \
 *    tests/titlebar-policy-host-test.c -o <out> -lm && <out>
 */

#include "titlebar-policy.h"

#include <math.h>
#include <stdio.h>

/* How near a channel is to be, below what 8 bits show. */
#define NEAR	0.001f

static unsigned failures;

/* Reports a failed check. */
static void
check(int condition, const char *what)
{
	if (condition == 0) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Checks the ground a state gives. */
static void
ground_is(int dark, unsigned keep, float alpha, float value, const char *what)
{
	float ground[4] = { 0.5f, 0.5f, 0.5f, 0.5f };

	kwl_titlebar_ground(dark, keep, alpha, ground);
	check(ground[0] == value && ground[1] == value && ground[2] == value, what);
	check(ground[3] == alpha, what);
}

/* Checks that the ground of the dark appearance is the bar's black as it is drawn. */
static void
black_is(unsigned keep, float alpha, const char *what)
{
	float ground[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
	float shift;

	/* What the glass does with a colour of little saturation, unless the colours are kept (glass.c). */
	kwl_titlebar_ground(1, keep, alpha, ground);
	shift = 0.0f;
	if (keep == 0U)
		shift = 1.0f - (fmaxf(ground[0], fmaxf(ground[1], ground[2])) + fminf(ground[0], fminf(ground[1], ground[2])));

	/* The bar's own colour. */
	check(fabsf(ground[0] + shift - KA_BAR_RED) < NEAR, what);
	check(fabsf(ground[1] + shift - KA_BAR_GREEN) < NEAR, what);
	check(fabsf(ground[2] + shift - KA_BAR_BLUE) < NEAR, what);
	check(ground[3] == alpha, what);
}

int
main(void)
{
	/* White in the light appearance, floating or docked. */
	ground_is(0, 0U, 0.55f, 1.0f, "light floating is white");
	ground_is(0, 1U, 0.95f, 1.0f, "light docked is white");

	/* The bar's black in the dark one: turned over by the glass, or kept. */
	black_is(0U, 0.55f, "dark floating is the bar's black");
	black_is(1U, 0.95f, "dark docked is the bar's black");

	/* The opacity is the caller's. */
	black_is(1U, 0.0f, "dark docked, clear");
	ground_is(0, 0U, 0.35f, 1.0f, "the pill's opacity");

	/* A window with the keyboard gets its request done, whether or not it had it before. */
	check(kwl_titlebar_focus_verdict(1, 0U) == KWL_TITLEBAR_FOCUS_RUN, "new window with the keyboard runs");
	check(kwl_titlebar_focus_verdict(1, 1U) == KWL_TITLEBAR_FOCUS_RUN, "window with the keyboard runs");

	/* A window the user left does not get its field selected back. */
	check(kwl_titlebar_focus_verdict(0, 1U) == KWL_TITLEBAR_FOCUS_DROP, "window that lost the keyboard drops");

	/* A new window waits for the keyboard. */
	check(kwl_titlebar_focus_verdict(0, 0U) == KWL_TITLEBAR_FOCUS_KEEP, "new window without the keyboard waits");

	if (failures != 0U) {
		printf("%u checks failed\n", failures);
		return 1;
	}
	printf("titlebar-policy-host-test: ok\n");
	return 0;
}
