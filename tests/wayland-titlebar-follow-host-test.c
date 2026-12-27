/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the compositor's text field shows when the client
 * changes its text: a breadcrumb's path follows the client until the user
 * changes it, and what was typed, composed or is being selected stays.  The
 * real titlebar-shell.c, with the rest of the compositor faked.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-titlebar-follow-host-test.c -o <out> -lm && <out>
 */

#include "userland/desktop/wayland/titlebar-shell.c"

#include <stdio.h>
#include <string.h>

/* The server, the window, its titlebar and the model with one control. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_surface;
static struct kwl_object test_titlebar;
static struct kwl_titlebar_model test_model;
static struct kwl_titlebar_control test_control;

/* The control's text, and how many checks failed. */
static char test_text[KWL_TITLEBAR_TEXT_MAX + 1U];
static unsigned test_failed;

static void test_start(uint32_t role, const char *text);
static void test_commit(const char *text);
static void test_expect(const char *name, const char *text, size_t anchor, size_t cursor);

/* The fake rest of the compositor. */

/* titlebar.c's rule: a client of version 8 or later takes the long text. */
size_t
kwl_titlebar_text_max(
	const struct kwl_object *titlebar)
{
	if (titlebar == NULL || titlebar->version < 8U)
		return KWL_TITLEBAR_TEXT_OLD_MAX;
	return KWL_TITLEBAR_TEXT_MAX;
}

struct kwl_titlebar_model *
kwl_titlebar_of_surface(
	struct kwl_object *surface,
	struct kwl_object **titlebar)
{
	(void)surface;
	*titlebar = &test_titlebar;
	return &test_model;
}

const struct kwl_titlebar_control *
kwl_titlebar_control(
	const struct kwl_titlebar_state *state,
	uint32_t id)
{
	(void)state;
	if (id != test_control.id)
		return NULL;
	return &test_control;
}

void
kwl_titlebar_send_text(
	struct kwl_object *titlebar,
	uint32_t id,
	const char *text,
	int done,
	uint32_t how)
{
	(void)titlebar;
	(void)id;
	(void)text;
	(void)done;
	(void)how;
}

void
kwl_ime_field_changed(
	struct kwl_server *server)
{
	(void)server;
}

/* Runs the checks; exits 0 when all hold. */
int
main(
	void)
{
	/* An empty field given the keyboard shows the address that comes after, all selected. */
	test_start(KWL_CONTROL_BREADCRUMB, "");
	test_commit("https://a.example/");
	test_expect("late address", "https://a.example/", 0, 18);

	/* It follows again, and a shorter text leaves nothing of the longer one. */
	test_commit("about:b");
	test_expect("next address", "about:b", 0, 7);

	/* The same text leaves a moved cursor. */
	shell_titlebar.field.anchor = 3;
	shell_titlebar.field.cursor = 3;
	test_commit("about:b");
	test_expect("same address", "about:b", 3, 3);

	/* A new one then has the cursor at its end, nothing selected. */
	test_commit("about:cd");
	test_expect("moved cursor", "about:cd", 8, 8);

	/* All of it selected backwards, as a press on the box does, stays selected. */
	shell_titlebar.field.anchor = 8;
	shell_titlebar.field.cursor = 0;
	test_commit("about:e");
	test_expect("pressed box", "about:e", 0, 7);

	/* What was typed stays. */
	shell_field_insert("x", 1);
	test_commit("about:f");
	test_expect("typed", "x", 1, 1);

	/* So does an emptied field. */
	test_start(KWL_CONTROL_BREADCRUMB, "about:a");
	shell_field_erase(0);
	test_commit("about:b");
	test_expect("emptied", "", 0, 0);

	/* Composing and a selection being dragged keep the text; it follows once they are over. */
	test_start(KWL_CONTROL_BREADCRUMB, "about:a");
	strcpy(shell_titlebar.field.preedit, "k");
	test_commit("about:b");
	test_expect("composing", "about:a", 0, 7);
	shell_titlebar.field.preedit[0] = '\0';
	shell_titlebar.selecting = 1;
	test_commit("about:b");
	test_expect("dragging", "about:a", 0, 7);
	shell_titlebar.selecting = 0;
	test_commit("about:b");
	test_expect("afterwards", "about:b", 0, 7);

	/* A search field keeps its own text. */
	test_start(KWL_CONTROL_SEARCH, "one");
	test_commit("two");
	test_expect("search", "one", 0, 3);

	/* The longest text there may be. */
	test_start(KWL_CONTROL_BREADCRUMB, "");
	memset(test_text, 'a', KWL_TITLEBAR_TEXT_MAX);
	test_text[KWL_TITLEBAR_TEXT_MAX] = '\0';
	kwl_titlebar_field_check(&test_server);
	test_expect("longest", test_text, 0, KWL_TITLEBAR_TEXT_MAX);

	/* Succeeded when none failed. */
	if (test_failed != 0U) {
		printf("wayland-titlebar-follow: FAIL %u\n", test_failed);
		return 1;
	}
	printf("wayland-titlebar-follow: PASS\n");
	return 0;
}

/* Gives a control with a text the keyboard. */
static void
test_start(
	uint32_t role,
	const char *text)
{
	memset(&shell_titlebar.field, 0, sizeof(shell_titlebar.field));
	shell_titlebar.selecting = 0;
	test_client.server = &test_server;
	test_surface.client = &test_client;
	test_titlebar.client = &test_client;
	test_titlebar.version = 8U;
	test_model.shown.mode = KWL_TITLEBAR_CONTROLS;
	test_control.id = 5;
	test_control.role = role;
	test_control.enabled = 1;
	test_control.text = test_text;
	strcpy(test_text, text);
	shell_focus(&test_server, &test_surface, &test_control, 0U, 0U);
}

/* The client commits the control with a text. */
static void
test_commit(
	const char *text)
{
	strcpy(test_text, text);
	kwl_titlebar_field_check(&test_server);
}

/* Compares the field with what it should have. */
static void
test_expect(
	const char *name,
	const char *text,
	size_t anchor,
	size_t cursor)
{
	const struct shell_field *field;

	field = &shell_titlebar.field;
	if (strcmp(field->text, text) == 0 && field->length == strlen(text) && field->anchor == anchor && field->cursor == cursor)
		return;
	printf("FAIL %s: [%s] length=%zu anchor=%zu cursor=%zu\n", name, field->text, field->length, field->anchor, field->cursor);
	test_failed++;
}
