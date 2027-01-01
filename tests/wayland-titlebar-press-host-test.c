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
 * its window has the keyboard.  Two whole rows of clicks and keys are done as
 * a person does them, one with a screenshot by its keys (whose Shift reaches
 * the field first), one over the gap under a title bar and the system bar.
 *
 * The real title bar (titlebar-shell.c), desktop (desktop.c), stacking
 * (shell.c, display.c), buttons, keys and keyboard focus (seat.c) and input
 * method (input-method.c, text-input.c), with the rest of the compositor
 * faked.  Every button and key goes in where a device's does.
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

/* The keys pressed (evdev's), and the modifiers held with them. */
#define TEST_KEY_ENTER		28U
#define TEST_KEY_CTRL		29U
#define TEST_KEY_A		30U
#define TEST_KEY_S		31U
#define TEST_KEY_SHIFT		42U
#define TEST_KEY_V		47U
#define TEST_KEY_SUPER		125U
#define TEST_SHIFT		0x1U
#define TEST_CTRL		0x4U
#define TEST_SUPER		0x40U

/* The events of a keyboard and a pointer that carry a key and a button. */
#define TEST_EVENT_KEY		3U
#define TEST_EVENT_BUTTON	3U

/* The request that makes a text input, and those that turn it on. */
#define TEST_GET_TEXT_INPUT	1U
#define TEST_INPUT_ENABLE	1U
#define TEST_INPUT_COMMIT	7U

/* The output's size. */
#define TEST_OUTPUT_WIDTH	1536U
#define TEST_OUTPUT_HEIGHT	864U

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
	struct kwl_object keyboard;
	struct kwl_object pointer;
	int32_t width;
	int32_t height;
};

/* The server, the windows (the first is on top at each start), and the desktop's client and surface. */
static struct kwl_server test_server;
static struct test_window test_windows[2];
static struct kwl_client test_desktop_client;
static struct kwl_object test_desktop_surface;
static struct kwl_object test_desktop_keyboard;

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

/* The keys other than Ctrl, Shift and Super each window and the desktop heard, and the buttons the first window did. */
static unsigned test_keys[2];
static unsigned test_desktop_keys;
static unsigned test_buttons;

/* The screenshots asked for, and the window whose field was edited in the last. */
static unsigned test_shots;
static struct kwl_object *test_shot_field;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_start(void);
static void test_window_start(unsigned index, int32_t x, int32_t y, int32_t width, int32_t height);
static void test_frame(void);
static void test_place(struct test_window *window, uint32_t id);
static void test_button(uint32_t state);
static void test_click_at(int32_t x, int32_t y);
static void test_key(uint32_t key, uint32_t modifiers, uint32_t state);
static void test_tap(uint32_t key, uint32_t modifiers);
static void test_ctrl(uint32_t key);
static void test_screenshot(void);
static void test_click(struct test_window *window, uint32_t id);
static void test_press_desktop(void);
static void test_input_on(struct test_window *window);
static void test_field_on(struct test_window *window, const char *what);
static void test_check(int passed, const char *what);
static void case_top_window(void);
static void case_other_window(void);
static void case_button(void);
static void case_composed_field(void);
static void case_composed_window(void);
static void case_screenshot(void);
static void case_bar_and_gap(void);

/* A part of the compositor that takes no button and no key, for it shows nothing. */
#define TEST_TAKES_NOTHING(name) \
	int name(struct kwl_server *server, uint32_t what, uint32_t state) { (void)server; (void)what; (void)state; return 0; }

