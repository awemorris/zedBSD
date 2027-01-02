/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a window's menu opened by a touch pad's tap: the real
 * touch pad layer (touchpad.c), the real carrying out of its actions
 * (input.c) and the real menus (menu-shell.c), with the seat, the windows
 * and the text faked.
 *
 * A finger that comes back right after the tap that opened a menu and moves
 * down only moves the pointer: the menu stays open, the finger's lift
 * chooses nothing, and a tap on a row chooses it.  A second tap on the open
 * item still closes its menu, a tap drag outside the menus still presses
 * where the tap was, and a mouse's button held over an open menu still
 * chooses where it is let go.
 *
 * The same finger closes neither the status panel (status-panel.c) nor the
 * arrangement menu (arrange-shell.c) opened by a tap on its pill, nor a
 * client's popup with a grab (popup.c) opened by a tap on what opens it; a
 * press outside still closes each, and the panel's slider still follows a
 * tap drag.  Nor does it close or press the menu that a tap on a row of the
 * status panel opened (network.c, bluetooth-bar.c, cloud-bar.c, volume.c and
 * power-menu.c, linked as they are, behind the panel's own pages, rules and
 * drawing).  Built and run by tests/wayland-menu-tap-host-test.sh.
 */

#include "userland/desktop/wayland/input.c"
#include "userland/desktop/wayland/menu-shell.c"
#include "userland/desktop/wayland/status-panel.c"
#include "userland/desktop/wayland/arrange-shell.c"

/* The menus' and the clients' popups each have their own. */
#undef POPUP_RADIUS
#include "userland/desktop/wayland/popup.c"

#include <stdio.h>
#include <string.h>

/* The pad's units a millimetre, the finger's way from the bar to the second row in them, and the time of a tap drag. */
#define TEST_RESOLUTION		12
#define TEST_TO_ROW		115
#define TEST_DRAG_MS		300U

/* The items: two on the bar, two rows and a submenu under the first, one row in the submenu. */
#define TEST_TOP_FIRST		1U
#define TEST_TOP_SECOND		2U
#define TEST_ROW_FIRST		3U
#define TEST_ROW_SECOND		4U
#define TEST_ROW_MORE		5U
#define TEST_ROW_DEEP		6U
#define TEST_ROW_OTHER		7U
#define TEST_ITEMS		7U

/* The bar's place, and each of its items' width. */
#define TEST_BAR_X		100
#define TEST_BAR_Y		100
#define TEST_BAR_HEIGHT		32
#define TEST_BAR_ITEM		60

/* The bar at the top: the desktops' pill, the status pill, and what opens a client's popup. */
#define TEST_PILL_X		900
#define TEST_PILL_WIDTH		120
#define TEST_STATUS_X		1700
#define TEST_STATUS_WIDTH	200
#define TEST_OPENER_X		300
#define TEST_OPENER_Y		500
#define TEST_OPENER_SIZE	40

/* The compositor, the window with its client and menu, the pad, the clock and the tracking identifiers. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_window;
static struct kwl_object test_place;
static struct kwl_menu_item test_items[TEST_ITEMS];
static struct kwl_menu_model test_model;
static struct kwl_touchpad test_pad;
static uint64_t test_now = 1000U;
static int32_t test_tracking;

/* The item chosen last and how many were, the presses that reached a window, and the window's moves. */
static uint32_t test_chosen;
static unsigned test_choices;
static unsigned test_presses;
static unsigned test_moves;

/* The client's popup and its surface, whether a press on its opener waits, how often it was told to go, and the volume set by the slider. */
static struct kwl_object test_popup;
static struct kwl_object test_popup_surface;
static unsigned test_opener_pressed;
static unsigned test_popup_done;
static unsigned test_slides;

/* The power menu's question to the machine, which stays unanswered. */
static struct kwl_lane_job *volatile test_job;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's parts the actions and the menus reach. */
uint64_t kwl_milliseconds(void) { return test_now; }
int kwl_system_dialog_holds(struct kwl_server *server) { (void)server; return 0; }
int kwl_keyboard_at(int32_t x, int32_t y) { (void)x; (void)y; return 0; }
void kwl_seat_frame(struct kwl_server *server) { (void)server; }
void kwl_glass_raise(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; }
struct kwl_object *kwl_glass_window_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return &test_window; }
struct kwl_object *kwl_titlebar_field_surface(struct kwl_server *server) { (void)server; return NULL; }
void kwl_titlebar_overflow_opened(struct kwl_object *surface) { (void)surface; }
void kwl_menu_send_popup(struct kwl_object *place, uint32_t item, uint32_t opened) { (void)place; (void)item; (void)opened; }
int32_t glass_text_width(struct kwl_server *server, enum glass_size size, const char *text) { (void)server; (void)size; (void)text; return 40; }
unsigned kwl_output_at(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; return KWL_PLANE_ANCHOR; }

