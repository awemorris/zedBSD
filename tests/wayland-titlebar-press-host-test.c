/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the first press on a title bar's text field: one press
 * and its release choose the window and start the field, also while the
 * desktop's icons or another window have the keyboard, and what was typed
 * after goes into the field.  What was composed in the field or the window
 * left is put there once.  A title bar's button acts on the first press and
 * its window has the keyboard.
 *
 * The real title bar (titlebar-shell.c), desktop (desktop.c), stacking
 * (shell.c, display.c), keyboard focus (seat.c) and input method
 * (input-method.c, text-input.c), with the rest of the compositor faked.
 *
 *   sh tests/wayland-titlebar-press-host-test.sh
 */

#include "userland/desktop/wayland/desktop.c"
#include "userland/desktop/wayland/titlebar-shell.c"
#include "userland/desktop/wayland/ime.h"
#include "userland/desktop/wayland/plane.h"

#include <stdio.h>
#include <string.h>

/* The IDs of the two controls each title bar has, the same in every window as in two windows of one program. */
#define TEST_FIELD	5U
#define TEST_BUTTON	6U

/* The key typed (evdev's KEY_A). */
#define TEST_KEY_A	30U

/* The request that makes a text input, and those that turn it on. */
#define TEST_GET_TEXT_INPUT	1U
#define TEST_INPUT_ENABLE	1U
#define TEST_INPUT_COMMIT	7U

/* The event of a text input that commits a text. */
#define TEST_EVENT_COMMIT	3U

/*
 * One window of the check: its client, its surface with a titlebar of a
 * text field and a button, and where its title bar is.
 */
struct test_window {
	struct kwl_client client;
	struct kwl_object surface;
	struct kwl_object role;
	struct kwl_object top;
	struct kwl_object titlebar;
	struct kwl_titlebar_model model;
	struct kwl_object input;
};

/* The server, the windows (the first is on top at each start), and the desktop's client and surface. */
static struct kwl_server test_server;
static struct test_window test_windows[2];
static struct kwl_client test_desktop_client;
static struct kwl_object test_desktop_surface;

/* The input method: its record, its client and its objects. */
static struct kwl_ime test_ime;
static struct kwl_client test_method_client;
static struct kwl_object test_method;

/* What was heard: the last text a title bar was sent and whose it was, the activations, and the texts committed to a window. */
static char test_text[64];
static struct kwl_object *test_text_titlebar;
static uint32_t test_text_how;
static unsigned test_text_done;
static unsigned test_activated;
static unsigned test_commits;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_start(void);
static void test_window_start(unsigned index);
static void test_frame(void);
static void test_place(struct test_window *window, uint32_t id);
static void test_click(struct test_window *window, uint32_t id);
static void test_press_desktop(void);
static void test_type(void);
static void test_input_on(struct test_window *window);
static void test_field_on(struct test_window *window, const char *what);
static void test_check(int passed, const char *what);
static void case_top_window(void);
static void case_other_window(void);
static void case_button(void);
static void case_composed_field(void);
static void case_composed_window(void);

/* The fakes of the compositor's other parts that the path reaches. */
struct kwl_object *kwl_sheet_parent(const struct kwl_object *surface) { (void)surface; return NULL; }
struct kwl_object *kwl_sheet_of(const struct kwl_object *surface) { (void)surface; return NULL; }
struct kwl_object *kwl_popup_focus(struct kwl_server *server, struct kwl_object *target) { (void)server; return target; }
struct kwl_object *kwl_subsurface_at(struct kwl_object *surface, int32_t x, int32_t y) { (void)surface; (void)x; (void)y; return NULL; }
int kwl_system_dialog_showing(void) { return 0; }
int kwl_network_secret(void) { return 0; }
int kwl_key_view_draining(struct kwl_server *server) { (void)server; return 0; }
int kwl_home_field_state(struct kwl_server *server, char *text, size_t size, int32_t *cursor, int32_t *anchor, int32_t *rectangle) { (void)server; (void)text; (void)size; (void)cursor; (void)anchor; (void)rectangle; return 0; }
int kwl_decoration_server(const struct kwl_object *surface) { (void)surface; return 1; }
unsigned kwl_output_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return KWL_PLANE_ANCHOR; }
int kwl_arrange_glide(struct kwl_server *server, const struct kwl_object *surface, int32_t body[4]) { (void)server; (void)surface; (void)body; return 0; }
int kwl_menu_keysym(uint32_t key, uint32_t modifiers, uint32_t *keysym) { (void)key; (void)modifiers; *keysym = 'a'; return 1; }
void kwl_keyboard_focus_leaving(struct kwl_server *server) { (void)server; }
void kwl_key_ask_pressed(struct kwl_object *surface) { (void)surface; }
void kwl_data_focus(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; }
void kwl_primary_focus(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; }
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t when) { (void)server; (void)timer; (void)when; }
void kwl_timer_setup(struct kwl_timer *timer, void (*fired)(void *, struct kwl_timer *), void *context) { (void)timer; (void)fired; (void)context; }
uint64_t kwl_milliseconds(void) { return 1000U; }
size_t kwl_titlebar_text_max(const struct kwl_object *titlebar) { (void)titlebar; return KWL_TITLEBAR_TEXT_MAX; }

