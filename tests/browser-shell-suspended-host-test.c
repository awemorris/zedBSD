/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A window out of sight on the host: the browser shell's shell.c (taken
 * whole, so that its tab switch and its input are the ones of the program)
 * with its window.c.  The test hands the window the compositor's
 * KL_WINDOW_SUSPENDED input through shell_app_dispatch, switches tabs, and
 * records every call of browser_view_set_visible, view by view: a view's
 * trace is '1' for a call that shows it and '0' for one that hides it.
 * Built and run by browser-shell-suspended-host-test.sh.
 */

#include "userland/desktop/browser/shell/shell.c"

/* How many calls one view's trace keeps at most, and how many inputs one dispatch hands over. */
#define TEST_TRACE	32U
#define TEST_EVENTS	8U

/* A view of the test: the calls of browser_view_set_visible on it, and how many of browser_view_focus. */
struct browser_view {
	char trace[TEST_TRACE];
	unsigned traced;
	unsigned focused;
};

/* A window of the test: whether the compositor says it is out of sight. */
struct kl_window {
	int suspended;
};

/* One window of the browser with its two tabs, and the program they belong to. */
struct test_window {
	struct kl_window kui;
	struct browser_view views[2];
	struct shell_tab tabs[2];
	struct shell_state state;
};

/* The program of both windows. */
static struct shell_program test_program;

/* The two windows of the test, whose states the dispatch finds by their kui. */
static struct test_window test_windows[2];

/* The inputs the next dispatch hands over, and how many were taken. */
static struct kl_app_event test_events[TEST_EVENTS];
static unsigned test_event_count;
static unsigned test_event_next;

/* How many checks failed. */
static unsigned test_failures;

static void test_open(struct test_window *window);
static struct shell_window *test_find(void *context, struct kl_window *kui);
static void test_told(struct test_window *window, int suspended);
static void test_trace(const struct test_window *window, const char *first, const char *second, const char *what);
static void test_clear(struct test_window *window);

int
main(void)
{
	struct test_window *one;
	struct test_window *two;

	/* Two windows of two tabs each, the first tab in front. */
	one = &test_windows[0];
	two = &test_windows[1];
	test_program.options.no_video_layer = 1;
	test_open(one);
	test_open(two);

	/* The window goes out of sight: the front tab's view is hidden, and the focus is not touched. */
	test_told(one, 1);
	test_trace(one, "0", "", "suspend: the front view is hidden, the one behind is not touched");
	if (one->views[0].focused != 0U || one->views[1].focused != 0U) {
		printf("failed: suspend: the focus was told\n");
		test_failures++;
	}
	test_trace(two, "", "", "suspend: the other window is not touched");

	/* A tab brought in front (a page's, or the neighbor of a tab closed) while out of sight comes in hidden. */
	test_clear(one);
	shell_tab_switch(&one->state, &one->tabs[1]);
	test_trace(one, "0", "0", "switch while suspended: both views are hidden, none shown");

	/* And back: the one left behind stays hidden. */
	test_clear(one);
	shell_tab_switch(&one->state, &one->tabs[0]);
	test_trace(one, "0", "0", "switch back while suspended: both views are hidden, none shown");

	/* In sight again: only the front tab's view is shown. */
	test_clear(one);
	test_told(one, 0);
	test_trace(one, "1", "", "resume: only the front view is shown");

	/* The other window is on its own: its switch shows the new tab. */
	test_clear(one);
	shell_tab_switch(&two->state, &two->tabs[1]);
	test_trace(two, "0", "1", "the other window: a switch in sight hides the old view and shows the new one");
	test_trace(one, "", "", "the other window: the first window is not touched");

	/* An input lost to a full queue is put right by the next tab switch, which reads the state. */
	test_clear(two);
	two->kui.suspended = 1;
	shell_tab_switch(&two->state, &two->tabs[0]);
	test_trace(two, "0", "0", "a lost input: the switch reads the window's state");

	/* Succeeded or failed. */
	if (test_failures != 0U) {
		printf("%u checks failed\n", test_failures);
		return 1;
	}
	return 0;
}

/* Fills one window of the test: drawn by the CPU, its two tabs, the first in front and shown. */
static void
test_open(
	struct test_window *window)
{
	unsigned index;

	/* The window's state and its kui. */
	window->state.program = &test_program;
	window->state.window.kui = &window->kui;
	window->state.use_cpu = 1;
	window->state.width = 800U;
	window->state.height = 600U;
	window->state.focused = 1;

	/* Its two tabs. */
	for (index = 0U; index < 2U; index++) {
		window->tabs[index].window = &window->state;
		window->tabs[index].view = &window->views[index];
		window->tabs[index].zoom = 100U;
	}
	window->tabs[0].next = &window->tabs[1];
	window->state.tabs = &window->tabs[0];
	window->state.tab = &window->tabs[0];
	window->state.tab_count = 2U;
}