/* The fakes of the bar's parts: a controller, a storage account, a sound device, a place for the pills; no log and no recording. */
void kwl_notify_log_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
void kwl_record_panel_dismiss(struct kwl_server *server, const char *via) { (void)server; (void)via; }
int kwl_bluetooth_bar_width(void) { return 20; }
int32_t kwl_ime_indicator_width(struct kwl_server *server) { (void)server; return 0; }
int kwl_online_bar_width(struct kwl_server *server) { (void)server; return 20; }
void kwl_online_bar_panel_open(struct kwl_server *server, unsigned slot) { kwl_cloud_open(server, slot); }
unsigned kwl_recording_bar_state(void) { return 0U; }
unsigned kwl_record_phase(void) { return 0U; }
void kwl_damage_rect(struct kwl_server *server, int32_t left, int32_t top, int32_t right, int32_t bottom) { (void)server; (void)left; (void)top; (void)right; (void)bottom; }
void kwl_online_bar_panel_state(unsigned *usable, unsigned *on, unsigned *alert, char *text, size_t size) { *usable = 1U; *on = 1U; *alert = 0U; (void)snprintf(text, size, "Up to date"); }
void kwl_volume_panel_state(unsigned *value, unsigned *muted, int *sound) { *value = 50U; *muted = 0U; *sound = 1; }
void kwl_volume_panel_slide(struct kwl_server *server, unsigned value, unsigned final) { (void)server; (void)value; (void)final; test_slides++; }

/* The display's parts of the popup (status-display.c) are not part of this check: no page, no tile and no light box. */
const struct kwl_status_page_ops kwl_status_display_page;
unsigned kwl_status_display_words(struct kwl_server *s, char *label, size_t label_size, char *words, size_t words_size) { (void)s; (void)label; (void)label_size; (void)words; (void)words_size; return 0U; }
int32_t kwl_status_display_boxes(struct kwl_server *s, int32_t width, int32_t top, struct kwl_status_rect *light) { (void)s; memset(light, 0, sizeof(*light)); light->y = top; light->height = KWL_STATUS_SLIDER_HEIGHT; return width; }
void kwl_status_display_light_layout(struct kwl_status_list *list, const struct kwl_status_rect *light) { (void)list; (void)light; }
void kwl_status_display_light_draw(struct kwl_server *s, struct kwl_list *command, const struct kwl_status_area *area, const struct kwl_status_rect *light) { (void)s; (void)command; (void)area; (void)light; }
void kwl_status_display_light_act(struct kwl_server *s, const struct kwl_status_item *item) { (void)s; (void)item; }
void kwl_status_display_light_slide(struct kwl_server *s, const struct kwl_status_item *item, int32_t x, unsigned final) { (void)s; (void)item; (void)x; (void)final; }
void kwl_status_display_light_wheel(struct kwl_server *s, const struct kwl_status_item *item, int32_t steps) { (void)s; (void)item; (void)steps; }
int kwl_record_panel_is_open(void) { return 0; }
int kwl_notify_log_showing(void) { return 0; }
void kwl_system_bar_saved(struct kwl_server *server) { (void)server; }
void kwl_bluetooth_bar_watch(unsigned on) { (void)on; }
size_t kwl_bluetooth_view(struct kl_backend_bluetooth_state *state, struct kl_backend_bluetooth_device *devices, size_t capacity) { (void)devices; (void)capacity; memset(state, 0, sizeof(*state)); state->reachable = 1U; state->state = KL_BACKEND_BT_ON; return 0U; }
const char *kl_tr(const char *english) { return english; }
struct kl_backend_online_status_watch *kwl_online_bar_watch(void) { return NULL; }
void kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms) { (void)server; (void)timer; (void)name; (void)at_ms; }
void kwl_timer_init(struct kwl_timer *timer, const char *name, kwl_timer_fire_fn *fire) { timer->name = name; timer->fire = fire; }
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t at_ms) { (void)server; timer->due_ms = at_ms; }
int kwl_io_device_submit(struct kwl_server *server, struct kwl_lane_job *job, const struct kwl_lane_ops *ops, uint64_t key) { (void)server; (void)ops; (void)key; test_job = job; return 0; }
void kwl_seat_focus(struct kwl_server *server) { (void)server; }
int kwl_plane_placed(const struct kwl_plane_places *places, unsigned slot, int32_t *x, int32_t *top) { (void)places; (void)slot; *x = TEST_STATUS_X; *top = 0; return 1; }
void kwl_glass_desktops_pill(struct kwl_server *server, unsigned slot, int32_t *x, int32_t *top, int32_t *width) { (void)server; (void)slot; *x = TEST_PILL_X; *top = 0; *width = TEST_PILL_WIDTH; }