TEST_TAKES_NOTHING(kwl_admin_ask_button)
TEST_TAKES_NOTHING(kwl_apps_bar_button)
TEST_TAKES_NOTHING(kwl_arrange_bar_press)
TEST_TAKES_NOTHING(kwl_arrange_button)
TEST_TAKES_NOTHING(kwl_bar_popups_bar_press)
TEST_TAKES_NOTHING(kwl_bluetooth_ask_button)
TEST_TAKES_NOTHING(kwl_bluetooth_button)
TEST_TAKES_NOTHING(kwl_cloud_button)
TEST_TAKES_NOTHING(kwl_confirm_ask_button)
TEST_TAKES_NOTHING(kwl_corner_button)
TEST_TAKES_NOTHING(kwl_home_button)
TEST_TAKES_NOTHING(kwl_key_ask_button)
TEST_TAKES_NOTHING(kwl_keyboard_button)
TEST_TAKES_NOTHING(kwl_media_button)
TEST_TAKES_NOTHING(kwl_menu_button)
TEST_TAKES_NOTHING(kwl_network_button)
TEST_TAKES_NOTHING(kwl_notify_popup_button)
TEST_TAKES_NOTHING(kwl_online_bar_button)
TEST_TAKES_NOTHING(kwl_plain_bar_release)
TEST_TAKES_NOTHING(kwl_popup_button)
TEST_TAKES_NOTHING(kwl_power_dialog_button)
TEST_TAKES_NOTHING(kwl_power_menu_button)
TEST_TAKES_NOTHING(kwl_status_panel_button)
TEST_TAKES_NOTHING(kwl_record_panel_button)
TEST_TAKES_NOTHING(kwl_record_mark_button)
TEST_TAKES_NOTHING(kwl_switch_button)
TEST_TAKES_NOTHING(kwl_volume_button)
TEST_TAKES_NOTHING(kwl_admin_ask_key)
TEST_TAKES_NOTHING(kwl_arrange_key)
TEST_TAKES_NOTHING(kwl_bluetooth_key)
TEST_TAKES_NOTHING(kwl_cloud_key)
TEST_TAKES_NOTHING(kwl_confirm_ask_key)
TEST_TAKES_NOTHING(kwl_displays_key)
TEST_TAKES_NOTHING(kwl_home_key)
TEST_TAKES_NOTHING(kwl_key_ask_key)
TEST_TAKES_NOTHING(kwl_keyboard_key_typed)
TEST_TAKES_NOTHING(kwl_menu_grab_key)
TEST_TAKES_NOTHING(kwl_menu_key)
TEST_TAKES_NOTHING(kwl_network_key)
TEST_TAKES_NOTHING(kwl_power_menu_key)
TEST_TAKES_NOTHING(kwl_volume_media_key)
TEST_TAKES_NOTHING(kwl_bluetooth_ask_key)
TEST_TAKES_NOTHING(kwl_power_dialog_key)
TEST_TAKES_NOTHING(kwl_switch_key)
TEST_TAKES_NOTHING(kwl_volume_key)
TEST_TAKES_NOTHING(kwl_status_panel_key)
TEST_TAKES_NOTHING(kwl_record_panel_key)
TEST_TAKES_NOTHING(kwl_notify_log_key)
TEST_TAKES_NOTHING(kwl_apps_bar_key)
TEST_TAKES_NOTHING(kwl_edit_key)

