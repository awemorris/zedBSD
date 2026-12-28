/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's menu on the host: shell/menu.c's table, its queue and the
 * check of Full Screen, and shell/window.c's routing of what is chosen to
 * the menu's queue or the titlebar's (shell/titlebar.c), and what the
 * location's field is given for a long URL.  libkeiland and the
 * parts of the shell these three files call are stubs here, so nothing
 * shows a window: the events a compositor would send are handed to
 * shell_app_dispatch.  Built and run by browser-menu-host-test.sh.
 */

#include "shell/internal.h"
#include "shell/log.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many events one dispatch of the test hands over at most. */
#define TEST_EVENTS	32U

/* The window every event is for (only its address is used). */
static char test_window_storage;

/* The events the next dispatch hands over, and how many were taken. */
static struct kl_app_event test_events[TEST_EVENTS];
static unsigned test_event_count;
static unsigned test_event_next;

/* What the menu told libkeiland: the table (or its removal) and the states. */
static const struct kl_menu_entry *test_menu;
static size_t test_menu_count;
static unsigned test_menu_calls;
static unsigned test_state_calls;
static uint32_t test_state_action;
static unsigned test_state;

/* The longest text the field takes (an older compositor's is shorter), the text it was given last, and what an editing ends with. */
static size_t test_text_most = 8191U;
static char test_text_shown[8192];
static const char *test_text_done;

/* The whole of the composed text the window keeps aside (NULL: the input's own). */
static const char *test_composed_whole;

/* The error kl_window_set_menu answers with. */
static int test_menu_error;

/* How many checks failed. */
static unsigned test_failures;

static void test_check(int ok, const char *what);
static void test_action(uint32_t code);
static void test_dispatch(struct shell_window *window);
static struct shell_window *test_find(void *context, struct kl_window *kui);
static void test_table(void);
static void test_routing(void);
static void test_without_menu(void);
static void test_long_url(void);
static int test_field_done(struct shell_titlebar *titlebar, const char *text);
static void test_composed(void);
static void test_compose_event(const char *text);

