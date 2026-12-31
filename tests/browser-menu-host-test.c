/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's menu on the host: shell/menu.c's table, its queue and the
 * check of Full Screen, the menu over the page, and shell/window.c's routing of what is chosen to
 * the menu's queue or the titlebar's (shell/titlebar.c), what the
 * location's field is given for a long URL, and how a text typed into it and
 * left there is kept for its tab (the words typed have a mark, which
 * browser-menu-host-test.sh looks for in what the test writes).  libkeiland and the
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

/* How many of the menu's actions, from SHELL_MENU_ACTION up, have their states kept, and what one never told holds. */
#define TEST_ACTIONS	32U
#define TEST_UNTOLD	0xffU

/* A text typed into the location's field; its first word is the mark no line may hold. */
#define TEST_TYPED	"zqsecret words"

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
static unsigned test_states[TEST_ACTIONS];

/* The menu over the page as it was asked for last (its rows copied), and the error kl_window_popup_menu answers with. */
#define TEST_ROWS	16U
static struct kl_menu_entry test_popup_rows[TEST_ROWS];
static const struct kl_menu_entry *test_popup;
static size_t test_popup_count;
static int test_popup_x;
static int test_popup_y;
static int test_popup_error;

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
static int test_field_end(struct shell_titlebar *titlebar, const char *text, uint32_t how, struct shell_titlebar_event *event);
static void test_post(struct shell_titlebar *titlebar, unsigned kind, uint32_t code);
static void test_typed(void);
static void test_typed_field(void);
static void test_typed_queue(void);
static void test_typed_tabs(void);
static void test_composed(void);
static void test_compose_event(const char *text);
static void test_context(void);
static void test_context_link(void);
static void test_link_rows(struct shell_menu *menu, const char *what, const char *link, const char *page, int open, int copy);
static void test_context_forget(void);
static void test_zoom_steps(void);
static unsigned test_context_state(uint32_t item);