/* What a client is told: a popup's end is counted. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	(void)client;
	(void)payload;
	(void)size;
	if (object == test_popup.id && opcode == POPUP_DONE)
		test_popup_done++;
	return 0;
}

/* The output's rectangle. */
int
kwl_output_rect(
	struct kwl_server *server,
	unsigned slot,
	struct kwl_plane_rect *rect)
{
	(void)server;
	(void)slot;
	memset(rect, 0, sizeof(*rect));
	rect->width = 1920U;
	rect->height = 1080U;
	return 0;
}

/* The one output. */
unsigned
kwl_outputs(
	struct kwl_server *server,
	struct kwl_plane_rect *outputs)
{
	(void)server;
	memset(outputs, 0, sizeof(*outputs) * KWL_PLANE_SLOTS);
	outputs[KWL_PLANE_ANCHOR].width = 1920U;
	outputs[KWL_PLANE_ANCHOR].height = 1080U;
	return KWL_PLANE_ANCHOR + 1U;
}

/* The window's menu. */
struct kwl_menu_model *
kwl_menu_of_surface(
	struct kwl_object *surface,
	struct kwl_object **place)
{
	(void)surface;
	*place = &test_place;
	return &test_model;
}

/* An item by its ID. */
const struct kwl_menu_item *
kwl_menu_item(
	const struct kwl_menu_model *model,
	uint32_t id)
{
	unsigned index;

	for (index = 0; index < model->count; index++) {
		if (model->items[index].id == id)
			return &model->items[index];
	}
	return NULL;
}

/* The items under one. */
unsigned
kwl_menu_children(
	const struct kwl_menu_model *model,
	uint32_t parent,
	const struct kwl_menu_item **children,
	unsigned most)
{
	unsigned index;
	unsigned count;

	count = 0;
	for (index = 0; index < model->count && count < most; index++) {
		if (model->items[index].parent == parent) {
			children[count] = &model->items[index];
			count++;
		}
	}
	return count;
}

/* The choice the client hears. */
void
kwl_menu_send_activated(
	struct kwl_object *place,
	const struct kwl_menu_item *item,
	const char *via)
{
	(void)place;
	(void)via;
	test_chosen = item->id;
	test_choices++;
}

/* A press that went further than a click's. */
int
kwl_glass_press_moved(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	enum kwl_contact_source source)
{
	(void)source;
	return abs(server->pointer_x - x) >= 2 || abs(server->pointer_y - y) >= 2;
}

/* The window's move from a press on its bar. */
void
kwl_glass_press_move(
	struct kwl_server *server,
	struct kwl_object *surface,
	unsigned docked,
	int32_t x,
	int32_t y)
{
	(void)server;
	(void)surface;
	(void)docked;
	(void)x;
	(void)y;
	test_moves++;
}

/* Whether the pointer is on what opens the client's popup. */
static int
on_opener(
	const struct kwl_server *server)
{
	return server->pointer_x >= TEST_OPENER_X &&
	       server->pointer_x < TEST_OPENER_X + TEST_OPENER_SIZE &&
	       server->pointer_y >= TEST_OPENER_Y &&
	       server->pointer_y < TEST_OPENER_Y + TEST_OPENER_SIZE;
}

/* The client's popup opens with the grab. */
static void
open_popup(
	struct kwl_server *server)
{
	test_popup.popup_closed = 0U;
	test_popup.popup_grab = 1U;
	server->popup_grab = &test_popup;
}