/* Finds the window an input is for, as the program does. */
static struct shell_window *
test_find(
	void *context,
	struct kl_window *kui)
{
	unsigned index;

	(void)context;

	/* The window with that kui. */
	for (index = 0U; index < 2U; index++) {
		if (&test_windows[index].kui == kui)
			return &test_windows[index].state.window;
	}

	/* None. */
	return NULL;
}

/* Tells the window it is out of sight (or not) and runs its inputs through the shell, as the loop does. */
static void
test_told(
	struct test_window *window,
	int suspended)
{
	struct shell_app_news news;
	struct shell_event event;
	int status;
	int taken;

	/* The compositor's word, and the input that says it changed. */
	window->kui.suspended = suspended;
	test_event_next = 0U;
	memset(&test_events[0], 0, sizeof(test_events[0]));
	test_events[0].kind = KL_APP_WINDOW;
	test_events[0].window = &window->kui;
	test_events[0].input.kind = KL_WINDOW_SUSPENDED;
	test_events[0].input.pressed = suspended;
	test_event_count = 1U;

	/* The window takes it. */
	memset(&news, 0, sizeof(news));
	status = shell_app_dispatch(NULL, 0, test_find, NULL, NULL, NULL, &news);
	if (status != 0) {
		printf("failed: dispatch\n");
		test_failures++;
		return;
	}

	/* And the loop gives it to the shell. */
	for (;;) {
		taken = shell_window_take(&window->state.window, &event);
		if (!taken)
			break;
		shell_input(&window->state, &event);
	}
}

/* Checks the calls of browser_view_set_visible on a window's two views. */
static void
test_trace(
	const struct test_window *window,
	const char *first,
	const char *second,
	const char *what)
{
	int differs_first;
	int differs_second;

	/* Each view's trace. */
	differs_first = strcmp(window->views[0].trace, first);
	differs_second = strcmp(window->views[1].trace, second);
	if (differs_first == 0 && differs_second == 0)
		return;

	/* Said with what came. */
	printf("failed: %s (first view '%s', want '%s'; second view '%s', want '%s')\n", what, window->views[0].trace, first,
	    window->views[1].trace, second);
	test_failures++;
}

/* Forgets the calls recorded on a window's views. */
static void
test_clear(
	struct test_window *window)
{
	unsigned index;

	for (index = 0U; index < 2U; index++) {
		memset(window->views[index].trace, 0, sizeof(window->views[index].trace));
		window->views[index].traced = 0U;
		window->views[index].focused = 0U;
	}
}

/* The application: the inputs of the next dispatch are the test's. */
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

/* libkeiland's window and clock. */
int
kl_window_suspended(
	const struct kl_window *window)
{
	return window->suspended;
}

void
kl_window_text_input(
	struct kl_window *window,
	int enabled)
{
	(void)window;
	(void)enabled;
}

void
kl_window_set_title(
	struct kl_window *window,
	const char *title)
{
	(void)window;
	(void)title;
}

void
kl_window_on_resize(
	struct kl_window *window,
	kl_window_resize_fn callback,
	void *data)
{
	(void)window;
	(void)callback;
	(void)data;
}

uint64_t
kl_clock_us(void)
{
	return 1000000U;
}

unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return 0U;
}

/* The views: what the shell asks of them, the visibility and the focus recorded. */
void
browser_view_set_visible(
	struct browser_view *view,
	int visible)
{
	if (view->traced + 1U >= TEST_TRACE)
		return;
	view->trace[view->traced] = visible ? '1' : '0';
	view->traced++;
}

int
browser_view_focus(
	struct browser_view *view,
	int focused)
{
	(void)focused;
	view->focused++;
	return 0;
}

int
browser_view_pointer_leave(
	struct browser_view *view)
{
	(void)view;
	return 0;
}

void
browser_view_video_allow(
	struct browser_view *view,
	int allow)
{
	(void)view;
	(void)allow;
}

int
browser_view_resize_scaled(
	struct browser_view *view,
	unsigned width,
	unsigned height,
	double scale)
{
	(void)view;
	(void)width;
	(void)height;
	(void)scale;
	return 0;
}

void
browser_view_set_screen(
	struct browser_view *view,
	unsigned width,
	unsigned height)
{
	(void)view;
	(void)width;
	(void)height;
}

void
browser_view_set_color_scheme(
	struct browser_view *view,
	enum browser_color_scheme scheme)
{
	(void)view;
	(void)scheme;
}

void
browser_view_set_fullscreen(
	struct browser_view *view,
	enum browser_fullscreen state)
{
	(void)view;
	(void)state;
}

double
browser_view_scroll_held(
	const struct browser_view *view)
{
	(void)view;
	return 0.0;
}