int
main(void)
{
	/* The table, the routing, and a compositor without the System Menu. */
	test_table();
	test_routing();
	test_without_menu();
	test_long_url();
	test_composed();
	test_typed();
	test_typed_field();
	test_typed_queue();
	test_typed_tabs();
	test_context();
	test_context_link();
	test_zoom_steps();

	/* Succeeded or failed, as the last line. */
	if (test_failures != 0U) {
		printf("FAIL (%u checks)\n", test_failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* The menu over the page: its rows and place, the edits that cannot be done greyed, and what is chosen queued. */
static void
test_context(void)
{
	static const char *const labels[] = { "Cut", "Copy", "Paste", "", "Select All" };
	static const uint32_t actions[] = {
		SHELL_MENU_CONTEXT_CUT,
		SHELL_MENU_CONTEXT_COPY,
		SHELL_MENU_CONTEXT_PASTE,
		0U,
		SHELL_MENU_CONTEXT_ALL
	};
	struct shell_window window;
	struct shell_menu menu;
	uint32_t action;
	uint32_t item;
	unsigned i;
	int taken;
	int error;

	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;
	error = shell_menu_open(&menu, &window, 0);
	test_check(error == 0, "menu opens");

	/* With every edit possible: five rows at the point asked for. */
	test_context_forget();
	error = shell_menu_context(&menu, BROWSER_EDIT_COPY | BROWSER_EDIT_CUT | BROWSER_EDIT_PASTE | BROWSER_EDIT_SELECT_ALL, NULL, NULL, 30, 40);
	test_check(error == 0, "context: shown");
	test_check(test_popup_count == 5U, "context: five rows");
	test_check(test_popup_x == 30 && test_popup_y == 40, "context: at the point");
	for (i = 0U; i < 5U && test_popup_count == 5U; i++) {
		test_check(strcmp(test_popup[i].label, labels[i]) == 0, "context: the rows in order");
		action = actions[i] == 0U ? 0U : SHELL_MENU_ACTION + actions[i];
		test_check(test_popup[i].action == action, "context: the row's action");
		test_check(test_popup[i].parent == KL_MENU_ROOT, "context: a top-level row");
		test_check(test_popup[i].type == (actions[i] == 0U ? KL_MENU_ITEM_SEPARATOR : KL_MENU_ITEM_NORMAL), "context: the row's kind");
	}

	/* And none of the four greyed. */
	test_check(test_context_state(SHELL_MENU_CONTEXT_CUT) == 0U, "context: Cut enabled");
	test_check(test_context_state(SHELL_MENU_CONTEXT_COPY) == 0U, "context: Copy enabled");
	test_check(test_context_state(SHELL_MENU_CONTEXT_PASTE) == 0U, "context: Paste enabled");
	test_check(test_context_state(SHELL_MENU_CONTEXT_ALL) == 0U, "context: Select All enabled");

	/* What cannot be done now is greyed, and the window menu's Copy and Paste are left alone. */
	test_context_forget();
	error = shell_menu_context(&menu, BROWSER_EDIT_COPY | BROWSER_EDIT_SELECT_ALL, NULL, NULL, 0, 0);
	test_check(error == 0, "context: shown again");
	test_check(test_context_state(SHELL_MENU_CONTEXT_CUT) == KL_ACTION_DISABLED, "context: Cut greyed");
	test_check(test_context_state(SHELL_MENU_CONTEXT_COPY) == 0U, "context: Copy left enabled");
	test_check(test_context_state(SHELL_MENU_CONTEXT_PASTE) == KL_ACTION_DISABLED, "context: Paste greyed");
	test_check(test_context_state(SHELL_MENU_CONTEXT_ALL) == 0U, "context: Select All left enabled");
	test_check(test_context_state(SHELL_MENU_COPY) == TEST_UNTOLD, "context: the window menu's Copy not told");
	test_check(test_context_state(SHELL_MENU_PASTE) == TEST_UNTOLD, "context: the window menu's Paste not told");

	/* A compositor without context menus: its error comes back. */
	test_popup_error = ENOTSUP;
	error = shell_menu_context(&menu, 0U, NULL, NULL, 0, 0);
	test_check(error == ENOTSUP, "context: none without the compositor's");
	test_popup_error = 0;

	/* What is chosen waits in the menu's queue. */
	test_action(SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_COPY);
	test_dispatch(&window);
	item = 0U;
	taken = shell_menu_take(&menu, &item);
	test_check(taken == 1 && item == SHELL_MENU_CONTEXT_COPY, "context: the choice is queued");

	shell_menu_close(&menu);
}

/* The menu over the page on a link: the rows it adds above the others, by the link's scheme and the page's. */
static void
test_context_link(void)
{
	struct shell_window window;
	struct shell_menu menu;
	uint32_t item;
	int taken;
	int error;

	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;
	error = shell_menu_open(&menu, &window, 0);
	test_check(error == 0, "menu opens");

	/* A web page's and a file's link open in a new tab and are copied. */
	test_link_rows(&menu, "link: http", "http://a.example/x", "http://a.example/", 1, 1);
	test_link_rows(&menu, "link: https", "https://a.example/x", "http://a.example/", 1, 1);
	test_link_rows(&menu, "link: file on a file", "file:///home/x.html", "file:///home/page.html", 1, 1);
	test_link_rows(&menu, "link: file on a file's path", "file:///home/x.html", "/home/page.html", 1, 1);
	test_link_rows(&menu, "link: http on a file", "http://a.example/x", "file:///home/page.html", 1, 1);
	test_link_rows(&menu, "link: http, the page unknown", "http://a.example/x", NULL, 1, 1);

	/* A web page does not open a file, and links of other schemes are only copied. */
	test_link_rows(&menu, "link: file on http", "file:///etc/passwd", "http://a.example/", 0, 1);
	test_link_rows(&menu, "link: file, the page unknown", "file:///etc/passwd", NULL, 0, 1);
	test_link_rows(&menu, "link: javascript", "javascript:void(0)", "http://a.example/", 0, 1);
	test_link_rows(&menu, "link: mailto", "mailto:someone@a.example", "http://a.example/", 0, 1);
	test_link_rows(&menu, "link: data", "data:text/plain,x", "http://a.example/", 0, 1);
	test_link_rows(&menu, "link: blob", "blob:http://a.example/1", "http://a.example/", 0, 1);

	/* Away from a link the menu is the edits' alone. */
	test_link_rows(&menu, "link: none", NULL, "http://a.example/", 0, 0);

	/* What is chosen waits in the menu's queue. */
	test_action(SHELL_MENU_ACTION + SHELL_MENU_LINK_OPEN);
	test_dispatch(&window);
	item = 0U;
	taken = shell_menu_take(&menu, &item);
	test_check(taken == 1 && item == SHELL_MENU_LINK_OPEN, "link: the choice to open is queued");

	shell_menu_close(&menu);
}

/* Shows the menu over the page for one link and checks its rows: open and copy say which of the link's rows are there. */
static void
test_link_rows(
	struct shell_menu *menu,
	const char *what,
	const char *link,
	const char *page,
	int open,
	int copy)
{
	const char *labels[8];
	uint32_t actions[8];
	size_t count;
	size_t i;
	int error;
	int as_wanted;

	/* The rows wanted, in order. */
	count = 0U;
	if (open) {
		labels[count] = "Open Link in New Tab";
		actions[count] = SHELL_MENU_ACTION + SHELL_MENU_LINK_OPEN;
		count++;
	}
	if (copy) {
		labels[count] = "Copy Link";
		actions[count] = SHELL_MENU_ACTION + SHELL_MENU_LINK_COPY;
		count++;
		labels[count] = "";
		actions[count] = 0U;
		count++;
	}
	labels[count] = "Cut";
	actions[count++] = SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_CUT;
	labels[count] = "Copy";
	actions[count++] = SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_COPY;
	labels[count] = "Paste";
	actions[count++] = SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_PASTE;
	labels[count] = "";
	actions[count++] = 0U;
	labels[count] = "Select All";
	actions[count++] = SHELL_MENU_ACTION + SHELL_MENU_CONTEXT_ALL;

	/* The menu shown, with each row's label, action, kind and an id of its own. */
	test_context_forget();
	error = shell_menu_context(menu, 0U, link, page, 5, 6);
	as_wanted = error == 0 && test_popup_count == count;
	for (i = 0U; as_wanted && i < count; i++) {
		as_wanted = strcmp(test_popup[i].label, labels[i]) == 0 && test_popup[i].action == actions[i] &&
		    test_popup[i].type == (actions[i] == 0U ? KL_MENU_ITEM_SEPARATOR : KL_MENU_ITEM_NORMAL) &&
		    test_popup[i].parent == KL_MENU_ROOT && test_popup[i].id == (uint32_t)i + 1U;
	}
	test_check(as_wanted, what);
}

/* Forgets the states told and the menu over the page asked for. */
static void
test_context_forget(void)
{
	unsigned index;

	for (index = 0U; index < TEST_ACTIONS; index++)
		test_states[index] = TEST_UNTOLD;
	test_popup = NULL;
	test_popup_count = 0U;
	test_popup_x = -1;
	test_popup_y = -1;
}

/* The state one item of the menu was told last (TEST_UNTOLD: none). */
static unsigned
test_context_state(
	uint32_t item)
{
	/* An item past those kept was never told. */
	if (item >= TEST_ACTIONS)
		return TEST_UNTOLD;

	/* Succeeded: the state kept. */
	return test_states[item];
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
	status = shell_app_dispatch(NULL, 0, test_find, NULL, window, NULL, &news);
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

/* The menu's table: only New Tab, Reopen Closed Tab, Close, Quit and Full Screen have shortcuts, and Back, Forward and Reload are the titlebar's actions. */
static void
test_table(void)
{
	struct shell_window window;
	struct shell_menu menu;
	const struct kl_menu_entry *entry;
	unsigned shortcuts;
	unsigned shared;
	unsigned zooms;
	static const struct kl_menu_entry context_rows[] = {
		{ 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "No bookmarks here", SHELL_BAR_ACTION, KL_MENU_ROLE_NONE, 0U, 0U }
	};
	unsigned bookmarks;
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
			else if (entry->action == 0x20bU)
				test_check(entry->keysym == 't' && entry->modifiers == KL_MENU_CTRL, "New Tab is Ctrl+T");
			else if (entry->action == 0x20cU)
				test_check(entry->keysym == 't' && entry->modifiers == (KL_MENU_CTRL | KL_MENU_SHIFT), "Reopen Closed Tab is Ctrl+Shift+T");
			else if (entry->action == 0x205U)
				test_check(entry->keysym == 0xffc8U && entry->modifiers == 0U, "Full Screen is F11");
			else
				test_check(0, "no other item has a shortcut");
		}
		if (entry->action == 0x101U || entry->action == 0x102U || entry->action == 0x103U)
			shared++;
	}
	test_check(shortcuts == 5U, "five shortcuts");
	test_check(shared == 3U, "Back, Forward and Reload are the titlebar's actions");

	/* View's zoom items, which have no shortcut: the keys are the page's first. */
	zooms = 0U;
	for (i = 0; i < test_menu_count; i++) {
		entry = &test_menu[i];
		if (entry->action == 0x20dU && strcmp(entry->label, "Zoom In") == 0)
			zooms++;
		if (entry->action == 0x20eU && strcmp(entry->label, "Zoom Out") == 0)
			zooms++;
		if (entry->action == 0x20fU && strcmp(entry->label, "Actual Size") == 0)
			zooms++;
	}
	test_check(zooms == 3U, "Zoom In, Zoom Out and Actual Size");

	/* The Bookmarks menu's two items, which have no shortcut: Control with D is the page's first. */
	bookmarks = 0U;
	for (i = 0; i < test_menu_count; i++) {
		entry = &test_menu[i];
		if (entry->action == 0x215U && strcmp(entry->label, "Add This Page") == 0 && entry->keysym == 0U)
			bookmarks++;
		if (entry->action == 0x216U && strcmp(entry->label, "Show Bookmarks") == 0 && entry->keysym == 0U)
			bookmarks++;
	}
	test_check(bookmarks == 2U, "Add This Page and Show Bookmarks");
	bookmarks = 0U;
	for (i = 0; i < test_menu_count; i++) {
		entry = &test_menu[i];
		if (entry->action == 0x217U && strcmp(entry->label, "Show Bookmarks Bar") == 0 && entry->type == KL_MENU_ITEM_CHECKBOX &&
		    entry->keysym == 0U)
			bookmarks++;
	}
	test_check(bookmarks == 1U, "Show Bookmarks Bar, a check, with no shortcut");

	/* The checks of Full Screen and of the bar: told once, then only when one changes. */
	test_check(test_state_calls == 2U && test_states[5] == 0U && test_states[23] == 0U, "both unchecked at opening");
	shell_menu_refresh(&menu, 0, 0);
	test_check(test_state_calls == 2U, "the same state is not told again");
	shell_menu_refresh(&menu, 1, 0);
	test_check(test_state_calls == 4U && test_states[5] == KL_ACTION_CHECKED && test_states[23] == 0U, "checked in full screen");
	shell_menu_refresh(&menu, 0, 1);
	test_check(test_state_calls == 6U && test_states[5] == 0U && test_states[23] == KL_ACTION_CHECKED, "the bar checked, the screen not");
	shell_menu_refresh(&menu, 0, 1);
	test_check(test_state_calls == 6U, "not told again");

	/* A menu of the bar: the empty folder's row greyed, the rows at the point. */
	error = shell_menu_bar(&menu, context_rows, 1U, 40, 66);
	test_check(error == 0 && test_state_action == SHELL_BAR_ACTION && test_state == KL_ACTION_DISABLED && test_popup_count == 1U &&
	    test_popup_x == 40 && test_popup_y == 66, "the bar's menu at its point");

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
	static const struct kl_menu_entry context_rows[] = {
		{ 1U, KL_MENU_ROOT, KL_MENU_ITEM_NORMAL, "No bookmarks here", SHELL_BAR_ACTION, KL_MENU_ROLE_NONE, 0U, 0U }
	};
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
	shell_menu_refresh(&menu, 0, 1);
	error = shell_menu_bar(&menu, context_rows, 1U, 0, 0);
	test_check(error == ENOTSUP, "no menu of the bar either");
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
	if (action >= SHELL_MENU_ACTION && action - SHELL_MENU_ACTION < TEST_ACTIONS)
		test_states[action - SHELL_MENU_ACTION] = state;
	return 0;
}

int
kl_window_popup_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count,
	int x,
	int y)
{
	(void)window;
	if (test_popup_error != 0)
		return test_popup_error;
	memset(test_popup_rows, 0, sizeof(test_popup_rows));
	if (count <= TEST_ROWS)
		memcpy(test_popup_rows, entries, count * sizeof(*entries));
	test_popup = test_popup_rows;
	test_popup_count = count;
	test_popup_x = x;
	test_popup_y = y;
	return 0;
}

int
kl_window_accept_drops(
	struct kl_window *window,
	unsigned types)
{
	(void)window;
	(void)types;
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
	error = shell_titlebar_show(&titlebar, 0, 0, url, NULL);
	test_check(error == 0 && strcmp(test_text_shown, url) == 0, "long url: whole");
	test_check(test_field_done(&titlebar, url) == 1, "long url: the whole one opens");

	/* An older compositor's field: the URL cut to 1023 bytes with an ellipsis, which opens nothing. */
	test_text_most = 1023U;
	(void)shell_titlebar_show(&titlebar, 0, 0, "https://before.example/", NULL);
	error = shell_titlebar_show(&titlebar, 0, 0, url, NULL);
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
	error = shell_titlebar_show(&titlebar, 0, 0, url, NULL);
	length = strlen(test_text_shown);
	test_check(error == 0 && length <= 8191U && length >= 8189U, "longest: cut to the field");
	test_check((length - 3U - 18U) % 3U == 0U && strcmp(test_text_shown + length - 3U, "\xe2\x80\xa6") == 0, "longest: cut between characters");
	(void)snprintf(cut, sizeof(cut), "%s", test_text_shown);
	test_check(test_field_done(&titlebar, cut) == 0, "longest: the cut text opens nothing");

	/* A short URL after it is shown whole, and the text of the cut one is forgotten. */
	error = shell_titlebar_show(&titlebar, 0, 0, "https://b.example/", NULL);
	test_check(error == 0 && strcmp(test_text_shown, "https://b.example/") == 0 && titlebar.cut == NULL, "short after long");
	test_check(test_field_done(&titlebar, "https://b.example/") == 1, "short after long: opens");

	shell_titlebar_close(&titlebar);
}

/* Ends the field's editing with Enter and a text, and tells whether the shell got it to open (and takes it). */
static int
test_field_done(
	struct shell_titlebar *titlebar,
	const char *text)
{
	struct shell_titlebar_event event;
	int taken;
	int same;

	taken = test_field_end(titlebar, text, KL_TEXT_SUBMITTED, &event);
	if (!taken)
		return 0;
	same = strcmp(event.text, text) == 0 && event.detail == KL_TEXT_SUBMITTED;
	free(event.text);
	return same;
}

/* Ends the field's editing with a text in a way, and takes what was queued (1, its text the caller's to free). */
static int
test_field_end(
	struct shell_titlebar *titlebar,
	const char *text,
	uint32_t how,
	struct shell_titlebar_event *event)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_CONTROL_DONE;
	input.id = SHELL_CONTROL_LOCATION;
	input.code = how;
	test_text_done = text;
	shell_titlebar_post(titlebar, &input);
	test_text_done = NULL;
	return shell_titlebar_take(titlebar, event);
}

