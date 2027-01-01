/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the room a window's name has in its title bar beside
 * the controls (titlebar-shell.c's kwl_titlebar_title_limit), with the
 * window's controls and the text's width faked.
 *
 * A name keeps enough room to tell a document by before the controls of
 * the second rank and the search field's width do, takes what is left when
 * no path or tab can use it, the room of controls that went into "..."
 * included, and gives way to the controls that must stay.
 * The search field being typed in stays shown while the controls beside it
 * give way.
 */

#include "userland/desktop/wayland/titlebar-shell.c"

#include <stdio.h>

/* A character's width here. */
#define TEST_CHARACTER	8

/* The room beside the mark and the buttons of a window 1000 wide. */
#define TEST_ROOM	820

/* The window and its controls. */
static struct kwl_server test_server;
static struct kwl_object test_surface;
static struct kwl_titlebar_model test_model;

/* The checks failed. */
static unsigned test_failures;

/* The fakes: the window's controls, no menu, and a text's width. */
struct kwl_titlebar_model *
kwl_titlebar_of_surface(
	struct kwl_object *surface,
	struct kwl_object **titlebar)
{
	*titlebar = surface;
	return &test_model;
}

/* No menu. */
struct kwl_menu_model *
kwl_menu_of_surface(
	struct kwl_object *surface,
	struct kwl_object **menu)
{
	*menu = surface;
	return NULL;
}

/* A text's width. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	return (int32_t)strlen(text) * TEST_CHARACTER;
}

/* Adds a control to the window. */
static void
add_control(
	uint32_t role,
	uint32_t priority,
	char *label)
{
	struct kwl_titlebar_control *control;

	control = &test_model.shown.controls[test_model.shown.control_count];
	test_model.shown.control_count++;
	control->id = test_model.shown.control_count;
	control->role = role;
	control->priority = priority;
	control->label = label;
}

/* Says a check that failed, with the room given. */
static void
check(
	int passed,
	const char *what,
	int32_t limit)
{
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s (%d)\n", what, (int)limit);
	}
}

int
main(void)
{
	struct shell_item items[SHELL_ITEMS];
	struct kwl_menu_area area;
	int32_t crumb;
	int32_t limit;
	unsigned count;
	unsigned overflow;
	unsigned compact;
	unsigned index;

	/* A document's window: a few controls that stay, the zoom and the fits of the second rank, and a search. */
	test_model.shown.mode = KWL_TITLEBAR_CONTROLS;
	add_control(KWL_CONTROL_BACK, KWL_PRIORITY_PRIMARY, "Previous");
	add_control(KWL_CONTROL_FORWARD, KWL_PRIORITY_PRIMARY, "Next");
	add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_NORMAL, "Page 1 of 19");
	add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_SECONDARY, "Fit Width");
	add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_SECONDARY, "Fit Page");
	add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_PRIMARY, "Annotate in Notes");
	add_control(KWL_CONTROL_SEARCH, KWL_PRIORITY_NORMAL, "Find");
	limit = kwl_titlebar_title_limit(&test_server, &test_surface, TEST_ROOM);
	check(limit >= 150, "the document's name can be told", limit);

	/* A narrow window: the name gives way to the controls that stay, and has the room the ones that went leave. */
	limit = kwl_titlebar_title_limit(&test_server, &test_surface, 420);
	check(limit >= 56 && limit < 160, "a narrow window's name gives way", limit);
	memset(&area, 0, sizeof(area));
	area.right = 420 - TITLE_GAP - limit;
	count = shell_layout(&test_server, &test_surface, &test_model.shown, 0U, &area, 0U, items, &crumb, &overflow, &compact);
	check(count == 7U && items[0].shown != 0U && items[1].shown != 0U && items[5].shown != 0U, "the controls that stay are shown", limit);

	/* The same window with the search field being typed in: the field stays, whatever else gives way. */
	memset(&area, 0, sizeof(area));
	area.right = 560;
	shell_titlebar.field.surface = &test_surface;
	shell_titlebar.field.id = 7U;
	count = shell_layout(&test_server, &test_surface, &test_model.shown, 0U, &area, 1U, items, &crumb, &overflow, &compact);
	check(count == 7U && items[6].shown != 0U && compact == 0U, "the field typed in is shown", (int32_t)items[6].shown);
	check(items[2].shown == 0U && overflow != 0U, "the page's number gives way to it", (int32_t)items[2].shown);
	shell_titlebar.field.surface = NULL;
	shell_titlebar.field.id = 0U;

	/* A small window with more controls than fit (a calculator's): the name takes the room of the ones in "...". */
	test_model.shown.control_count = 0;
	add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_NORMAL, "Basic");
	add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_NORMAL, "Scientific");
	add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_PRIMARY, "History");
	limit = kwl_titlebar_title_limit(&test_server, &test_surface, 202);
	check(limit == 72, "the name has the room of the controls that went", limit);
	memset(&area, 0, sizeof(area));
	area.right = 202 - TITLE_GAP - limit;
	count = shell_layout(&test_server, &test_surface, &test_model.shown, 0U, &area, 0U, items, &crumb, &overflow, &compact);
	check(count == 3U && items[0].shown == 0U && items[2].shown != 0U && overflow != 0U, "the control that stays is shown beside it", limit);

	/* A picture's window: few controls, and what is left is the name's. */
	test_model.shown.control_count = 0;
	add_control(KWL_CONTROL_BACK, KWL_PRIORITY_PRIMARY, "Previous");
	add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_NORMAL, "2 / 2");
	limit = kwl_titlebar_title_limit(&test_server, &test_surface, TEST_ROOM);
	check(limit > TEST_ROOM / 2, "the name has the room left", limit);

	/* With a path, what is left is the path's. */
	add_control(KWL_CONTROL_BREADCRUMB, KWL_PRIORITY_NORMAL, "Home");
	limit = kwl_titlebar_title_limit(&test_server, &test_surface, TEST_ROOM);
	check(limit == TEST_ROOM / 5, "a path leaves the name its fifth", limit);

	/* A path and controls that must stay (a browser's window): the name's room goes to them first. */
	for (index = 0U; index < 8U; index++)
		add_control(KWL_CONTROL_GENERIC, KWL_PRIORITY_NORMAL, "Control");
	limit = kwl_titlebar_title_limit(&test_server, &test_surface, TEST_ROOM);
	check(limit == 56, "controls that must stay come before the name", limit);

	/* The verdict. */
	if (test_failures != 0U)
		return 1;
	printf("wayland-titlebar-title: PASS\n");
	return 0;
}