/* Nor is anything of the bar's open. */
int kwl_bar_popups_take_esc_release(uint32_t key, uint32_t state) { (void)key; (void)state; return 0; }
int kwl_bluetooth_is_open(void) { return 0; }
int kwl_cloud_is_open(void) { return 0; }
int kwl_network_is_open(void) { return 0; }
int kwl_power_menu_is_open(void) { return 0; }
int kwl_status_panel_is_open(void) { return 0; }
int kwl_volume_is_open(void) { return 0; }
int kwl_record_panel_is_open(void) { return 0; }
int kwl_record_panel_covers(void) { return 0; }
int kwl_record_panel_showing(void) { return 0; }
int kwl_record_panel_motion(struct kwl_server *server) { (void)server; return 0; }
void kwl_record_panel_draw(struct kwl_server *server, struct kwl_list *command) { (void)server; (void)command; }
int kwl_toplevel_button(struct kwl_server *server, uint32_t state) { (void)server; (void)state; return 0; }
int kwl_arrange_move_end(struct kwl_server *server) { (void)server; return 0; }
float kwl_home_progress(struct kwl_server *server) { (void)server; return 0.0f; }
void kwl_ping_send(struct kwl_client *client) { (void)client; }
uint64_t kwl_log_us(void) { return 0U; }
int kwl_corner_showing(void) { return 0; }
int kwl_keyboard_showing(void) { return 0; }
int kwl_notify_popup_showing(void) { return 0; }
int kwl_home_edge_press(struct kwl_server *server) { (void)server; return 0; }
void kwl_language_date(const struct tm *local, int form, char *out, size_t size) { (void)local; (void)form; (void)size; out[0] = '\0'; }
int32_t glass_text_width(struct kwl_server *server, enum glass_size size, const char *text) { (void)server; (void)size; (void)text; return 0; }
int32_t glass_text_caret(struct kwl_server *server, enum glass_size size, const char *text, size_t offset) { (void)server; (void)size; (void)text; (void)offset; return -1; }
unsigned glass_text_spans(struct kwl_server *server, enum glass_size size, const char *text, size_t from, size_t to, struct kwl_line_span *spans) { (void)server; (void)size; (void)text; (void)from; (void)to; (void)spans; return 0U; }
int32_t kwl_media_width(void) { return 0; }
int kwl_bluetooth_bar_width(void) { return 0; }
int kwl_online_bar_width(struct kwl_server *server) { (void)server; return 0; }
int kwl_recording_bar_width(void) { return 0; }
int kwl_record_mark_width(void) { return 0; }
void kwl_record_mark_draw(struct kwl_server *server, struct kwl_list *command, unsigned slot, int32_t x, int32_t top, const float *ink) { (void)server; (void)command; (void)slot; (void)x; (void)top; (void)ink; }
void kwl_recording_bar_tick(struct kwl_server *server, uint64_t now) { (void)server; (void)now; }
void kwl_recording_bar_draw(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t top) { (void)server; (void)command; (void)x; (void)top; }
unsigned kwl_window_output(struct kwl_object *surface) { (void)surface; return 0; }
int kwl_title_tap_release(struct kwl_title_tap *tap, int32_t x, int32_t y, const void **window) { (void)tap; (void)x; (void)y; (void)window; return 0; }
int kwl_arrange_key_swap(struct kwl_server *server, struct kwl_object *surface, uint32_t key, uint32_t state, int super) { (void)server; (void)surface; (void)key; (void)state; (void)super; return 0; }
int kwl_half_key(struct kwl_server *server, uint32_t key, uint32_t state) { (void)server; (void)key; (void)state; return 0; }
int kwl_half_place(struct kwl_server *server, struct kwl_object *surface, unsigned side, unsigned slot, const char *via) { (void)server; (void)surface; (void)side; (void)slot; (void)via; return 0; }
int kwl_half_drag(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; return 0; }
void kwl_half_output_resized(struct kwl_server *server, unsigned slot) { (void)server; (void)slot; }
void kwl_half_follow(struct kwl_server *server) { (void)server; }
int kwl_half_release(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; return 0; }
int kwl_half_hint(struct kwl_server *server, struct kwl_arrange_rect *frame) { (void)server; (void)frame; return 0; }

/* The fakes of the compositor's other parts that the path reaches. */
struct kwl_object *kwl_sheet_parent(const struct kwl_object *surface) { (void)surface; return NULL; }
struct kwl_object *kwl_sheet_of(const struct kwl_object *surface) { (void)surface; return NULL; }
struct kwl_object *kwl_popup_focus(struct kwl_server *server, struct kwl_object *target) { (void)server; return target; }
struct kwl_object *kwl_subsurface_at(struct kwl_object *surface, int32_t x, int32_t y) { (void)x; (void)y; return surface; }
int kwl_system_dialog_showing(void) { return 0; }
int kwl_network_secret(void) { return 0; }
int kwl_key_view_draining(struct kwl_server *server) { (void)server; return 0; }
int kwl_home_field_state(struct kwl_server *server, char *text, size_t size, int32_t *cursor, int32_t *anchor, int32_t *rectangle) { (void)server; (void)text; (void)size; (void)cursor; (void)anchor; (void)rectangle; return 0; }
int kwl_decoration_server(const struct kwl_object *surface) { (void)surface; return 1; }
unsigned kwl_output_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return KWL_PLANE_ANCHOR; }
int kwl_arrange_glide(struct kwl_server *server, const struct kwl_object *surface, int32_t body[4]) { (void)server; (void)surface; (void)body; return 0; }
int kwl_menu_keysym(uint32_t key, uint32_t modifiers, uint32_t *keysym) { (void)modifiers; *keysym = 'a'; return key == TEST_KEY_A; }
void kwl_keyboard_focus_leaving(struct kwl_server *server) { (void)server; }
void kwl_menu_key_released(uint32_t key) { (void)key; }
void kwl_key_ask_pressed(struct kwl_object *surface) { (void)surface; }
void kwl_data_focus(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; }
void kwl_primary_focus(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; }
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t when) { (void)server; (void)timer; (void)when; }
void kwl_timer_setup(struct kwl_timer *timer, void (*fired)(void *, struct kwl_timer *), void *context) { (void)timer; (void)fired; (void)context; }
uint64_t kwl_milliseconds(void) { return 1000U; }
size_t kwl_titlebar_text_max(const struct kwl_object *titlebar) { (void)titlebar; return KWL_TITLEBAR_TEXT_MAX; }