/* Posts one input of the titlebar's: a change or an end of the field's text, or a control's action. */
static void
test_post(
	struct shell_titlebar *titlebar,
	unsigned kind,
	uint32_t code)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = kind;
	input.id = SHELL_CONTROL_LOCATION;
	input.code = code;
	if (kind != KL_WINDOW_ACTION)
		memcpy(input.text, TEST_TYPED, sizeof(TEST_TYPED));
	shell_titlebar_post(titlebar, &input);
}

/* What is typed and left is held over its location until another is shown; the URL the field shows is not held. */
static void
test_typed(void)
{
	static const char page[] = "https://a.example/";
	static const char file[] = "/home/u/x.html";
	struct shell_typed typed;
	const char *shown;
	int changed;

	memset(&typed, 0, sizeof(typed));

	/* Left there: held and shown; Esc or Enter drops it. */
	changed = shell_typed_keep(&typed, page, TEST_TYPED);
	shown = shell_typed_shown(&typed, page);
	test_check(changed == 1 && shown != NULL && strcmp(shown, TEST_TYPED) == 0, "typed: held");
	changed = shell_typed_keep(&typed, page, NULL);
	shown = shell_typed_shown(&typed, page);
	test_check(changed == 1 && shown == NULL, "typed: dropped");
	changed = shell_typed_keep(&typed, page, NULL);
	test_check(changed == 0, "typed: nothing to drop");

	/* Another location shown drops it for good. */
	(void)shell_typed_keep(&typed, page, TEST_TYPED);
	shown = shell_typed_shown(&typed, "https://b.example/");
	test_check(shown == NULL && typed.text == NULL && typed.location == NULL, "typed: another location");
	shown = shell_typed_shown(&typed, page);
	test_check(shown == NULL, "typed: not back with the location");

	/* The URL itself is not held, and takes the place of what was. */
	changed = shell_typed_keep(&typed, page, page);
	test_check(changed == 0 && typed.text == NULL, "typed: the URL is not held");
	(void)shell_typed_keep(&typed, page, TEST_TYPED);
	changed = shell_typed_keep(&typed, page, page);
	test_check(changed == 1 && typed.text == NULL, "typed: the URL typed back");

	/* A field left empty is held empty. */
	changed = shell_typed_keep(&typed, page, "");
	shown = shell_typed_shown(&typed, page);
	test_check(changed == 1 && shown != NULL && shown[0] == '\0', "typed: left empty");

	/* A file's page is compared with the URL the field shows, not with its path. */
	changed = shell_typed_keep(&typed, file, "file:///home/u/x.html");
	test_check(changed == 1 && typed.text == NULL, "typed: a file's URL is not held");
	changed = shell_typed_keep(&typed, file, file);
	test_check(changed == 1 && typed.text != NULL && strcmp(typed.text, file) == 0, "typed: a path typed over a file's URL");

	/* A page with no location yet shows an empty field. */
	shell_typed_drop(&typed);
	changed = shell_typed_keep(&typed, "", "");
	test_check(changed == 0 && typed.text == NULL, "typed: nothing over no location");
	changed = shell_typed_keep(&typed, "", TEST_TYPED);
	shown = shell_typed_shown(&typed, "");
	test_check(changed == 1 && shown != NULL && strcmp(shown, TEST_TYPED) == 0, "typed: over no location");

	shell_typed_drop(&typed);
}