/* The desktop's surface covers the output, a window is 300 by 200. */
void
kwl_surface_size(
	const struct kwl_object *surface,
	uint32_t *width,
	uint32_t *height)
{
	*width = 300U;
	*height = 200U;
	if (surface == &test_desktop_surface) {
		*width = 1000U;
		*height = 800U;
	}
}

/* The titlebar of a window of the check, none for the desktop. */
struct kwl_titlebar_model *
kwl_titlebar_of_surface(
	struct kwl_object *surface,
	struct kwl_object **titlebar)
{
	unsigned index;

	for (index = 0U; index < 2U; index++) {
		if (surface != &test_windows[index].surface)
			continue;
		*titlebar = &test_windows[index].titlebar;
		return &test_windows[index].model;
	}

	*titlebar = NULL;
	return NULL;
}

/* titlebar.c's search of a state for a control. */
const struct kwl_titlebar_control *
kwl_titlebar_control(
	const struct kwl_titlebar_state *state,
	uint32_t id)
{
	unsigned index;

	for (index = 0U; index < state->control_count; index++) {
		if (state->controls[index].id == id)
			return &state->controls[index];
	}

	return NULL;
}

/* Remembers the text a title bar's program is sent. */
void
kwl_titlebar_send_text(
	struct kwl_object *titlebar,
	uint32_t id,
	const char *text,
	int done,
	uint32_t how)
{
	(void)id;
	(void)snprintf(test_text, sizeof(test_text), "%s", text);
	test_text_titlebar = titlebar;
	test_text_how = how;
	if (done)
		test_text_done++;
}

/* Counts the activations of the button (the 0 that closes a program's own menu is none). */
void
kwl_titlebar_send_activated(
	struct kwl_object *titlebar,
	uint32_t id,
	uint32_t detail,
	const char *via)
{
	(void)titlebar;
	(void)detail;
	(void)via;
	if (id == TEST_BUTTON)
		test_activated++;
}

/* The object a request makes: the text input of the client's window. */
struct kwl_object *
kwl_create(
	struct kwl_client *client,
	uint32_t id,
	enum kwl_kind kind,
	uint32_t version)
{
	struct kwl_object *input;

	input = &test_windows[client->number].input;
	input->client = client;
	input->id = id;
	input->kind = kind;
	input->version = version;
	return input;
}

