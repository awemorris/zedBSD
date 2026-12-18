/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the rule that tells whether the compositor's options
 * ask for the bridge's form (kwl_bridge_form_wanted in
 * userland/desktop/wayland/bridge-rules.c).
 *
 * The expected values come from the rule written in bridge-rules.h: a
 * scanout text that is the same as the render text names one device, which
 * draws and shows without a bridge (0); a scanout text with no render text
 * or another one asks for the bridge (1); no scanout text asks for nothing
 * (0).
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -fsanitize=address,undefined \
 *    tests/wayland-bridge-form-host-test.c -o <out> && <out>
 */

#include "userland/desktop/wayland/bridge-rules.c"

#include <stdio.h>

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check_int(long long got, long long want, const char *name);

int
main(void)
{
	/* The same text for both is one device: no bridge. */
	check_int(kwl_bridge_form_wanted("ghci", "ghci"), 0, "same text ghci");
	check_int(kwl_bridge_form_wanted("Intel UHD Graphics", "Intel UHD Graphics"), 0, "same text with spaces");

	/* Another text for each: the bridge. */
	check_int(kwl_bridge_form_wanted("ghci", "intel"), 1, "render ghci, scanout intel");
	check_int(kwl_bridge_form_wanted("intel", "ghci"), 1, "render intel, scanout ghci");

	/* One text that contains the other is still another text. */
	check_int(kwl_bridge_form_wanted("ghci", "ghci0"), 1, "scanout text longer");
	check_int(kwl_bridge_form_wanted("ghci0", "ghci"), 1, "render text longer");

	/* A scanout text and no render text: the bridge finds the render device. */
	check_int(kwl_bridge_form_wanted("", "ghci"), 1, "scanout only, empty render");
	check_int(kwl_bridge_form_wanted(NULL, "ghci"), 1, "scanout only, no render");

	/* No scanout text: nothing is asked, whatever the render text. */
	check_int(kwl_bridge_form_wanted("ghci", ""), 0, "render only, empty scanout");
	check_int(kwl_bridge_form_wanted("ghci", NULL), 0, "render only, no scanout");
	check_int(kwl_bridge_form_wanted("", ""), 0, "both empty");
	check_int(kwl_bridge_form_wanted(NULL, NULL), 0, "both absent");

	printf("wayland-bridge-form-host-test: %u checks, %u failures\n", checks, failures);
	return failures == 0U ? 0 : 1;
}

/* Counts one check and names it when the value is not the wanted one. */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL %s: got %lld want %lld\n", name, got, want);
	}
	return;
}