/* The field is given what is held in the URL's place; a cut URL changed is held, and one left as shown is given up. */
static void
test_typed_field(void)
{
	static const char page[] = "https://a.example/";
	static char url[3000];
	static char changed_cut[8192];
	struct shell_window window;
	struct shell_titlebar titlebar;
	struct shell_titlebar_event event;
	struct shell_typed typed;
	const char *shown;
	int error;
	int taken;
	int changed;

	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;
	error = shell_titlebar_open(&titlebar, &window);
	test_check(error == 0, "typed field: titlebar opens");
	memset(&typed, 0, sizeof(typed));

	/* What is held stands in the field; with nothing held, the URL does. */
	(void)shell_typed_keep(&typed, page, TEST_TYPED);
	shown = shell_typed_shown(&typed, page);
	error = shell_titlebar_show(&titlebar, 0, 0, page, shown);
	test_check(error == 0 && strcmp(test_text_shown, TEST_TYPED) == 0, "typed field: the held text");
	(void)shell_typed_keep(&typed, page, "");
	shown = shell_typed_shown(&typed, page);
	error = shell_titlebar_show(&titlebar, 0, 0, page, shown);
	test_check(error == 0 && test_text_shown[0] == '\0', "typed field: empty");
	(void)shell_typed_keep(&typed, page, NULL);
	shown = shell_typed_shown(&typed, page);
	error = shell_titlebar_show(&titlebar, 0, 0, page, shown);
	test_check(error == 0 && strcmp(test_text_shown, page) == 0, "typed field: the URL again");

	/* A long URL shown cut: left or entered as shown, its end is one given up. */
	test_text_most = 1023U;
	memcpy(url, "https://a.example/", 18U);
	memset(url + 18, 'a', sizeof(url) - 19U);
	url[sizeof(url) - 1U] = '\0';
	error = shell_titlebar_show(&titlebar, 0, 0, url, NULL);
	test_check(error == 0 && titlebar.cut != NULL, "typed field: cut");
	(void)snprintf(changed_cut, sizeof(changed_cut), "%s", test_text_shown);
	taken = test_field_end(&titlebar, changed_cut, KL_TEXT_LEFT, &event);
	test_check(taken == 1 && event.kind == SHELL_TITLEBAR_DONE && event.detail == KL_TEXT_CANCELLED, "typed field: the cut text left");
	if (taken == 1)
		free(event.text);
	taken = test_field_end(&titlebar, changed_cut, KL_TEXT_SUBMITTED, &event);
	test_check(taken == 1 && event.detail == KL_TEXT_CANCELLED, "typed field: the cut text entered");
	if (taken == 1)
		free(event.text);

	/* Changed, it is left as typed, the ellipsis with it, and held. */
	changed_cut[0] = 'H';
	taken = test_field_end(&titlebar, changed_cut, KL_TEXT_LEFT, &event);
	test_check(taken == 1 && event.detail == KL_TEXT_LEFT && strcmp(event.text, changed_cut) == 0, "typed field: a changed cut text");
	if (taken == 1) {
		changed = shell_typed_keep(&typed, url, event.text);
		shown = shell_typed_shown(&typed, url);
		test_check(changed == 1 && shown != NULL && strcmp(shown, changed_cut) == 0, "typed field: a changed cut text held");
		free(event.text);
	}

	test_text_most = 8191U;
	shell_typed_drop(&typed);
	shell_titlebar_close(&titlebar);
}