/* The bar's popups' button: an open menu of a row takes it, otherwise the status panel. */
static int
bar_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	int taken;

	/* The one open, as the shell asks them. */
	if (kwl_volume_is_open()) {
		taken = kwl_volume_button(server, button, state);
		return taken;
	}
	if (kwl_network_is_open()) {
		taken = kwl_network_button(server, button, state);
		return taken;
	}
	if (kwl_bluetooth_is_open()) {
		taken = kwl_bluetooth_button(server, button, state);
		return taken;
	}
	if (kwl_cloud_is_open()) {
		taken = kwl_cloud_button(server, button, state);
		return taken;
	}
	if (kwl_power_menu_is_open()) {
		taken = kwl_power_menu_button(server, button, state);
		return taken;
	}

	/* None: the panel, or its pill. */
	taken = kwl_status_panel_button(server, button, state);
	return taken;
}

/* The seat's button: the clients' popups, the bar's and the menus first, as the seat and the shell ask them, then the window. */
void
kwl_seat_button(
	struct kwl_server *server,
	uint32_t time,
	uint32_t button,
	uint32_t state)
{
	int taken;

	(void)time;
	if (state != 0U) {
		server->buttons_down |= 1U;
	} else {
		server->buttons_down &= ~1U;
	}
	taken = kwl_popup_button(server, button, state);
	if (!taken && server->popup_grab == NULL)
		taken = bar_button(server, button, state);
	if (!taken && server->popup_grab == NULL)
		taken = kwl_arrange_button(server, button, state);
	if (!taken && server->popup_grab == NULL)
		taken = kwl_menu_button(server, button, state);
	if (taken)
		return;

	/* The opener acts on the release of its press; a press elsewhere is the window's. */
	if (state != 0U) {
		test_presses++;
		test_opener_pressed = (unsigned)on_opener(server);
	} else if (test_opener_pressed != 0U && on_opener(server)) {
		open_popup(server);
	}
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *where,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL %s: %s\n", where, what);
	}
}

/* Moves the pointer, which the menus follow. */
static void
point(
	int32_t x,
	int32_t y)
{
	test_server.pointer_x = x;
	test_server.pointer_y = y;
	(void)kwl_status_panel_motion(&test_server);
	(void)kwl_arrange_motion(&test_server);
	(void)kwl_menu_motion(&test_server);
}

/* Ends a report: its motions move the pointer here, the rest is carried out as the main thread does. */
static void
report(void)
{
	struct kwl_input_pad pad;
	struct kwl_touchpad_actions actions;
	const struct kwl_touchpad_action *action;
	unsigned index;

	kwl_touchpad_frame(&test_pad, test_now, &actions);
	for (index = 0U; index < actions.count; index++) {
		action = &actions.actions[index];
		if (action->kind == KWL_TOUCHPAD_MOTION) {
			point(test_server.pointer_x + action->dx, test_server.pointer_y + action->dy);
			continue;
		}
		memset(&pad, 0, sizeof(pad));
		pad.actions.count = 1U;
		pad.actions.actions[0] = *action;
		apply_touchpad_actions(&test_server, &pad, 0U);
	}
	test_now += 8U;
}

/* Touches the pad and moves the finger down it this many units in this many reports. */
static void
finger(
	int32_t units,
	int32_t reports)
{
	int32_t index;

	kwl_touchpad_event(&test_pad, 3U, 0x2fU, 0);
	kwl_touchpad_event(&test_pad, 3U, 0x39U, ++test_tracking);
	kwl_touchpad_event(&test_pad, 3U, 0x35U, 600);
	kwl_touchpad_event(&test_pad, 3U, 0x36U, 300);
	report();
	for (index = 1; index <= reports; index++) {
		kwl_touchpad_event(&test_pad, 3U, 0x36U, 300 + units * index / reports);
		report();
	}
}

/* Lifts the finger. */
static void
lift(void)
{
	kwl_touchpad_event(&test_pad, 3U, 0x39U, -1);
	report();
}

/* A tap. */
static void
tap(void)
{
	finger(0, 6);
	lift();
}

/* One item of the menu. */
static void
item(
	uint32_t id,
	uint32_t parent,
	uint32_t type)
{
	struct kwl_menu_item *made;

	made = &test_items[id - 1U];
	memset(made, 0, sizeof(*made));
	made->id = id;
	made->parent = parent;
	made->type = type;
	made->enabled = 1U;
	made->visible = 1U;
	made->label = (char *)"Item";
}