/* Counts the texts committed to the windows' text inputs. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	(void)payload;
	(void)size;
	if (client->number < 2U && object == test_windows[client->number].input.id && opcode == TEST_EVENT_COMMIT)
		test_commits++;
	return 0;
}

/* Runs the checks; exits 0 when all hold. */
int
main(
	void)
{
	/* The input method, serving whatever has the keyboard. */
	test_method_client.number = 9U;
	test_method.client = &test_method_client;
	test_ime.method = &test_method;
	(void)snprintf(test_ime.language, sizeof(test_ime.language), "%s", "ja");

	/* Each case starts with the first window on top and the keyboard in it. */
	case_top_window();
	case_other_window();
	case_button();
	case_composed_field();
	case_composed_window();

	/* Succeeded when none failed. */
	fprintf(stderr, "titlebar-press host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}

/* The desktop has the keyboard and the window is on top: one click chooses the window and starts its field. */
static void
case_top_window(
	void)
{
	test_start();
	test_press_desktop();
	test_check(test_server.focus == &test_desktop_surface, "the desktop pressed has the keyboard");

	/* The first click. */
	test_click(&test_windows[0], TEST_FIELD);
	test_field_on(&test_windows[0], "the top window's field after the desktop");

	/* All the text was selected: the letter takes its place. */
	test_type();
	test_check(strcmp(test_text, "a") == 0 && test_text_titlebar == &test_windows[0].titlebar, "the letter typed is the field's");
	test_check(test_text_done == 0U, "the editing goes on");
}

/* The window is behind another: one click brings it forward and starts its field. */
static void
case_other_window(
	void)
{
	test_start();
	test_click(&test_windows[1], TEST_FIELD);
	test_field_on(&test_windows[1], "the field of the window behind");

	/* The same with the desktop pressed before. */
	test_start();
	test_press_desktop();
	test_click(&test_windows[1], TEST_FIELD);
	test_field_on(&test_windows[1], "the field of the window behind after the desktop");
}

/* A button of the title bar acts on the first click, and its window has the keyboard. */
static void
case_button(
	void)
{
	test_start();
	test_press_desktop();
	test_click(&test_windows[0], TEST_BUTTON);
	test_check(test_activated == 1U, "the button acts on the first click");
	test_check(test_server.focus == &test_windows[0].surface, "the button's window has the keyboard");
}

/* A press on another window's field ends the one edited at once, what was composed in it kept once. */
static void
case_composed_field(
	void)
{
	test_start();
	test_click(&test_windows[0], TEST_FIELD);
	kwl_titlebar_field_input(&test_server, "ka", -1, -1, NULL, 0U, 0U);
	test_ime.preedit_shown = strdup("ka");

	/* The press alone ends it. */
	test_text_done = 0U;
	test_place(&test_windows[1], TEST_FIELD);
	test_check(kwl_titlebar_button(&test_server, KWL_BUTTON_LEFT, 1U) == 1, "the press is the title bar's");
	test_check(test_text_done == 1U && test_text_titlebar == &test_windows[0].titlebar, "the press ends the first window's field");
	test_check(test_text_how == KWL_TEXT_LEFT && strcmp(test_text, "ka") == 0, "with what was composed, once");
	test_check(test_ime.preedit_shown == NULL, "nothing is left composed");
	test_check(kwl_titlebar_button(&test_server, KWL_BUTTON_LEFT, 0U) == 1, "the release is the title bar's");
	test_field_on(&test_windows[1], "the second window's field");
	test_check(test_text_done == 1U, "the first field ends once");
}

/* What a window shows composed is committed to it once by the press on another window's field. */
static void
case_composed_window(
	void)
{
	test_start();
	test_input_on(&test_windows[0]);
	test_ime.preedit_shown = strdup("ka");
	test_commits = 0U;
	test_click(&test_windows[1], TEST_FIELD);
	test_check(test_commits == 1U, "what the window left was composing is committed once");
	test_check(test_ime.preedit_shown == NULL, "nothing is left composed of it");
	test_field_on(&test_windows[1], "the other window's field");
}

/* Two windows side by side over the desktop, the first on top with the keyboard. */
static void
test_start(
	void)
{
	/* No field, no press, nothing heard. */
	if (shell_titlebar.field.surface != NULL)
		shell_field_done(&test_server, KWL_TEXT_CANCELLED);
	memset(&shell_titlebar, 0, sizeof(shell_titlebar));
	test_text[0] = '\0';
	test_text_titlebar = NULL;
	test_text_done = 0U;
	test_activated = 0U;

	/* The server and the desktop's surface. */
	test_server.glass = 1;
	test_server.windowed = 1;
	test_server.width = 1000U;
	test_server.height = 800U;
	test_server.ime = &test_ime;
	test_server.clients = &test_desktop_client;
	test_desktop_client.server = &test_server;
	test_desktop_client.number = 8U;
	test_desktop_client.objects = &test_desktop_surface;
	test_desktop_client.next = &test_windows[0].client;
	test_desktop_surface.client = &test_desktop_client;
	test_desktop_surface.kind = KWL_SURFACE;
	test_desktop_surface.id = 80U;
	test_desktop_surface.mapped = 1;
	test_desktop_surface.current = &test_desktop_surface;
	desk.surface = &test_desktop_surface;
	desk.focused = 0;

	/* The windows. */
	test_window_start(0U);
	test_window_start(1U);
	test_windows[0].client.next = &test_windows[1].client;
	test_windows[0].surface.map_order = 2U;
	test_windows[1].surface.map_order = 1U;
	test_server.map_order = 2U;
	test_frame();
	test_check(test_server.focus == &test_windows[0].surface, "the window on top has the keyboard");
}

/* One window: 300 by 200 pixels, its title bar over it with the field and the button. */
static void
test_window_start(
	unsigned index)
{
	struct test_window *window;
	struct kwl_titlebar_state *state;

	window = &test_windows[index];
	window->client.server = &test_server;
	window->client.number = index;
	window->client.objects = &window->surface;
	window->surface.client = &window->client;
	window->surface.kind = KWL_SURFACE;
	window->surface.id = 10U + index;
	window->surface.mapped = 1;
	window->surface.role = &window->role;
	window->role.top = &window->top;
	window->surface.x = 100 + (int32_t)index * 400;
	window->surface.y = 200;
	window->surface.current = &window->surface;
	window->titlebar.client = &window->client;
	window->titlebar.version = 8U;

	/* An address's box with a text, and a button. */
	state = &window->model.shown;
	state->mode = KWL_TITLEBAR_CONTROLS;
	state->control_count = 2U;
	state->controls[0].id = TEST_FIELD;
	state->controls[0].role = KWL_CONTROL_BREADCRUMB;
	state->controls[0].value = KWL_BREADCRUMB_BOXED;
	state->controls[0].enabled = 1U;
	state->controls[0].text = NULL;
	state->controls[1].id = TEST_BUTTON;
	state->controls[1].role = KWL_CONTROL_BACK;
	state->controls[1].enabled = 1U;
}

/* A display pass: the keyboard goes where the desktop says, and the title bars' places are recorded. */
static void
test_frame(
	void)
{
	struct test_window *window;
	unsigned index;
	int32_t y;

	/* As display.c gives the keyboard. */
	test_server.front_surface = kwl_desktop_front(&test_server, kwl_top_window(&test_server));
	kwl_seat_focus(&test_server);

	/* The field over the left of each window, the button over its right. */
	kwl_titlebar_frame(&test_server);
	for (index = 0U; index < 2U; index++) {
		window = &test_windows[index];
		y = window->surface.y - KWL_GLASS_GAP - KWL_GLASS_TITLE;
		shell_add_field(&window->surface, 0U, TEST_FIELD, window->surface.x, y, 200, KWL_GLASS_TITLE, window->surface.x);
		shell_add_hit(&window->surface, 0U, KIND_BUTTON, TEST_BUTTON, 0U, window->surface.x + 250, y, 40, KWL_GLASS_TITLE);
	}
}

/* Puts the pointer on a control of a window's title bar. */
static void
test_place(
	struct test_window *window,
	uint32_t id)
{
	test_server.pointer_x = window->surface.x + 100;
	if (id == TEST_BUTTON)
		test_server.pointer_x = window->surface.x + 270;
	test_server.pointer_y = window->surface.y - KWL_GLASS_GAP - KWL_GLASS_TITLE / 2;
}

/* Clicks a control of a window's title bar once, with a display pass after the press and after the release. */
static void
test_click(
	struct test_window *window,
	uint32_t id)
{
	int taken;

	test_place(window, id);
	taken = kwl_titlebar_button(&test_server, KWL_BUTTON_LEFT, 1U);
	test_check(taken == 1, "the press is the title bar's");
	test_frame();
	taken = kwl_titlebar_button(&test_server, KWL_BUTTON_LEFT, 0U);
	test_check(taken == 1, "the release is the title bar's");
	test_frame();
}

/* Presses the desktop where no window is. */
static void
test_press_desktop(
	void)
{
	int taken;

	test_server.pointer_x = 500;
	test_server.pointer_y = 700;
	taken = kwl_desktop_press(&test_server);
	test_check(taken == 1, "the desktop takes the press");
	test_frame();
}

/* Types the letter a. */
static void
test_type(
	void)
{
	int taken;

	taken = kwl_titlebar_key(&test_server, TEST_KEY_A, 1U);
	test_check(taken == 1, "the field takes the letter");
	(void)kwl_titlebar_key(&test_server, TEST_KEY_A, 0U);
}

/* Turns a window's own text input on, as a page with a text field does. */
static void
test_input_on(
	struct test_window *window)
{
	struct kwl_object manager;
	uint32_t words[2];
	int error;

	/* The text input, made once. */
	memset(&manager, 0, sizeof(manager));
	manager.client = &window->client;
	manager.version = 1U;
	words[0] = 40U;
	words[1] = 41U;
	error = kwl_text_input_request(&manager, TEST_GET_TEXT_INPUT, (const unsigned char *)words, sizeof(words));
	test_check(error == 0, "a text input is made");

	/* On. */
	error = kwl_text_input_request(&window->input, TEST_INPUT_ENABLE, NULL, 0U);
	test_check(error == 0, "it is turned on");
	error = kwl_text_input_request(&window->input, TEST_INPUT_COMMIT, NULL, 0U);
	test_check(error == 0, "the change is committed");
}

/* A window has the keyboard and its field is edited. */
static void
test_field_on(
	struct test_window *window,
	const char *what)
{
	test_check(test_server.focus == &window->surface, what);
	test_check(shell_titlebar.field.surface == &window->surface, what);
	test_check(kwl_titlebar_field_surface(&test_server) == &window->surface, what);
}

/* Counts a check, and says which failed. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	fprintf(stderr, "FAIL %s\n", what);
}