/* A change of the field's text is queued once, and the field's events are taken before a control chosen after them. */
static void
test_typed_queue(void)
{
	struct shell_window window;
	struct shell_titlebar titlebar;
	struct shell_titlebar_event event;
	struct kl_app_event *input;
	unsigned index;
	int taken;
	int error;

	memset(&window, 0, sizeof(window));
	window.kui = (struct kl_window *)&test_window_storage;
	error = shell_titlebar_open(&titlebar, &window);
	test_check(error == 0, "typed queue: titlebar opens");

	/* The window hands a change of the field's text to the titlebar. */
	input = &test_events[test_event_count];
	test_event_count++;
	memset(input, 0, sizeof(*input));
	input->kind = KL_APP_WINDOW;
	input->window = (struct kl_window *)&test_window_storage;
	input->input.kind = KL_WINDOW_CONTROL_TEXT;
	input->input.id = SHELL_CONTROL_LOCATION;
	memcpy(input->input.text, TEST_TYPED, sizeof(TEST_TYPED));
	test_dispatch(&window);
	taken = shell_titlebar_take_field(&titlebar, &event);
	test_check(taken == 1 && event.kind == SHELL_TITLEBAR_TYPED && event.id == SHELL_CONTROL_LOCATION && event.text[0] == '\0', "typed queue: a change, with no text");
	if (taken == 1)
		free(event.text);

	/* Many keys leave room for the editing's end. */
	for (index = 0U; index < 40U; index++)
		test_post(&titlebar, KL_WINDOW_CONTROL_TEXT, 0U);
	test_post(&titlebar, KL_WINDOW_CONTROL_DONE, KL_TEXT_LEFT);
	test_check(titlebar.event_count == 2U, "typed queue: one change and the end");
	taken = shell_titlebar_take_field(&titlebar, &event);
	test_check(taken == 1 && event.kind == SHELL_TITLEBAR_TYPED, "typed queue: the change first");
	if (taken == 1)
		free(event.text);
	taken = shell_titlebar_take_field(&titlebar, &event);
	test_check(taken == 1 && event.kind == SHELL_TITLEBAR_DONE && event.detail == KL_TEXT_LEFT && strcmp(event.text, TEST_TYPED) == 0, "typed queue: then the end");
	if (taken == 1)
		free(event.text);
	taken = shell_titlebar_take_field(&titlebar, &event);
	test_check(taken == 0, "typed queue: nothing more");

	/* An end before a control is taken as the field's, and the control waits. */
	test_post(&titlebar, KL_WINDOW_CONTROL_DONE, KL_TEXT_LEFT);
	test_post(&titlebar, KL_WINDOW_ACTION, SHELL_TITLEBAR_ACTION + SHELL_CONTROL_BACK);
	taken = shell_titlebar_take_field(&titlebar, &event);
	test_check(taken == 1 && event.kind == SHELL_TITLEBAR_DONE, "typed queue: the end before a control");
	if (taken == 1)
		free(event.text);
	taken = shell_titlebar_take_field(&titlebar, &event);
	test_check(taken == 0, "typed queue: the control waits");
	taken = shell_titlebar_take(&titlebar, &event);
	test_check(taken == 1 && event.kind == SHELL_TITLEBAR_ACTIVATED, "typed queue: the control");
	if (taken == 1)
		free(event.text);

	/* A control chosen first is not passed. */
	test_post(&titlebar, KL_WINDOW_ACTION, SHELL_TITLEBAR_ACTION + SHELL_CONTROL_BACK);
	test_post(&titlebar, KL_WINDOW_CONTROL_DONE, KL_TEXT_LEFT);
	taken = shell_titlebar_take_field(&titlebar, &event);
	test_check(taken == 0, "typed queue: a control first is not passed");

	/* What was not taken is freed with the titlebar. */
	shell_titlebar_close(&titlebar);
}