/* Starts a case: the menu drawn on the bar and closed, the pointer in the middle of its first item. */
static void
begin(
	unsigned docked)
{
	struct kwl_menu_area area;

	memset(&shell_menu, 0, sizeof(shell_menu));
	memset(&area, 0, sizeof(area));
	area.top = TEST_BAR_Y;
	area.height = TEST_BAR_HEIGHT;
	shell_add_hit(&test_window, TEST_TOP_FIRST, docked, 0U, &area, TEST_BAR_X, TEST_BAR_ITEM);
	shell_add_hit(&test_window, TEST_TOP_SECOND, docked, 0U, &area, TEST_BAR_X + TEST_BAR_ITEM, TEST_BAR_ITEM);
	kwl_touchpad_init(&test_pad, TEST_RESOLUTION, TEST_RESOLUTION);
	test_server.pointer_x = TEST_BAR_X + 20;
	test_server.pointer_y = TEST_BAR_Y + TEST_BAR_HEIGHT / 2;
	test_server.buttons_down = 0U;
	test_chosen = 0U;
	test_choices = 0U;
	test_presses = 0U;
	test_moves = 0U;
	memset(&arrange_menu, 0, sizeof(arrange_menu));
	kwl_status_panel_view.open = 0U;
	memset(&kwl_status_panel_view.press, 0, sizeof(kwl_status_panel_view.press));
	kwl_status_panel_view.island_width[KWL_PLANE_ANCHOR] = TEST_STATUS_WIDTH;
	kwl_status_panel_view.island_right[KWL_PLANE_ANCHOR] = TEST_STATUS_X + TEST_STATUS_WIDTH;
	kwl_bar_popups_dismiss(&test_server, KWL_BAR_POPUP_NONE, "test");
	test_server.popup_grab = NULL;
	test_server.popup_eaten_button = 0U;
	test_opener_pressed = 0U;
	test_popup_done = 0U;
	test_slides = 0U;
	test_now += 5000U;
}

/* The middle of a row (from 0) of an open popup, down the screen. */
static int32_t
row_middle(
	unsigned level,
	unsigned row)
{
	return shell_menu.popups[level].y + POPUP_PADDING + (int32_t)row * ROW_HEIGHT + ROW_HEIGHT / 2;
}

/* A tap opens a menu, and a touch after it moves to a row, however soon it comes and however short it is. */
static void
test_move_to_row(
	unsigned docked,
	const char *where)
{
	uint64_t gap;

	for (gap = 20U; gap <= 400U; gap += 20U) {
		/* The tap opens it. */
		begin(docked);
		tap();
		check(shell_menu.depth == 1U && shell_menu.popups[0].parent == TEST_TOP_FIRST, where, "the tap opens the menu");

		/* The finger comes back and goes down to the second row. */
		test_now += gap;
		finger(TEST_TO_ROW, 20);
		check(shell_menu.depth == 1U, where, "the menu stays open while the finger moves");
		check(shell_menu.popups[0].selected == TEST_ROW_SECOND, where, "the row under the pointer is lit");
		lift();
		check(shell_menu.depth == 1U && test_choices == 0U, where, "the finger's lift chooses nothing");

		/* A tap there chooses it. */
		test_now += 400U;
		tap();
		check(shell_menu.depth == 0U && test_choices == 1U && test_chosen == TEST_ROW_SECOND, where, "a tap on the row chooses it");
		check(test_presses == 0U && test_moves == 0U && test_server.buttons_down == 0U, where, "no press goes elsewhere");

		/* A stroke as short as a tap, within the drag's time, only starts on the way (later it is a tap). */
		if (gap >= TEST_DRAG_MS)
			continue;
		begin(docked);
		tap();
		test_now += gap;
		finger(26, 6);
		lift();
		check(shell_menu.depth == 1U && test_choices == 0U, where, "a short stroke leaves the menu open");
	}
}

/* A row chosen by a tap whose next touch is quick, into a submenu. */
static void
test_submenu(void)
{
	/* The menu, and a tap on the row of the submenu. */
	begin(0U);
	tap();
	test_now += 400U;
	point(test_server.pointer_x, row_middle(0U, 2U));
	check(shell_menu.depth == 2U, "submenu", "the row opens its menu");
	tap();
	check(shell_menu.depth == 2U && test_choices == 0U, "submenu", "a tap on the row leaves it open");

	/* The finger comes back at once and moves, which chooses nothing and closes nothing. */
	test_now += 60U;
	finger(14, 10);
	lift();
	check(shell_menu.depth >= 1U && test_choices == 0U, "submenu", "moving on chooses nothing");
}

