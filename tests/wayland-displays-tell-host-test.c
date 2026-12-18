/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the displays objects being told when the displays the
 * compositor knows change (output_list_apply in
 * userland/desktop/wayland/output-switch.c).
 *
 * It checks that a list that differs from the one kept (a count, a handle
 * or a name) tells the displays objects once, that the same list again
 * tells nothing (a told snapshot would void a layout edit in progress),
 * and that an unreadable list tells nothing.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-displays-tell-host-test.c -o <out> -pthread && <out>
 */

#include "userland/desktop/wayland/output-switch.c"

#include <stdlib.h>

/* How many times the displays objects were told. */
static unsigned told;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void list_make(struct kwl_display_list *list, unsigned count, const char *name0, const char *name1);

/* The tell the check counts. */
void
kwl_displays_tell(
	struct kwl_server *server)
{
	(void)server;
	told++;
}

/* Counts one check. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", name);
}

/* Makes a list of the count, each display with its own handle and the names given. */
static void
list_make(
	struct kwl_display_list *list,
	unsigned count,
	const char *name0,
	const char *name1)
{
	unsigned index;

	memset(list, 0, sizeof(*list));
	list->result = VK_SUCCESS;
	list->count = count;
	for (index = 0U; index < count; index++) {
		list->displays[index] = (VkDisplayKHR)(uintptr_t)(0x100U + index);
		list->widths[index] = 1920U;
		list->heights[index] = 1080U;
	}
	(void)snprintf(list->names[0], sizeof(list->names[0]), "%s", name0);
	(void)snprintf(list->names[1], sizeof(list->names[1]), "%s", name1);
}

int
main(void)
{
	struct kwl_server *server;
	struct kwl_display_list list;
	VkResult result;

	server = calloc(1U, sizeof(*server));
	server->compose = calloc(1U, sizeof(*server->compose));
	if (server == NULL || server->compose == NULL)
		return 1;

	/* No display known yet, one listed: told once. */
	list_make(&list, 1U, "edp", "");
	told = 0U;
	result = output_list_apply(server, &list);
	check(result == VK_SUCCESS, "first list result");
	check(told == 1U, "first list tells once");
	check(server->compose->display_count == 1U, "first list kept");

	/* The same list again: nothing told. */
	told = 0U;
	result = output_list_apply(server, &list);
	check(result == VK_SUCCESS, "same list result");
	check(told == 0U, "same list tells nothing");

	/* A second display: told once. */
	list_make(&list, 2U, "edp", "dp-1");
	told = 0U;
	(void)output_list_apply(server, &list);
	check(told == 1U, "added display tells once");
	told = 0U;
	(void)output_list_apply(server, &list);
	check(told == 0U, "same two displays tell nothing");

	/* A name that changed with the same handle: told once. */
	list_make(&list, 2U, "edp", "hdmi-1");
	told = 0U;
	(void)output_list_apply(server, &list);
	check(told == 1U, "renamed display tells once");

	/* A handle that changed with the same name: told once. */
	list_make(&list, 2U, "edp", "hdmi-1");
	list.displays[1] = (VkDisplayKHR)(uintptr_t)0x900U;
	told = 0U;
	(void)output_list_apply(server, &list);
	check(told == 1U, "new handle tells once");

	/* An unreadable list: nothing told, the list kept. */
	list_make(&list, 0U, "", "");
	list.result = VK_ERROR_UNKNOWN;
	told = 0U;
	result = output_list_apply(server, &list);
	check(result == VK_ERROR_UNKNOWN, "unreadable result");
	check(told == 0U, "unreadable list tells nothing");
	check(server->compose->display_count == 2U, "unreadable list keeps the one before");

	/* Fewer displays: told once. */
	list_make(&list, 1U, "edp", "");
	told = 0U;
	(void)output_list_apply(server, &list);
	check(told == 1U, "removed display tells once");

	printf("checks=%u failures=%u\n", checks, failures);
	if (failures != 0U) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