/* The shell's input: no question, no card, no file chooser and no find bar takes anything. */
int
shell_downloads_card_input(
	struct shell_downloads_card *card,
	struct shell_downloads *downloads,
	struct kl_text *text,
	struct shell_render *render,
	const struct shell_event *event,
	uint64_t now_ms)
{
	(void)card;
	(void)downloads;
	(void)text;
	(void)render;
	(void)event;
	(void)now_ms;
	return 0;
}

int
shell_files_open(
	const struct shell_files *files)
{
	(void)files;
	return 0;
}

int
shell_find_input(
	struct shell_find *find,
	const struct shell_event *event,
	int held,
	uint64_t now_ms)
{
	(void)find;
	(void)event;
	(void)held;
	(void)now_ms;
	return 0;
}

uint32_t
shell_key_modifiers(
	uint32_t modifiers)
{
	(void)modifiers;
	return 0U;
}

/* What a tab switch does besides the views: nothing here. */
void
shell_keys_abort(
	struct shell_keys *keys,
	const struct browser_view *view)
{
	(void)keys;
	(void)view;
}

void
shell_files_abort(
	struct shell_files *files,
	const struct browser_view *view)
{
	(void)files;
	(void)view;
}

void
shell_prompt_switch(
	struct shell_prompt *prompt,
	struct shell_render *render)
{
	(void)prompt;
	(void)render;
}

uint64_t
shell_touch_clock(void)
{
	return 1000000U;
}

void
shell_touch_event(
	struct shell_touch *touch,
	const struct shell_touch_event *event)
{
	(void)touch;
	(void)event;
}

void
shell_touch_pace_ask(
	struct shell_touch_pace *pace)
{
	(void)pace;
}

int
shell_touch_pace_ready(
	const struct shell_touch_pace *pace,
	const struct shell_touch *touch,
	uint64_t now)
{
	(void)pace;
	(void)touch;
	(void)now;
	return 0;
}

int
shell_touch_open(
	struct shell_touch *touch)
{
	(void)touch;
	return 0;
}

void
shell_touch_close(
	struct shell_touch *touch)
{
	(void)touch;
}

int
shell_render_scroll_asked(
	struct shell_render *render)
{
	(void)render;
	return 0;
}

void
shell_render_stop(
	struct shell_render *render,
	void (*pump)(void *context),
	void *context)
{
	(void)render;
	(void)pump;
	(void)context;
}

int
shell_render_start(
	struct shell_render *render,
	struct browser_view *view,
	struct kl_window *kui,
	struct shell_present *present,
	void (*wake)(void *context),
	void *wake_context)
{
	(void)render;
	(void)view;
	(void)kui;
	(void)present;
	(void)wake;
	(void)wake_context;
	return 0;
}

void
shell_render_resize(
	struct shell_render *render,
	uint32_t width,
	uint32_t height,
	int configure,
	uint32_t serial)
{
	(void)render;
	(void)width;
	(void)height;
	(void)configure;
	(void)serial;
}

void
shell_render_select(
	struct shell_render *render,
	const struct shell_tab *tab)
{
	(void)render;
	(void)tab;
}

void
shell_render_video_release(
	struct shell_render *render)
{
	(void)render;
}

void
shell_video_close(
	struct shell_video *video)
{
	(void)video;
}

void
shell_find_select(
	struct shell_find *find,
	struct shell_find_page *page)
{
	(void)find;
	(void)page;
}

void
shell_find_let_go(
	struct shell_find *find)
{
	(void)find;
}

void
shell_tabs_set(
	struct shell_tab_row *row,
	unsigned count,
	unsigned front)
{
	(void)row;
	(void)count;
	(void)front;
}

void
shell_tabs_label(
	struct shell_tab_row *row,
	unsigned index,
	const char *label)
{
	(void)row;
	(void)index;
	(void)label;
}

void
shell_tabs_cancel(
	struct shell_tab_row *row)
{
	(void)row;
}

void
shell_tabs_leave(
	struct shell_tab_row *row)
{
	(void)row;
}

void
shell_bar_cancel(
	struct shell_bar *bar)
{
	(void)bar;
}

void
shell_bar_leave(
	struct shell_bar *bar)
{
	(void)bar;
}

/* The titlebar after a switch: the page has no location and no history. */
const char *
browser_view_url(
	const struct browser_view *view)
{
	(void)view;
	return "";
}

int
browser_view_can_go(
	const struct browser_view *view,
	int steps)
{
	(void)view;
	(void)steps;
	return 0;
}

const char *
shell_typed_shown(
	struct shell_typed *typed,
	const char *url)
{
	(void)typed;
	(void)url;
	return NULL;
}

int
shell_titlebar_show(
	struct shell_titlebar *titlebar,
	int can_back,
	int can_forward,
	const char *path,
	const char *typed)
{
	(void)titlebar;
	(void)can_back;
	(void)can_forward;
	(void)path;
	(void)typed;
	return 0;
}