/* The three popups that a tap on their opener opens. */
enum test_popup_kind {
	TEST_STATUS,
	TEST_ARRANGE,
	TEST_CLIENT
};

/* Tells whether a popup is open. */
static int
popup_open(
	enum test_popup_kind kind)
{
	if (kind == TEST_STATUS)
		return kwl_status_panel_is_open();
	if (kind == TEST_ARRANGE)
		return arrange_menu.open != 0;
	return test_server.popup_grab != NULL;
}

/* Starts a case with the pointer on a popup's opener. */
static void
begin_popup(
	enum test_popup_kind kind)
{
	begin(0U);
	test_server.pointer_x = TEST_OPENER_X + TEST_OPENER_SIZE / 2;
	test_server.pointer_y = TEST_OPENER_Y + TEST_OPENER_SIZE / 2;
	if (kind == TEST_STATUS)
		test_server.pointer_x = TEST_STATUS_X + TEST_STATUS_WIDTH / 2;
	if (kind == TEST_ARRANGE)
		test_server.pointer_x = TEST_PILL_X + TEST_PILL_WIDTH / 2;
	if (kind != TEST_CLIENT)
		test_server.pointer_y = KWL_GLASS_BAR / 2;
}

/* A tap on its opener opens a popup, and a touch after it moves on without closing it. */
static void
test_popup_stays(
	enum test_popup_kind kind,
	const char *where)
{
	uint64_t gap;

	for (gap = 20U; gap <= 400U; gap += 20U) {
		/* The tap opens it, and the finger comes back and moves on. */
		begin_popup(kind);
		tap();
		check(popup_open(kind), where, "the tap opens it");
		test_now += gap;
		finger(TEST_TO_ROW, 20);
		check(popup_open(kind), where, "it stays open while the finger moves");
		lift();
		check(popup_open(kind), where, "it stays open after the lift");
		check(test_server.buttons_down == 0U && test_popup_done == 0U && test_slides == 0U, where, "nothing is held, told or set");

		/* A tap away from it, and a quick touch that moves there: the tap closes it and the drag is the window's. */
		test_now += 400U;
		point(100, 900);
		test_presses = 0U;
		tap();
		check(!popup_open(kind), where, "a tap outside closes it");
		test_now += 60U;
		finger(TEST_TO_ROW, 20);
		check(test_presses == 1U && test_server.buttons_down == 1U, where, "a tap drag there is the window's");
		lift();
		check(test_server.buttons_down == 0U, where, "the lift lets it go");
	}

	/* A second tap on the opener closes it. */
	begin_popup(kind);
	tap();
	test_now += 100U;
	tap();
	check(!popup_open(kind), where, "a second tap closes it");

	/* So does a mouse's click there, and one outside. */
	begin_popup(kind);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 1U);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 0U);
	check(popup_open(kind), where, "a mouse's click opens it");
	point(100, 900);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 1U);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 0U);
	check(!popup_open(kind), where, "a mouse's click outside closes it");
}

/* Gives the middle of a place of the open status panel, by its name; 0 when it has none. */
static int
status_middle(
	const char *name,
	int32_t *x,
	int32_t *y)
{
	struct kwl_status_area area;
	struct kwl_status_rect rect;
	unsigned pane;
	unsigned index;

	/* The head's and the foot's. */
	for (index = 0U; index < kwl_status_panel_view.place_count; index++) {
		if (strcmp(kwl_status_panel_view.places[index].name, name) != 0)
			continue;
		rect = kwl_status_panel_view.places[index].rect;
		*x = rect.x + rect.width / 2;
		*y = rect.y + rect.height / 2;
		return 1;
	}

	/* The panes'. */
	for (pane = 0U; pane < kwl_status_panel_view.frame.pane_count; pane++) {
		kwl_status_area_of(&kwl_status_panel_view.frame, kwl_status_panel_view.scroll, pane, &area);
		for (index = 0U; index < kwl_status_panel_view.lists[pane].count; index++) {
			if (strcmp(kwl_status_panel_view.lists[pane].items[index].name, name) != 0)
				continue;
			kwl_status_item_place(&area, &kwl_status_panel_view.lists[pane].items[index], &rect);
			*x = rect.x + rect.width / 2;
			*y = rect.y + rect.height / 2;
			return 1;
		}
	}

	return 0;
}