/* The one output is the whole space. */
int
kwl_output_rect(
	struct kwl_server *server,
	unsigned slot,
	struct kwl_plane_rect *rect)
{
	(void)slot;
	rect->x = 0;
	rect->y = 0;
	rect->width = server->width;
	rect->height = server->height;
	return 1;
}

/* The desktop's surface covers the output, a window has its own size. */
void
kwl_surface_size(
	const struct kwl_object *surface,
	uint32_t *width,
	uint32_t *height)
{
	unsigned index;

	/* The desktop's surface. */
	*width = TEST_OUTPUT_WIDTH;
	*height = TEST_OUTPUT_HEIGHT;

	/* A window's. */
	for (index = 0U; index < 2U; index++) {
		if (surface != &test_windows[index].surface)
			continue;
		*width = (uint32_t)test_windows[index].width;
		*height = (uint32_t)test_windows[index].height;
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

/* Remembers whose field is edited as a screenshot is asked for. */
void
kwl_screenshot_trigger(
	struct kwl_server *server)
{
	(void)server;
	test_shots++;
	test_shot_field = shell_titlebar.field.surface;
}

/* Counts the texts committed to the windows' text inputs, and the keys and buttons heard. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	const uint32_t *words;
	unsigned typed;

	/* A key's event has the serial, the time, the key and its state; a modifier's own is not counted. */
	words = payload;
	typed = 0U;
	if (opcode == TEST_EVENT_KEY &&
	    size == 4U * sizeof(*words) &&
	    words[2] != TEST_KEY_CTRL &&
	    words[2] != TEST_KEY_SHIFT &&
	    words[2] != TEST_KEY_SUPER)
		typed = 1U;

	/* The desktop's keyboard. */
	if (client == &test_desktop_client && object == test_desktop_keyboard.id && typed != 0U)
		test_desktop_keys++;
	if (client->number >= 2U)
		return 0;

	/* A window's. */
	if (object == test_windows[client->number].input.id && opcode == TEST_EVENT_COMMIT)
		test_commits++;
	if (object == test_windows[client->number].keyboard.id && typed != 0U)
		test_keys[client->number]++;
	if (client->number == 0U && object == test_windows[0].pointer.id && opcode == TEST_EVENT_BUTTON)
		test_buttons++;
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
	case_screenshot();
	case_bar_and_gap();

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
	test_tap(TEST_KEY_A, 0U);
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
	test_button(1U);
	test_check(test_text_done == 1U && test_text_titlebar == &test_windows[0].titlebar, "the press ends the first window's field");
	test_check(test_text_how == KWL_TEXT_LEFT && strcmp(test_text, "ka") == 0, "with what was composed, once");
	test_check(test_ime.preedit_shown == NULL, "nothing is left composed");
	test_button(0U);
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

/* The desktop is clicked, then the field, and the keys of a screenshot are pressed: the picture has the field edited. */
static void
case_screenshot(
	void)
{
	test_start();
	test_click_at(48, 560);
	test_check(test_server.focus == &test_desktop_surface, "the desktop clicked has the keyboard");
	test_click_at(640, 169);
	test_screenshot();
	test_check(test_shots == 1U, "a screenshot is taken");
	test_check(test_shot_field == &test_windows[0].surface, "the field is edited in the screenshot");
	test_field_on(&test_windows[0], "the field after the screenshot");
	test_check(shell_titlebar.field.anchor == 4U && shell_titlebar.field.cursor == 0U, "its whole text is selected");
}

/*
 * The empty system bar is clicked and keys are typed (the page of the window
 * with the keyboard hears them), then the gap between the other window's
 * title bar and body (the desktop is there) and the bar again; a click on the
 * field then takes what is typed, and one on the page is the page's.
 */
static void
case_bar_and_gap(
	void)
{
	unsigned page_keys;
	unsigned desktop_keys;
	unsigned buttons;

	/* The bar leaves the keyboard where it is: the page hears Ctrl+A, a letter and Enter. */
	test_start();
	test_click_at(608, 22);
	test_ctrl(TEST_KEY_A);
	test_tap(TEST_KEY_A, 0U);
	test_tap(TEST_KEY_ENTER, 0U);
	test_check(test_keys[0] == 6U, "the page hears the keys after a click on the bar");

	/* The gap is the desktop's, which keeps the keyboard over the bar's click. */
	test_click_at(348, 102);
	test_check(test_server.focus == &test_desktop_surface, "the gap under a title bar is the desktop's");
	test_click_at(608, 22);
	test_ctrl(TEST_KEY_A);
	test_ctrl(TEST_KEY_V);
	test_check(test_desktop_keys == 4U, "the desktop hears the keys");

	/* The field: Ctrl+A, a letter and Enter are its own, and nobody else's. */
	page_keys = test_keys[0];
	desktop_keys = test_desktop_keys;
	test_click_at(640, 169);
	test_ctrl(TEST_KEY_A);
	test_tap(TEST_KEY_A, 0U);
	test_tap(TEST_KEY_ENTER, 0U);
	test_check(test_keys[0] == page_keys, "no key reaches the page");
	test_check(test_desktop_keys == desktop_keys, "no key reaches the desktop");
	test_check(test_text_done == 1U && test_text_how == KWL_TEXT_SUBMITTED && strcmp(test_text, "a") == 0, "Enter submits what was typed");

	/* The page: the press and the release are its own. */
	buttons = test_buttons;
	test_click_at(356, 250);
	test_check(test_buttons - buttons == 2U, "the page hears the click");
}

/* Two windows over the desktop, the first on top with the keyboard over the body of the other. */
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
	test_keys[0] = 0U;
	test_keys[1] = 0U;
	test_desktop_keys = 0U;
	test_buttons = 0U;
	test_shots = 0U;
	test_shot_field = NULL;

	/* The server and the desktop's surface. */
	test_server.glass = 1;
	test_server.windowed = 1;
	test_server.width = TEST_OUTPUT_WIDTH;
	test_server.height = TEST_OUTPUT_HEIGHT;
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
	test_desktop_surface.next = &test_desktop_keyboard;
	test_desktop_keyboard.client = &test_desktop_client;
	test_desktop_keyboard.kind = KWL_KEYBOARD;
	test_desktop_keyboard.id = 81U;
	desk.surface = &test_desktop_surface;
	desk.focused = 0;

	/* The windows. */
	test_window_start(0U, 236, 199, 1064, 561);
	test_window_start(1U, 256, 108, 1024, 744);
	test_windows[0].client.next = &test_windows[1].client;
	test_windows[0].surface.map_order = 2U;
	test_windows[1].surface.map_order = 1U;
	test_server.map_order = 2U;
	test_frame();
	test_check(test_server.focus == &test_windows[0].surface, "the window on top has the keyboard");
}

/* One window: its body's place and size, its title bar over it with the field and the button. */
static void
test_window_start(
	unsigned index,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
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
	window->surface.x = x;
	window->surface.y = y;
	window->width = width;
	window->height = height;
	window->surface.current = &window->surface;
	window->titlebar.client = &window->client;
	window->titlebar.version = 8U;

	/* What it hears keys and buttons with. */
	window->surface.next = &window->keyboard;
	window->keyboard.next = &window->pointer;
	window->keyboard.client = &window->client;
	window->keyboard.kind = KWL_KEYBOARD;
	window->keyboard.id = 20U;
	window->pointer.client = &window->client;
	window->pointer.kind = KWL_POINTER;
	window->pointer.id = 21U;

	/* An address's box with a text, and a button. */
	state = &window->model.shown;
	state->mode = KWL_TITLEBAR_CONTROLS;
	state->control_count = 2U;
	state->controls[0].id = TEST_FIELD;
	state->controls[0].role = KWL_CONTROL_BREADCRUMB;
	state->controls[0].value = KWL_BREADCRUMB_BOXED;
	state->controls[0].enabled = 1U;
	state->controls[0].text = "abcd";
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

	/* The button at the left of each title bar, the field in its middle. */
	kwl_titlebar_frame(&test_server);
	for (index = 0U; index < 2U; index++) {
		window = &test_windows[index];
		y = window->surface.y - KWL_GLASS_GAP - KWL_GLASS_TITLE;
		shell_add_field(&window->surface, 0U, TEST_FIELD, window->surface.x + 200, y, 600, KWL_GLASS_TITLE, window->surface.x + 200);
		shell_add_hit(&window->surface, 0U, KIND_BUTTON, TEST_BUTTON, 0U, window->surface.x + 100, y, 40, KWL_GLASS_TITLE);
	}
}

/* Puts the pointer on a control of a window's title bar. */
static void
test_place(
	struct test_window *window,
	uint32_t id)
{
	test_server.pointer_x = window->surface.x + 400;
	if (id == TEST_BUTTON)
		test_server.pointer_x = window->surface.x + 120;
	test_server.pointer_y = window->surface.y - KWL_GLASS_GAP - KWL_GLASS_TITLE / 2;
}

/* Presses or releases the left button where the pointer is, and a display pass after it. */
static void
test_button(
	uint32_t state)
{
	kwl_seat_button(&test_server, 1U, KWL_BUTTON_LEFT, state);
	test_frame();
}

/* Clicks a control of a window's title bar once. */
static void
test_click(
	struct test_window *window,
	uint32_t id)
{
	test_place(window, id);
	test_button(1U);
	test_button(0U);
}

/* Clicks a point of the output once. */
static void
test_click_at(
	int32_t x,
	int32_t y)
{
	test_server.pointer_x = x;
	test_server.pointer_y = y;
	test_button(1U);
	test_button(0U);
}

/* Clicks the desktop where no window is. */
static void
test_press_desktop(
	void)
{
	test_click_at(48, 560);
}

/* Presses or releases a key with the modifiers held as it is. */
static void
test_key(
	uint32_t key,
	uint32_t modifiers,
	uint32_t state)
{
	test_server.modifiers = modifiers;
	kwl_seat_key(&test_server, 1U, key, state);
}

/* Presses a key and lets it go. */
static void
test_tap(
	uint32_t key,
	uint32_t modifiers)
{
	test_key(key, modifiers, 1U);
	test_key(key, modifiers, 0U);
}

/* Ctrl and a key: Ctrl goes down first and up last. */
static void
test_ctrl(
	uint32_t key)
{
	test_key(TEST_KEY_CTRL, TEST_CTRL, 1U);
	test_tap(key, TEST_CTRL);
	test_key(TEST_KEY_CTRL, 0U, 0U);
	test_frame();
}

/* Shift, Super and S, pressed in this order and let go in the other. */
static void
test_screenshot(
	void)
{
	test_key(TEST_KEY_SHIFT, TEST_SHIFT, 1U);
	test_key(TEST_KEY_SUPER, TEST_SHIFT | TEST_SUPER, 1U);
	test_tap(TEST_KEY_S, TEST_SHIFT | TEST_SUPER);
	test_key(TEST_KEY_SUPER, TEST_SHIFT, 0U);
	test_key(TEST_KEY_SHIFT, 0U, 0U);
	test_frame();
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