/* The editing's end belongs to the tab its text first changed on, and to none once that tab closed. */
static void
test_typed_tabs(void)
{
	static char first_storage;
	static char second_storage;
	struct shell_titlebar titlebar;
	struct shell_tab *first;
	struct shell_tab *second;
	struct shell_tab *ended;

	memset(&titlebar, 0, sizeof(titlebar));
	first = (struct shell_tab *)&first_storage;
	second = (struct shell_tab *)&second_storage;

	/* Another tab came to the front before the end: it is still the first's. */
	shell_titlebar_typing(&titlebar, first);
	shell_titlebar_typing(&titlebar, second);
	ended = shell_titlebar_typing_end(&titlebar, second);
	test_check(ended == first, "typed tabs: the tab it began on");
	ended = shell_titlebar_typing_end(&titlebar, second);
	test_check(ended == second, "typed tabs: no change, the tab in front");

	/* A tab closed while its text waits gives it to no other. */
	shell_titlebar_typing(&titlebar, first);
	shell_titlebar_tab_gone(&titlebar, second);
	shell_titlebar_tab_gone(&titlebar, first);
	ended = shell_titlebar_typing_end(&titlebar, second);
	test_check(ended == NULL, "typed tabs: the tab closed");
}

/* The steps of the page's zoom: up, down, back to the page's own size, and the ends. */
static void
test_zoom_steps(void)
{
	static const unsigned steps[] = { 50U, 67U, 75U, 80U, 90U, 100U, 110U, 125U, 150U, 175U, 200U, 250U, 300U };
	size_t i;
	int up;
	int down;

	/* Each step from the one below and from the one above. */
	up = 1;
	down = 1;
	for (i = 0; i + 1U < sizeof(steps) / sizeof(steps[0]); i++) {
		if (shell_zoom_next(steps[i], 1) != steps[i + 1U])
			up = 0;
		if (shell_zoom_next(steps[i + 1U], -1) != steps[i])
			down = 0;
	}
	test_check(up, "zoom in goes through the steps");
	test_check(down, "zoom out goes through the steps");

	/* The ends, and the page's own size. */
	test_check(shell_zoom_next(300U, 1) == 300U, "300 is the most");
	test_check(shell_zoom_next(50U, -1) == 50U, "50 is the least");
	test_check(shell_zoom_next(175U, 0) == 100U, "0 is the page's own size");
}