/* The places of the status panel that open a menu or a page of it, and what each opens. */
enum test_place {
	TEST_PLACE_WIFI,
	TEST_PLACE_BLUETOOTH,
	TEST_PLACE_CLOUD,
	TEST_PLACE_SOUND,
	TEST_PLACE_BATTERY
};

/* The names of those places. */
static const char *const test_place_names[] = { "wifi-more", "bluetooth-more", "cloud-more", "sound-more", "battery-more" };

/* Tells whether the menu a place opens is open. */
static int
place_open(
	enum test_place place)
{
	if (place == TEST_PLACE_WIFI)
		return kwl_status_panel_showing(KWL_STATUS_WIFI);
	if (place == TEST_PLACE_BLUETOOTH)
		return kwl_status_panel_showing(KWL_STATUS_BLUETOOTH);
	if (place == TEST_PLACE_CLOUD)
		return kwl_cloud_is_open();
	if (place == TEST_PLACE_SOUND)
		return kwl_status_panel_showing(KWL_STATUS_SOUND);
	return kwl_status_panel_showing(KWL_STATUS_POWER);
}

/* Tells whether a place opens a page of the panel rather than a menu of its own. */
static int
place_is_page(
	enum test_place place)
{
	return place == TEST_PLACE_WIFI || place == TEST_PLACE_BLUETOOTH || place == TEST_PLACE_SOUND || place == TEST_PLACE_BATTERY;
}

/* A tap on a place of the status panel opens its menu, and a touch after it moves on without closing it. */
static void
test_row_stays(
	enum test_place place,
	const char *where)
{
	uint64_t gap;
	int32_t x;
	int32_t y;

	for (gap = 20U; gap <= 400U; gap += 20U) {
		/* The panel, and the pointer on the place. */
		begin_popup(TEST_STATUS);
		tap();
		test_now += 400U;
		if (!status_middle(test_place_names[place], &x, &y)) {
			check(0, where, "the panel has the place");
			return;
		}
		point(x, y);

		/* The tap opens the menu, and the finger comes back and moves on. */
		tap();
		check(place_open(place) && (place_is_page(place) || !kwl_status_panel_is_open()), where, "the tap opens the menu");
		test_now += gap;
		finger(TEST_TO_ROW, 20);
		check(place_open(place), where, "it stays open while the finger moves");
		lift();
		check(place_open(place) && test_server.buttons_down == 0U, where, "it stays open after the lift");

		/* A tap away from it closes it. */
		test_now += 400U;
		point(100, 900);
		tap();
		check(!place_open(place), where, "a tap outside closes it");
	}
}

/* The status panel's slider follows a tap drag, and a tap drag on nothing in an open popup of a client is the client's. */
static void
test_popup_inside(void)
{
	int32_t x;
	int32_t y;

	/* The panel open, the pointer on the slider. */
	begin_popup(TEST_STATUS);
	tap();
	test_now += 400U;
	if (!status_middle("volume", &x, &y)) {
		check(0, "slider", "the panel has the slider");
		return;
	}
	point(x - 100, y);

	/* A tap sets the volume, and the quick touch after it drags the slider until it lifts. */
	tap();
	check(test_slides != 0U, "slider", "a tap sets the volume");
	test_now += 60U;
	finger(TEST_TO_ROW, 10);
	check(kwl_status_panel_view.press.active != 0U && kwl_status_panel_view.press.sliding != 0U && test_server.buttons_down == 1U, "slider", "a tap drag holds the slider");
	lift();
	check(kwl_status_panel_view.press.active == 0U && kwl_status_panel_is_open(), "slider", "the lift lets it go");
}

