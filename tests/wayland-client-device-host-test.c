/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the rule that tells whether the programs the
 * compositor starts are told the device it draws on
 * (kwl_client_device_wanted in userland/desktop/wayland/bridge-rules.c).
 *
 * The expected values come from the rule written in bridge-rules.h: the
 * bridge's form always tells; otherwise two or more physical devices tell;
 * one device or none known tells nothing.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -fsanitize=address,undefined \
 *    tests/wayland-client-device-host-test.c -o <out> && <out>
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
	unsigned count;

	/* Not the bridge: only a count of two or more tells. */
	check_int(kwl_client_device_wanted(0U, 0U), 0, "no bridge, count 0 (unknown)");
	check_int(kwl_client_device_wanted(0U, 1U), 0, "no bridge, one device");
	check_int(kwl_client_device_wanted(0U, 2U), 1, "no bridge, two devices");
	check_int(kwl_client_device_wanted(0U, 3U), 1, "no bridge, three devices");
	check_int(kwl_client_device_wanted(0U, 16U), 1, "no bridge, sixteen devices");
	check_int(kwl_client_device_wanted(0U, 0xffffffffU), 1, "no bridge, largest count");

	/* The bridge: always, whatever the count. */
	check_int(kwl_client_device_wanted(1U, 0U), 1, "bridge, count 0");
	check_int(kwl_client_device_wanted(1U, 1U), 1, "bridge, one device");
	check_int(kwl_client_device_wanted(1U, 2U), 1, "bridge, two devices");
	check_int(kwl_client_device_wanted(5U, 1U), 1, "bridge (any non-zero), one device");

	/* Every count from 0 to 40 against the rule written another way. */
	for (count = 0U; count <= 40U; count++) {
		check_int(kwl_client_device_wanted(0U, count), count >= 2U ? 1 : 0, "no bridge, count sweep");
		check_int(kwl_client_device_wanted(1U, count), 1, "bridge, count sweep");
	}

	printf("wayland-client-device-host-test: %u checks, %u failures\n", checks, failures);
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