int
main(void)
{
	/* The table, the routing, and a compositor without the System Menu. */
	test_table();
	test_routing();
	test_without_menu();
	test_long_url();
	test_composed();

	/* Succeeded or failed, as the last line. */
	if (test_failures != 0U) {
		printf("FAIL (%u checks)\n", test_failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* A composed text longer than an input's is queued with the whole of it, which goes with the input or is freed when it is dropped. */
static void
test_composed(void)
{
	static char whole[601];
	struct shell_window window;
	struct shell_event event;
	unsigned index;
	int taken;

	for (index = 0U; index < 200U; index++)
		memcpy(whole + 3U * index, "\xe3\x81\x82", 3U);
	whole[600] = '\0';
	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;

	/* Longer than the input's text: the whole of it comes along. */
	test_composed_whole = whole;
	test_compose_event(whole);
	test_dispatch(&window);
	taken = shell_window_take(&window, &event);
	test_check(taken == 1 && event.type == SHELL_EVENT_TEXT_PREEDIT && event.data != NULL && strcmp(event.data, whole) == 0, "composed: the whole text comes along");
	if (taken == 1)
		free(event.data);

	/* One that fits carries none. */
	test_composed_whole = NULL;
	test_compose_event("kana");
	test_dispatch(&window);
	taken = shell_window_take(&window, &event);
	test_check(taken == 1 && event.data == NULL && strcmp(event.text, "kana") == 0, "composed: a short one has no more");

	/* Dropped texts are freed (the sanitizer reports one that is not), and the others stay. */
	test_composed_whole = whole;
	test_compose_event(whole);
	test_action(0x201U);
	test_compose_event(whole);
	test_dispatch(&window);
	shell_window_drop_text(&window);
	test_composed_whole = NULL;
}

/* Adds a composed text to the events of the next dispatch, its input's text cut as the window cuts it. */
static void
test_compose_event(
	const char *text)
{
	struct kl_app_event *event;
	size_t length;

	length = strlen(text);
	if (length >= KL_WINDOW_TEXT_MAX) {
		length = KL_WINDOW_TEXT_MAX - 1U;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}

	event = &test_events[test_event_count];
	test_event_count++;
	memset(event, 0, sizeof(*event));
	event->kind = KL_APP_WINDOW;
	event->window = (struct kl_window *)&test_window_storage;
	event->input.kind = KL_WINDOW_TEXT_PREEDIT;
	memcpy(event->input.text, text, length);
}

/* Counts a check that failed, and says which. */
static void
test_check(
	int ok,
	const char *what)
{
	/* Nothing is said of a check that holds. */
	if (ok)
		return;
	test_failures++;
	printf("check failed: %s\n", what);
}

/* Adds an action of the window to the events of the next dispatch. */
static void
test_action(
	uint32_t code)
{
	struct kl_app_event *event;

	event = &test_events[test_event_count];
	test_event_count++;
	memset(event, 0, sizeof(*event));
	event->kind = KL_APP_WINDOW;
	event->window = (struct kl_window *)&test_window_storage;
	event->input.kind = KL_WINDOW_ACTION;
	event->input.code = code;
}

/* Hands the events added to the window, as the main loop's wait does. */
static void
test_dispatch(
	struct shell_window *window)
{
	struct shell_app_news news;
	int status;

	memset(&news, 0, sizeof(news));
	test_event_next = 0U;
	status = shell_app_dispatch(NULL, 0, test_find, window, NULL, &news);
	test_check(status == 0, "dispatch");
	test_event_count = 0U;
}

/* The one window of the test. */
static struct shell_window *
test_find(
	void *context,
	struct kl_window *kui)
{
	(void)kui;
	return context;
}

/* The menu's table: only Close, Quit and Full Screen have shortcuts, and Back, Forward and Reload are the titlebar's actions. */
static void
test_table(void)
{
	struct shell_window window;
	struct shell_menu menu;
	const struct kl_menu_entry *entry;
	unsigned shortcuts;
	unsigned shared;
	size_t i;
	int error;

	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;
	error = shell_menu_open(&menu, &window, 0);
	test_check(error == 0, "menu opens");
	test_check(window.menu == &menu, "window hears the menu");

	/* The shortcuts and the shared actions, by the items' actions. */
	shortcuts = 0U;
	shared = 0U;
	for (i = 0; i < test_menu_count; i++) {
		entry = &test_menu[i];
		if (entry->keysym != 0U || entry->modifiers != 0U) {
			shortcuts++;
			if (entry->action == 0x201U)
				test_check(entry->keysym == 'w' && entry->modifiers == KL_MENU_CTRL, "Close is Ctrl+W");
			else if (entry->action == 0x202U)
				test_check(entry->keysym == 'q' && entry->modifiers == KL_MENU_CTRL, "Quit is Ctrl+Q");
			else if (entry->action == 0x205U)
				test_check(entry->keysym == 0xffc8U && entry->modifiers == 0U, "Full Screen is F11");
			else
				test_check(0, "no other item has a shortcut");
		}
		if (entry->action == 0x101U || entry->action == 0x102U || entry->action == 0x103U)
			shared++;
	}
	test_check(shortcuts == 3U, "three shortcuts");
	test_check(shared == 3U, "Back, Forward and Reload are the titlebar's actions");

	/* The check of Full Screen: told once, then only when it changes. */
	test_check(test_state_calls == 1U && test_state == 0U, "unchecked at opening");
	shell_menu_refresh(&menu, 0);
	test_check(test_state_calls == 1U, "the same state is not told again");
	shell_menu_refresh(&menu, 1);
	test_check(test_state_calls == 2U && test_state == KL_ACTION_CHECKED && test_state_action == 0x205U, "checked in full screen");
	shell_menu_refresh(&menu, 0);
	test_check(test_state_calls == 3U && test_state == 0U, "unchecked again");

	/* Closing takes the menu away. */
	test_menu_calls = 0U;
	shell_menu_close(&menu);
	test_check(test_menu_calls == 1U && test_menu_count == 0U, "menu taken away");
}

/* What is chosen goes to the menu's queue, or the titlebar's for the actions it shares. */
static void
test_routing(void)
{
	static const uint32_t items[] = { 1U, 2U, 3U, 4U, 5U, 6U };
	struct shell_window window;
	struct shell_menu menu;
	struct shell_titlebar titlebar;
	struct shell_titlebar_event event;
	uint32_t item;
	unsigned i;
	int taken;
	int error;

	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;
	error = shell_titlebar_open(&titlebar, &window);
	test_check(error == 0, "titlebar opens");
	error = shell_menu_open(&menu, &window, 0);
	test_check(error == 0, "menu opens");

	/* The menu's own items, and Back, Forward, Reload and the location from the titlebar. */
	for (i = 0; i < 6U; i++)
		test_action(0x201U + i);
	for (i = 0; i < 4U; i++)
		test_action(0x101U + i);
	test_dispatch(&window);
	for (i = 0; i < 6U; i++) {
		item = 0U;
		taken = shell_menu_take(&menu, &item);
		test_check(taken == 1 && item == items[i], "menu's item in its order");
	}
	taken = shell_menu_take(&menu, &item);
	test_check(taken == 0, "nothing more in the menu");
	for (i = 0; i < 4U; i++) {
		memset(&event, 0, sizeof(event));
		taken = shell_titlebar_take(&titlebar, &event);
		test_check(taken == 1 && event.id == 1U + i, "titlebar's control in its order");
		free(event.text);
	}
	taken = shell_titlebar_take(&titlebar, &event);
	test_check(taken == 0, "nothing more in the titlebar");

	/* A full queue keeps the oldest. */
	for (i = 0; i < 20U; i++)
		test_action(0x203U);
	test_dispatch(&window);
	for (i = 0; shell_menu_take(&menu, &item); i++)
		;
	test_check(i == 16U, "the queue holds 16");

	shell_menu_close(&menu);
}

/* A compositor without the System Menu: no menu, nothing told, and the menu's actions go nowhere. */
static void
test_without_menu(void)
{
	struct shell_window window;
	struct shell_menu menu;
	struct shell_titlebar titlebar;
	struct shell_titlebar_event event;
	int taken;
	int error;

	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;
	error = shell_titlebar_open(&titlebar, &window);
	test_check(error == 0, "titlebar opens");

	test_menu_error = ENOTSUP;
	test_state_calls = 0U;
	test_menu_calls = 0U;
	error = shell_menu_open(&menu, &window, 1);
	test_check(error == ENOTSUP && window.menu == NULL, "no menu");
	shell_menu_refresh(&menu, 0);
	shell_menu_close(&menu);
	test_check(test_state_calls == 0U && test_menu_calls == 1U, "nothing more is told");

	/* The menu's actions do not become the titlebar's. */
	test_action(0x201U);
	test_dispatch(&window);
	taken = shell_titlebar_take(&titlebar, &event);
	test_check(taken == 0, "a menu's action is not a control");
	test_menu_error = 0;
}

/*
 * The stubs: libkeiland's calls of the three files, and the parts of the shell
 * they call that the test does not use.
 */

int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	(void)window;
	test_menu_calls++;
	if (test_menu_error != 0)
		return test_menu_error;
	test_menu = entries;
	test_menu_count = count;
	return 0;
}

int
kl_window_set_action_state(
	struct kl_window *window,
	uint32_t action,
	unsigned state)
{
	(void)window;
	test_state_calls++;
	test_state_action = action;
	test_state = state;
	return 0;
}

int
kl_app_dispatch(
	struct kl_app *app,
	int timeout_ms)
{
	(void)app;
	(void)timeout_ms;
	return 0;
}

int
kl_app_take(
	struct kl_app *app,
	struct kl_app_event *event)
{
	(void)app;
	if (test_event_next >= test_event_count)
		return 0;
	*event = test_events[test_event_next];
	test_event_next++;
	return 1;
}

struct kl_app *
kl_app_open(
	const struct kl_app_options *options)
{
	(void)options;
	return NULL;
}

void
kl_app_close(
	struct kl_app *app)
{
	(void)app;
}

struct kl_window *
kl_app_window_create(
	struct kl_app *app,
	const struct kl_window_options *options)
{
	(void)app;
	(void)options;
	return NULL;
}

void
kl_window_close(
	struct kl_window *window)
{
	(void)window;
}

void
kl_window_size(
	const struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	(void)window;
	*width = 0U;
	*height = 0U;
}

unsigned
kl_window_scale(
	const struct kl_window *window)
{
	(void)window;
	return KL_SCALE_BASE;
}

int
kl_window_follow_scale(
	struct kl_window *window)
{
	(void)window;
	return 0;
}

void
kl_window_set_title(
	struct kl_window *window,
	const char *title)
{
	(void)window;
	(void)title;
}

uint64_t
kl_clock_us(void)
{
	return 0U;
}

int
kl_window_set_controls(
	struct kl_window *window,
	const struct kl_control_entry *entries,
	size_t count)
{
	(void)window;
	(void)entries;
	(void)count;
	return 0;
}

int
kl_window_set_control_parts(
	struct kl_window *window,
	uint32_t id,
	const char *const *parts,
	size_t count)
{
	(void)window;
	(void)id;
	(void)parts;
	(void)count;
	return 0;
}

int
kl_window_set_control_text(
	struct kl_window *window,
	uint32_t id,
	const char *text,
	const char *placeholder)
{
	(void)window;
	(void)id;
	(void)placeholder;

	/* libkeiland refuses a text longer than the field takes, and the field keeps what it had. */
	if (strlen(text) > test_text_most)
		return E2BIG;
	(void)snprintf(test_text_shown, sizeof(test_text_shown), "%s", text);
	return 0;
}

const char *
kl_window_preedit_text(
	const struct kl_window *window,
	const struct kl_window_event *input)
{
	(void)window;
	if (test_composed_whole != NULL)
		return test_composed_whole;
	return input->text;
}

const char *
kl_window_control_text(
	const struct kl_window *window,
	const struct kl_window_event *input)
{
	(void)window;
	if (test_text_done != NULL)
		return test_text_done;
	return input->text;
}

int
kl_window_set_control_value(
	struct kl_window *window,
	uint32_t id,
	unsigned value)
{
	(void)window;
	(void)id;
	(void)value;
	return 0;
}

int
kl_window_focus_control_mode(
	struct kl_window *window,
	uint32_t id,
	unsigned mode)
{
	(void)window;
	(void)id;
	(void)mode;
	return 0;
}

const char *
shell_log_url(
	char *room,
	const char *url)
{
	(void)room;
	return url;
}

void
shell_latency_take(
	struct shell_latency *latency)
{
	(void)latency;
}

void
shell_render_ack(
	struct shell_render *render)
{
	(void)render;
}

void
shell_video_caps(
	struct shell_video *video)
{
	(void)video;
}

void
shell_clipboard_paste(
	struct shell_clipboard *clipboard,
	struct kl_window *window,
	int32_t number,
	int code)
{
	(void)clipboard;
	(void)window;
	(void)number;
	(void)code;
}

/*
 * A URL longer than the field takes is shown cut with an ellipsis, not left
 * as the URL before it, and ending the editing of the cut text opens
 * nothing; a URL the field takes is shown whole and opens.
 */
static void
test_long_url(void)
{
	static char url[9000];
	static char cut[8192];
	struct shell_window window;
	struct shell_titlebar titlebar;
	size_t length;
	size_t index;
	int error;

	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;
	error = shell_titlebar_open(&titlebar, &window);
	test_check(error == 0, "long url: titlebar opens");

	/* A URL of 3000 bytes goes to the field whole, and Enter on it opens it. */
	memcpy(url, "https://a.example/", 18U);
	memset(url + 18, 'a', 3000U - 18U);
	url[3000] = '\0';
	error = shell_titlebar_show(&titlebar, 0, 0, url);
	test_check(error == 0 && strcmp(test_text_shown, url) == 0, "long url: whole");
	test_check(test_field_done(&titlebar, url) == 1, "long url: the whole one opens");

	/* An older compositor's field: the URL cut to 1023 bytes with an ellipsis, which opens nothing. */
	test_text_most = 1023U;
	(void)shell_titlebar_show(&titlebar, 0, 0, "https://before.example/");
	error = shell_titlebar_show(&titlebar, 0, 0, url);
	length = strlen(test_text_shown);
	test_check(error == 0 && length == 1023U && strncmp(test_text_shown, url, 1020U) == 0, "older: cut to 1023");
	test_check(strcmp(test_text_shown + 1020, "\xe2\x80\xa6") == 0, "older: ends with an ellipsis");
	(void)snprintf(cut, sizeof(cut), "%s", test_text_shown);
	test_check(test_field_done(&titlebar, cut) == 0, "older: the cut text opens nothing");
	test_check(test_field_done(&titlebar, "https://typed.example/") == 1, "older: a typed text opens");

	/* A URL longer than the longest field, of characters of three bytes: cut between characters. */
	test_text_most = 8191U;
	memcpy(url, "https://a.example/", 18U);
	for (index = 18U; index + 3U < sizeof(url); index += 3U)
		memcpy(url + index, "\xe3\x81\x82", 3U);
	url[index] = '\0';
	error = shell_titlebar_show(&titlebar, 0, 0, url);
	length = strlen(test_text_shown);
	test_check(error == 0 && length <= 8191U && length >= 8189U, "longest: cut to the field");
	test_check((length - 3U - 18U) % 3U == 0U && strcmp(test_text_shown + length - 3U, "\xe2\x80\xa6") == 0, "longest: cut between characters");
	(void)snprintf(cut, sizeof(cut), "%s", test_text_shown);
	test_check(test_field_done(&titlebar, cut) == 0, "longest: the cut text opens nothing");

	/* A short URL after it is shown whole, and the text of the cut one is forgotten. */
	error = shell_titlebar_show(&titlebar, 0, 0, "https://b.example/");
	test_check(error == 0 && strcmp(test_text_shown, "https://b.example/") == 0 && titlebar.cut == NULL, "short after long");
	test_check(test_field_done(&titlebar, "https://b.example/") == 1, "short after long: opens");

	shell_titlebar_close(&titlebar);
}

/* Ends the field's editing with a text, and tells whether the shell got it (and takes it). */
static int
test_field_done(
	struct shell_titlebar *titlebar,
	const char *text)
{
	struct kl_window_event input;
	struct shell_titlebar_event event;
	int taken;
	int same;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_CONTROL_DONE;
	input.id = SHELL_CONTROL_LOCATION;
	input.code = KL_TEXT_SUBMITTED;
	test_text_done = text;
	shell_titlebar_post(titlebar, &input);
	test_text_done = NULL;
	taken = shell_titlebar_take(titlebar, &event);
	if (!taken)
		return 0;
	same = strcmp(event.text, text) == 0;
	free(event.text);
	return same;
}