/* What stays as it was. */
static void
test_others(void)
{
	/* A second tap on the open item closes its menu. */
	begin(0U);
	tap();
	test_now += 100U;
	tap();
	check(shell_menu.depth == 0U && test_choices == 0U, "second tap", "the menu closes");

	/* A tap off the menus and a quick touch that moves still drag there. */
	begin(0U);
	test_server.pointer_x = TEST_BAR_X + 600;
	test_server.pointer_y = TEST_BAR_Y + 300;
	tap();
	test_now += 60U;
	finger(TEST_TO_ROW, 20);
	check(test_presses == 2U && test_server.buttons_down == 1U, "tap drag", "the button is held while the finger moves");
	lift();
	check(test_server.buttons_down == 0U, "tap drag", "the lift lets it go");

	/* A mouse's click opens the menu; its button held from the next item down to a row chooses there. */
	begin(0U);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 1U);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 0U);
	check(shell_menu.depth == 1U, "mouse", "a click opens the menu");
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 1U);
	check(shell_menu.depth == 0U, "mouse", "a click on the open item closes it");
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 0U);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 1U);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 0U);
	point(TEST_BAR_X + 20, row_middle(0U, 0U));
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 1U);
	point(TEST_BAR_X + 20, row_middle(0U, 1U));
	check(shell_menu.depth == 1U && test_choices == 0U, "mouse", "the menu stays while the button is held");
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 0U);
	check(shell_menu.depth == 0U && test_choices == 1U && test_chosen == TEST_ROW_SECOND, "mouse", "the row under the release is chosen");

	/* The pad pressed, held and let go on a row chooses too. */
	begin(0U);
	tap();
	test_now += 60U;
	kwl_touchpad_event(&test_pad, 3U, 0x39U, ++test_tracking);
	kwl_touchpad_event(&test_pad, 3U, 0x35U, 600);
	kwl_touchpad_event(&test_pad, 3U, 0x36U, 300);
	report();
	point(TEST_BAR_X + 20, row_middle(0U, 0U));
	kwl_touchpad_event(&test_pad, 1U, 0x110U, 1);
	report();
	kwl_touchpad_event(&test_pad, 1U, 0x110U, 0);
	report();
	check(shell_menu.depth == 0U && test_chosen == TEST_ROW_FIRST, "pad pressed", "the row under it is chosen");
	lift();

	/* A mouse's press on an item with no menu open still moves the window when it goes far. */
	begin(0U);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 1U);
	point(TEST_BAR_X + 20, TEST_BAR_Y + 80);
	kwl_seat_button(&test_server, 0U, KWL_BUTTON_LEFT, 0U);
	check(shell_menu.depth == 0U && test_moves == 1U, "mouse", "a press that goes far moves the window");
}

int
main(void)
{
	/* The window and its menu. */
	test_window.client = &test_client;
	test_place.client = &test_client;
	test_popup.client = &test_client;
	test_popup.id = 90U;
	test_popup.kind = KWL_POPUP;
	test_popup.surface = &test_popup_surface;
	test_popup_surface.client = &test_client;
	test_client.objects = &test_popup;
	test_server.clients = &test_client;
	test_server.power.percent = 50;
	item(TEST_TOP_FIRST, KWL_MENU_ROOT, KWL_MENU_SUBMENU);
	item(TEST_TOP_SECOND, KWL_MENU_ROOT, KWL_MENU_SUBMENU);
	item(TEST_ROW_FIRST, TEST_TOP_FIRST, KWL_MENU_NORMAL);
	item(TEST_ROW_SECOND, TEST_TOP_FIRST, KWL_MENU_NORMAL);
	item(TEST_ROW_MORE, TEST_TOP_FIRST, KWL_MENU_SUBMENU);
	item(TEST_ROW_DEEP, TEST_ROW_MORE, KWL_MENU_NORMAL);
	item(TEST_ROW_OTHER, TEST_TOP_SECOND, KWL_MENU_NORMAL);
	test_model.items = test_items;
	test_model.count = TEST_ITEMS;

	/* In a window's own bar, in the system bar, into a submenu, and what stays. */
	test_move_to_row(0U, "floating");
	test_move_to_row(1U, "docked");
	test_submenu();
	test_others();

	/* The bar's popups and a client's. */
	test_popup_stays(TEST_STATUS, "status panel");
	test_popup_stays(TEST_ARRANGE, "arrangement menu");
	test_popup_stays(TEST_CLIENT, "client's popup");
	test_popup_inside();
	test_row_stays(TEST_PLACE_WIFI, "Wi-Fi page");
	test_row_stays(TEST_PLACE_BLUETOOTH, "bluetooth page");
	test_row_stays(TEST_PLACE_CLOUD, "cloud popup");
	test_row_stays(TEST_PLACE_SOUND, "sound page");
	test_row_stays(TEST_PLACE_BATTERY, "power mode page");

	/* The result. */
	printf("wayland-menu-tap: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures != 0U;
}
