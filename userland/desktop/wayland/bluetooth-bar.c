/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bluetooth in the glass look's system bar (ws143-p006,
 * plan/ws143/phase006/phase.md section 5): the rune beside the network's
 * fan while the machine has a controller (a service that answers and a
 * controller it found), dark while it is on, pale while it is off or not
 * ready, with a dot at each side while a device is connected.
 *
 * A click on it opens the menu under it, the network menu's form
 * (network.c): the switch (when the service can turn the controller off),
 * the state when it is not on, the paired devices (connected ones say so;
 * a click connects or disconnects one when the service can), and
 * "Bluetooth Settings..." which starts Settings on its Bluetooth page.  A
 * click elsewhere, or Esc, closes it; the lock closes it.  While it is
 * open the state is read often (kwl_bluetooth_bar_watch).  A request that
 * failed says so on a line at the menu's end until the next one.
 *
 * The same state is the Bluetooth page of the system indicator's popup
 * (kwl_status_bluetooth_page, status-panel.c): the connected devices at
 * the left, the other paired ones at the right, every one listed, and the
 * switch in the page's head.  A press on a row connects or disconnects it,
 * and the row waits, faint, until the service answers (or 10 seconds).
 * The state is read often while the menu or the page shows.
 *
 * All of it comes through bluetooth-shell.c, which has libkeiland-backend's
 * Bluetooth: nothing here speaks to the service.
 * Log: "KWL BT bar open", "KWL BT bar close via=V", "KWL BT bar act
 * row=N kind=K", "KWL BT menu ..." and "KWL BT row ..." (the rows' places,
 * when they change, for the tests that click them), "KWL BT icon ...".
 */

#include "kwl.h"
#include "glass.h"
#include "status-page.h"
#include "text-wrap.h"

#include "userland/desktop/paths.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* A parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The evdev code of Esc. */
#define BAR_KEY_ESC		1U

/* The menu's width, its padding, its rows' heights, and its corners. */
#define BAR_MENU_WIDTH		300
#define BAR_MENU_PADDING	8
#define BAR_ROW_HEIGHT		30
#define BAR_NOTE_HEIGHT		22
#define BAR_SEPARATOR		9
#define BAR_MENU_RADIUS		12.0f

/* The most paired devices listed, and the menu's most rows (the switch, the state, the devices, a note, the settings, a failure, separators). */
#define BAR_DEVICES_MAX		8U
#define BAR_ROWS_MAX		(BAR_DEVICES_MAX + 12U)

/* The lines a failure takes at most. */
#define BAR_FAILURE_LINES	3

/* How long the switch keeps the position asked, for the state to agree. */
#define BAR_SWITCH_HOLD_MS	4000U

/* Settings on its Bluetooth page. */
#define BAR_SETTINGS_COMMAND	KEILAND_BINDIR "/settings bluetooth"

/*
 * The page: its words' inset from a card's edge, the height of a line of a
 * failure, how long a row waits for the service, what a press on a row
 * asks, and the most rows of a pane (a heading, every device, the lines of
 * a failure).
 */
#define BAR_PAGE_INSET		10
#define BAR_PAGE_LINE		22
#define BAR_PAGE_WAIT_MS	10000U
#define BAR_PAGE_CONNECT	1U
#define BAR_PAGE_DISCONNECT	2U
#define BAR_PAGE_ROWS_MAX	(KL_BACKEND_BT_DEVICES_MAX + 8U)

/* The kinds of row. */
enum bar_row_kind {
	BAR_ROW_SWITCH,
	BAR_ROW_NOTE,
	BAR_ROW_SEPARATOR,
	BAR_ROW_DEVICE,
	BAR_ROW_SETTINGS
};

/* One row of the open menu: its kind, its text, its place (from the menu's top), and for a device its index in the list. */
struct bar_row {
	enum bar_row_kind kind;
	char text[160];
	int32_t y;
	int32_t height;
	unsigned device;
};

/* The kinds of row of the popup's page. */
enum bar_page_kind {
	BAR_PAGE_HEADING,
	BAR_PAGE_NOTE,
	BAR_PAGE_ALERT,
	BAR_PAGE_DEVICE
};

/* One row of a pane of the page: its kind, its words, its place (from the pane's contents), and for a device its index in the list. */
struct bar_page_row {
	enum bar_page_kind kind;
	char text[160];
	int32_t y;
	int32_t height;
	unsigned device;
};

/*
 * The view: the state and the paired devices as last read, whether the
 * menu is open, where and on which output's bar, its rows, the icon's
 * places, the switch's position asked and until when it holds, and the
 * last failure; and the page of the popup: whether it shows, the rows last
 * laid out, and the device waiting for an answer (its number, 0 for none)
 * with when it was asked.
 */
static struct {
	struct kl_backend_bluetooth_state state;
	struct kl_backend_bluetooth_device devices[KL_BACKEND_BT_DEVICES_MAX];
	size_t count;
	unsigned open;
	unsigned output;
	int32_t menu_x;
	int32_t menu_y;
	int32_t menu_height;
	struct bar_row rows[BAR_ROWS_MAX];
	unsigned row_count;
	uint64_t logged_layout;
	struct kwl_plane_places icons;
	int32_t icon_width;
	int32_t icon_height;
	unsigned icon_logged;
	unsigned switch_wanted;
	uint64_t switch_until;
	char failure[96];
	unsigned page_open;
	struct bar_page_row page_rows[BAR_PAGE_ROWS_MAX];
	unsigned page_row_count;
	int32_t page_height;
	unsigned pending_index;
	uint64_t pending_ms;
} bar_view;

static void bar_read(void);
static int bar_shown(void);
static void bar_open(struct kwl_server *server);
static void bar_close(struct kwl_server *server, const char *via);
static void bar_settings_started(struct kwl_server *server, pid_t pid, int error, void *context);
static int bar_request_device(struct kwl_server *server, const struct kl_backend_bluetooth_device *device);
static void bar_note_failure(struct kwl_server *server, int error);
static void bar_page_tick(struct kwl_server *server);
static void bar_page_rows(struct kwl_server *server, unsigned pane, int32_t width);
static void bar_page_add_row(enum bar_page_kind kind, const char *text, int32_t height, unsigned device);
static unsigned bar_page_number(const struct kl_backend_bluetooth_device *device);
static unsigned bar_page_icon(unsigned kind);
static const char *bar_page_title(void);
static void bar_page_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void bar_page_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static void bar_page_draw_device(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, const struct bar_page_row *row);
static void bar_page_act(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);
static void bar_page_opened(struct kwl_server *server);
static void bar_page_closed(struct kwl_server *server);
static void bar_page_head(struct kwl_server *server, struct kwl_status_head *head);
static void bar_page_head_act(struct kwl_server *server);
static void bar_layout(struct kwl_server *server);
static void bar_add_failure(struct kwl_server *server);
static void bar_add_row(enum bar_row_kind kind, const char *text, int32_t height, unsigned device);
static void bar_act(struct kwl_server *server, const struct bar_row *row);
static const struct bar_row *bar_row_at(int32_t x, int32_t y);
static int bar_in_icon(unsigned slot, int32_t x, int32_t y);
static unsigned bar_switch_on(void);
static int bar_acts(const struct bar_row *row);
static const char *bar_state_text(void);
static void bar_log_layout(void);
static void bar_draw_row(struct kwl_server *server, struct kwl_list *command, const struct bar_row *row, int32_t top, unsigned over);
static void bar_draw_switch(struct kwl_server *server, struct kwl_list *command, int32_t right, int32_t middle, unsigned on);

/* The Bluetooth page of the system indicator's popup (status-panel.c): the connected devices at the left, the others at the right. */
const struct kwl_status_page_ops kwl_status_bluetooth_page = {
	"bluetooth",
	"bluetooth",
	KWL_STATUS_HALF,
	1U,
	bar_page_title,
	bar_page_layout,
	bar_page_draw,
	bar_page_act,
	NULL,
	NULL,
	NULL,
	bar_page_opened,
	bar_page_closed,
	bar_page_head,
	bar_page_head_act,
	NULL
};

/*
 * Tells whether the bar has the Bluetooth icon now (1) or not (0): the
 * service answers and has found a controller.
 */
int
kwl_bluetooth_bar_width(
	void)
{
	/* As last read. */
	bar_read();
	return bar_shown();
}

/*
 * Draws the icon in its 20-pixel square from x, and keeps where a click on
 * it opens the menu on this output's bar.
 */
void
kwl_bluetooth_draw_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t top,
	const float *ink)
{
	float colour[4];
	float accent[4];
	int32_t middle;
	unsigned connected;
	size_t index;
	int shown;

	/* Only with a controller. */
	shown = bar_shown();
	if (!shown)
		return;

	/* Where a click on this output's bar opens the menu (a little larger than the drawing). */
	kwl_plane_place(&bar_view.icons, server->view_output, x - 5, top);
	bar_view.icon_width = 30;
	bar_view.icon_height = KWL_GLASS_BAR - 6;
	if (!bar_view.icon_logged && server->view_output == KWL_PLANE_ANCHOR) {
		bar_view.icon_logged = 1U;
		printf("KWL BT icon x=%d y=%d width=%d height=%d\n", x - 5, top + 3, bar_view.icon_width, bar_view.icon_height);
	}

	/* While the menu is open, a pale back of the accent behind the icon it opened from. */
	middle = top + KWL_GLASS_BAR_MIDDLE;
	if (bar_view.open && bar_view.output == server->view_output) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.28f, accent);
		glass_draw_solid(server, command, (float)(x - 5), (float)(middle - 14), (float)bar_view.icon_width, 28.0f, 7.0f, accent);
	}

	/* The rune: dark while on, pale otherwise. */
	memcpy(colour, ink, sizeof(colour));
	if (bar_view.state.state != KL_BACKEND_BT_ON)
		colour[3] *= 0.35f;
	glass_draw_icon(server, command, GLASS_ICON_BLUETOOTH, x, middle - 10, 20U, colour);

	/* A dot at each side while a device is connected. */
	connected = 0U;
	for (index = 0; index < bar_view.count; index++) {
		if (bar_view.devices[index].connected)
			connected = 1U;
	}

	/* Drawn while on. */
	if (connected && bar_view.state.state == KL_BACKEND_BT_ON) {
		glass_draw_solid(server, command, (float)(x + 2), (float)(middle - 1), 3.0f, 3.0f, 1.5f, ink);
		glass_draw_solid(server, command, (float)(x + 16), (float)(middle - 1), 3.0f, 3.0f, 1.5f, ink);
	}
}

/* Draws the open menu under the icon: its shadow, its glass and its rows, the row under the pointer lit. */
void
kwl_bluetooth_draw_menu(
	struct kwl_server *server,
	struct kwl_list *command)
{
	struct glass_shape shape;
	const struct bar_row *over;
	unsigned index;

	/* Only an open menu, on the output whose bar opened it. */
	if (!bar_view.open || bar_view.output != server->view_output)
		return;

	/* The rows for the state last read. */
	bar_layout(server);

	/* The shadow. */
	glass_shape_init(&shape, (float)bar_view.menu_x, (float)bar_view.menu_y + 6.0f, (float)BAR_MENU_WIDTH, (float)bar_view.menu_height);
	shape.quad[0] -= 40.0f;
	shape.quad[1] -= 40.0f;
	shape.quad[2] += 80.0f;
	shape.quad[3] += 80.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = BAR_MENU_RADIUS;
	shape.soft = 18.0f;
	shape.color[0] = 0.10f;
	shape.color[1] = 0.18f;
	shape.color[2] = 0.35f;
	shape.color[3] = 0.24f;
	glass_shape_draw(server, command, &shape);

	/* The glass, as white as the network's menu. */
	glass_shape_init(&shape, (float)bar_view.menu_x, (float)bar_view.menu_y, (float)BAR_MENU_WIDTH, (float)bar_view.menu_height);
	shape.mode = MODE_GLASS;
	shape.radius = BAR_MENU_RADIUS;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.86f;
	shape.edge = 0.85f;
	glass_shape_draw(server, command, &shape);

	/* Each row, the one under the pointer lit when it acts. */
	over = bar_row_at(server->pointer_x, server->pointer_y);
	for (index = 0; index < bar_view.row_count; index++) {
		const struct bar_row *row = &bar_view.rows[index];
		int32_t row_top = bar_view.menu_y + row->y;
		if (bar_acts(row))
			kwl_hover_probe(server, bar_view.menu_x, row_top, BAR_MENU_WIDTH, row->height);
		bar_draw_row(server, command, row, row_top, over == row);
	}
}

/*
 * Handles a pointer button: a press on the icon opens or closes the menu;
 * while it is open, a press on a row acts on it and a press elsewhere
 * closes it.  Returns 1 when the button was Bluetooth's.
 */
int
kwl_bluetooth_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	const struct bar_row *row;
	int inside;

	/* With the menu closed, only a left press on the icon. */
	if (!bar_view.open) {
		if (state == 0U || button != KWL_BUTTON_LEFT)
			return 0;
		inside = bar_in_icon(server->pointer_output, server->pointer_x, server->pointer_y);
		if (!inside)
			return 0;
		if (kwl_input_alt_held(server))
			return 0;
		bar_view.output = server->pointer_output;
		bar_open(server);
		return 1;
	}

	/* While it is open, releases are the menu's. */
	if (state == 0U)
		return 1;

	/* A press on the icon, on any output's bar, closes it. */
	inside = bar_in_icon(server->pointer_output, server->pointer_x, server->pointer_y);
	if (inside) {
		bar_close(server, "icon");
		return 1;
	}

	/* A press outside the menu closes it and goes no further. */
	if (server->pointer_x < bar_view.menu_x ||
	    server->pointer_x >= bar_view.menu_x + BAR_MENU_WIDTH ||
	    server->pointer_y < bar_view.menu_y ||
	    server->pointer_y >= bar_view.menu_y + bar_view.menu_height) {
		bar_close(server, "outside");
		return 1;
	}

	/* A left press on a row that acts. */
	row = bar_row_at(server->pointer_x, server->pointer_y);
	if (row != NULL && button == KWL_BUTTON_LEFT)
		bar_act(server, row);
	return 1;
}

/*
 * Gives the status panel Bluetooth's row (status-panel.c, WS192): whether
 * the controller can be switched, the switch's position, and its state in
 * words.
 */
void
kwl_bluetooth_panel_state(
	unsigned *usable,
	unsigned *on,
	char *text,
	size_t size)
{
	/* A controller that is on or off can be switched. */
	*usable = 0U;
	if (bar_view.state.reachable &&
	    (bar_view.state.state == KL_BACKEND_BT_ON ||
	     bar_view.state.state == KL_BACKEND_BT_OFF))
		*usable = 1U;

	/* The switch as the menu draws it, and the state. */
	*on = bar_switch_on();
	if (bar_view.state.state == KL_BACKEND_BT_ON) {
		(void)snprintf(text, size, "%s", kl_tr("On"));
	} else {
		(void)snprintf(text, size, "%s", bar_state_text());
	}
}

/* Turns Bluetooth on or off from the status panel, as the menu's switch does. */
void
kwl_bluetooth_panel_switch(
	struct kwl_server *server)
{
	unsigned request;
	unsigned usable;
	unsigned on;
	char text[96];
	int error;

	/* Nothing to switch without a controller that is on or off. */
	kwl_bluetooth_panel_state(&usable, &on, text, sizeof(text));
	if (!usable)
		return;

	/* The other position, held until the state agrees, as the menu's switch asks it. */
	on = !on;
	request = KL_BACKEND_BT_POWER_OFF;
	if (on)
		request = KL_BACKEND_BT_POWER_ON;
	error = kwl_bluetooth_bar_request(request, NULL, 0U);
	printf("KWL BT bar panel switch on=%u error=%d\n", on, error);
	if (error == 0) {
		bar_view.switch_wanted = on;
		bar_view.switch_until = kwl_milliseconds() + BAR_SWITCH_HOLD_MS;
	}

	/* The switch shows its new position at once, and a request not sent says so. */
	bar_note_failure(server, error);
}

/* Opens Bluetooth's menu on an output's bar from the status panel, as a press on the icon does. */
void
kwl_bluetooth_panel_open(
	struct kwl_server *server,
	unsigned slot)
{
	/* The menu under the icon of that output's bar. */
	bar_view.output = slot;
	bar_open(server);
}

/* Handles a key while the menu is open: Esc closes it, and the others are the menu's too.  Returns 1 when the key was Bluetooth's. */
int
kwl_bluetooth_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	/* A closed menu takes no key. */
	if (!bar_view.open)
		return 0;

	/* Esc, pressed, closes it and suppresses its matching release. */
	if (key == BAR_KEY_ESC && state != 0U) {
		bar_close(server, "key");
		kwl_bar_popups_esc_suppress();
	}
	return 1;
}

/* Follows the pointer while the menu is open (the row under it is lit).  Returns 1 when the motion was the menu's. */
int
kwl_bluetooth_motion(
	struct kwl_server *server)
{
	(void)server;

	/* A closed menu does not follow the pointer. */
	if (!bar_view.open)
		return 0;
	return 1;
}

/*
 * Gives the place on the desktop Bluetooth's menu and its shadow cover.
 * Returns 0 when it is closed.
 */
int
kwl_bluetooth_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	memset(box, 0, sizeof(*box));
	if (!bar_view.open)
		return 0;

	/* Laid out as it draws. */
	bar_layout(server);
	kwl_overlay_box_add_shadowed(box, bar_view.menu_x, bar_view.menu_y, BAR_MENU_WIDTH, (uint32_t)bar_view.menu_height, 6, 40);

	/* Succeeded: the menu's place. */
	return 1;
}

/* Tells whether the menu is open. */
int
kwl_bluetooth_is_open(
	void)
{
	/* Open. */
	if (bar_view.open)
		return 1;
	return 0;
}

/*
 * Dismisses the Bluetooth menu when open.
 */
void
kwl_bluetooth_dismiss(
	struct kwl_server *server,
	const char *via)
{
	if (!bar_view.open)
		return;
	bar_close(server, via);
}

/*
 * Returns the output slot the Bluetooth menu is open on, or KWL_PLANE_SLOTS.
 */
unsigned
kwl_bluetooth_open_output(
	void)
{
	if (!bar_view.open)
		return KWL_PLANE_SLOTS;
	return bar_view.output;
}

/*
 * Looks after the bar once a pass: the answer to the bar's request (a
 * failure kept for the menu), the switch let go once the state agrees,
 * and the menu closed by the lock or by the controller going.
 */
void
kwl_bluetooth_bar_tick(
	struct kwl_server *server)
{
	int answered;
	int shown;
	int error;

	/* The answer to the bar's last request. */
	error = 0;
	answered = kwl_bluetooth_bar_answer(&error);
	if (answered) {
		bar_view.failure[0] = '\0';
		if (error != 0) {
			(void)snprintf(bar_view.failure, sizeof(bar_view.failure), "%s", kl_tr("The request failed."));
			bar_view.switch_until = 0U;
		}

		/* Logged, and drawn again; no row waits any more. */
		printf("KWL BT bar answer error=%d\n", error);
		bar_view.pending_index = 0U;
		server->dirty = 1;
	}

	/* The popup's page. */
	if (bar_view.page_open)
		bar_page_tick(server);

	/* Only an open menu from here. */
	if (!bar_view.open)
		return;

	/* The lock, the login screen, or no controller any more: the menu goes. */
	bar_read();
	shown = bar_shown();
	if (server->locked || server->greeter || !shown)
		bar_close(server, "state");
}

/* Reads the state and the devices as bluetooth-shell.c last had them. */
static void
bar_read(
	void)
{
	size_t count;

	/* The state and the devices that fit. */
	count = kwl_bluetooth_view(&bar_view.state, bar_view.devices, KL_BACKEND_BT_DEVICES_MAX);
	if (count > KL_BACKEND_BT_DEVICES_MAX)
		count = KL_BACKEND_BT_DEVICES_MAX;
	bar_view.count = count;
}

/* Tells whether the icon shows: the service answers and has a controller. */
static int
bar_shown(
	void)
{
	/* No service, or no controller. */
	if (!bar_view.state.reachable)
		return 0;
	if (bar_view.state.state == KL_BACKEND_BT_ABSENT || bar_view.state.state == KL_BACKEND_BT_NONE)
		return 0;
	return 1;
}

/* Opens the menu, watching the state while it is open. */
static void
bar_open(
	struct kwl_server *server)
{
	/* Only one bar popup at a time. */
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_BLUETOOTH, "other");

	/* Open, a failure of before forgotten. */
	bar_view.open = 1U;
	bar_view.logged_layout = 0U;
	bar_view.failure[0] = '\0';
	if (!bar_view.page_open)
		kwl_bluetooth_bar_watch(1U);
	server->dirty = 1;
	printf("KWL BT bar open\n");
}

/* Closes the menu, no longer watching unless the page shows. */
static void
bar_close(
	struct kwl_server *server,
	const char *via)
{
	/* Closed, no longer watching. */
	bar_view.open = 0U;
	if (!bar_view.page_open)
		kwl_bluetooth_bar_watch(0U);
	server->dirty = 1;
	printf("KWL BT bar close via=%s\n", via);
}

/*
 * Lays out the rows from the state last read, under the icon of the bar
 * it opened from: the switch, the state, the paired devices, the
 * settings and a failure.
 */
static void
bar_layout(
	struct kwl_server *server)
{
	struct kwl_plane_rect output;
	unsigned listed;
	unsigned hidden;
	size_t index;
	int32_t icon_x;
	int32_t top;
	int placed;
	char number[16];
	char text[160];

	/* The state as last read. */
	bar_read();
	bar_view.row_count = 0U;
	bar_view.menu_height = BAR_MENU_PADDING;

	/* The switch when the service can turn the controller off, and the state when it is not on. */
	if ((bar_view.state.features & KL_BACKEND_BT_CAN_POWER) != 0U)
		bar_add_row(BAR_ROW_SWITCH, "Bluetooth", BAR_ROW_HEIGHT, 0U);
	if (bar_view.state.state != KL_BACKEND_BT_ON)
		bar_add_row(BAR_ROW_NOTE, bar_state_text(), BAR_NOTE_HEIGHT, 0U);
	bar_add_row(BAR_ROW_SEPARATOR, "", BAR_SEPARATOR, 0U);

	/* The paired devices, as many as the menu lists. */
	listed = 0U;
	hidden = 0U;
	for (index = 0; index < bar_view.count; index++) {
		if (!bar_view.devices[index].paired)
			continue;
		if (listed >= BAR_DEVICES_MAX) {
			hidden++;
			continue;
		}

		/* Its row. */
		bar_add_row(BAR_ROW_DEVICE, bar_view.devices[index].name, BAR_ROW_HEIGHT, (unsigned)index);
		listed++;
	}

	/* None, or more than the menu lists. */
	if (listed == 0U)
		bar_add_row(BAR_ROW_NOTE, kl_tr("No paired devices"), BAR_NOTE_HEIGHT, 0U);
	if (hidden > 0U) {
		(void)snprintf(number, sizeof(number), "%u", hidden);
		(void)kl_tr_format(text, sizeof(text), kl_tr("{1} more in Settings"), number, (const char *)NULL);
		bar_add_row(BAR_ROW_NOTE, text, BAR_NOTE_HEIGHT, 0U);
	}

	/* The settings, and a failure. */
	bar_add_row(BAR_ROW_SEPARATOR, "", BAR_SEPARATOR, 0U);
	bar_add_row(BAR_ROW_SETTINGS, kl_tr("Bluetooth Settings..."), BAR_ROW_HEIGHT, 0U);
	bar_add_failure(server);
	bar_view.menu_height += BAR_MENU_PADDING;

	/* Under the icon, inside its output. */
	(void)kwl_output_rect(server, bar_view.output, &output);
	placed = kwl_plane_placed(&bar_view.icons, bar_view.output, &icon_x, &top);
	if (!placed) {
		icon_x = output.x;
		top = output.y;
	}

	/* Its right edge a little in from the icon's, inside the output. */
	bar_view.menu_x = icon_x + bar_view.icon_width - BAR_MENU_WIDTH + 60;
	if (bar_view.menu_x + BAR_MENU_WIDTH > output.x + (int32_t)output.width - 8)
		bar_view.menu_x = output.x + (int32_t)output.width - 8 - BAR_MENU_WIDTH;
	if (bar_view.menu_x < output.x + 8)
		bar_view.menu_x = output.x + 8;
	bar_view.menu_y = top + KWL_GLASS_BAR + 6;

	/* A new layout is logged for the tests that click the rows. */
	bar_log_layout();
}

/* Adds a failure as notes: as many lines as it takes, the last cut where it is drawn. */
static void
bar_add_failure(
	struct kwl_server *server)
{
	char line[sizeof(bar_view.failure)];
	size_t start[BAR_FAILURE_LINES];
	size_t length[BAR_FAILURE_LINES];
	unsigned lines;
	unsigned index;

	/* Nothing failed. */
	if (bar_view.failure[0] == '\0')
		return;

	/* A note for each line. */
	lines = kwl_text_wrap(server, SIZE_BAR, bar_view.failure, BAR_MENU_WIDTH - 28, BAR_FAILURE_LINES, start, length);
	for (index = 0; index < lines; index++) {
		(void)snprintf(line, sizeof(line), "%.*s", (int)length[index], bar_view.failure + start[index]);
		bar_add_row(BAR_ROW_NOTE, line, BAR_NOTE_HEIGHT, 0U);
	}
}

/* Adds a row under the last. */
static void
bar_add_row(
	enum bar_row_kind kind,
	const char *text,
	int32_t height,
	unsigned device)
{
	struct bar_row *row;

	/* No room. */
	if (bar_view.row_count >= BAR_ROWS_MAX)
		return;

	/* The row. */
	row = &bar_view.rows[bar_view.row_count++];
	row->kind = kind;
	(void)snprintf(row->text, sizeof(row->text), "%s", text);
	row->y = bar_view.menu_height;
	row->height = height;
	row->device = device;
	bar_view.menu_height += height;
}

/*
 * Acts on a row: the switch turns the controller on or off, a device is
 * connected or disconnected, the settings start Settings on its page.
 */
static void
bar_act(
	struct kwl_server *server,
	const struct bar_row *row)
{
	const struct kl_backend_bluetooth_device *device;
	unsigned request;
	unsigned on;
	int error;
	int acts;

	/* Only a row that acts. */
	acts = bar_acts(row);
	if (!acts)
		return;
	printf("KWL BT bar act row=%u kind=%d\n", (unsigned)(row - bar_view.rows), (int)row->kind);

	/* Settings, on its Bluetooth page; the menu goes. */
	if (row->kind == BAR_ROW_SETTINGS) {
		error = kwl_spawn(server, BAR_SETTINGS_COMMAND, bar_settings_started, NULL);
		if (error != 0)
			printf("KWL BT bar settings pid=-1 errno=%d\n", error);
		bar_close(server, "settings");
		return;
	}

	/* The switch: the other position, held until the state agrees. */
	error = 0;
	if (row->kind == BAR_ROW_SWITCH) {
		on = !bar_switch_on();
		request = KL_BACKEND_BT_POWER_OFF;
		if (on)
			request = KL_BACKEND_BT_POWER_ON;
		error = kwl_bluetooth_bar_request(request, NULL, 0U);
		if (error == 0) {
			bar_view.switch_wanted = on;
			bar_view.switch_until = kwl_milliseconds() + BAR_SWITCH_HOLD_MS;
		}
	}

	/* A device: connected or disconnected; a request not sent is said by it. */
	if (row->kind == BAR_ROW_DEVICE) {
		device = &bar_view.devices[row->device];
		(void)bar_request_device(server, device);
		return;
	}

	/* A request of the switch that could not be sent says so. */
	bar_note_failure(server, error);
}

/*
 * Asks the service to connect a device, or to disconnect a connected one,
 * and says it when the request could not be sent.  Returns 0, or the errno
 * value of the sending.
 */
static int
bar_request_device(
	struct kwl_server *server,
	const struct kl_backend_bluetooth_device *device)
{
	unsigned request;
	int error;

	/* The other way round from what it is now. */
	request = KL_BACKEND_BT_CONNECT;
	if (device->connected)
		request = KL_BACKEND_BT_DISCONNECT;
	error = kwl_bluetooth_bar_request(request, device->address, device->type);

	/* A request that could not be sent says so. */
	bar_note_failure(server, error);

	/* Reports how the sending went. */
	return error;
}

/* Keeps the words of a request that could not be sent (forgetting those of before), and draws again. */
static void
bar_note_failure(
	struct kwl_server *server,
	int error)
{
	/* A busy service asks for another try; any other failure is said as one. */
	bar_view.failure[0] = '\0';
	if (error == EBUSY)
		(void)snprintf(bar_view.failure, sizeof(bar_view.failure), "%s", kl_tr("Bluetooth is busy. Try again."));
	else if (error != 0)
		(void)snprintf(bar_view.failure, sizeof(bar_view.failure), "%s", kl_tr("The request failed."));

	/* Shown at once. */
	server->dirty = 1;
}

/* Gives the row a point is on, when it acts. */
static const struct bar_row *
bar_row_at(
	int32_t x,
	int32_t y)
{
	const struct bar_row *row;
	unsigned index;
	int32_t top;
	int acts;

	/* Outside the menu's width, nothing. */
	if (!bar_view.open)
		return NULL;
	if (x < bar_view.menu_x || x >= bar_view.menu_x + BAR_MENU_WIDTH)
		return NULL;

	/* The row the point is in. */
	for (index = 0; index < bar_view.row_count; index++) {
		row = &bar_view.rows[index];
		top = bar_view.menu_y + row->y;
		if (y < top || y >= top + row->height)
			continue;
		acts = bar_acts(row);
		if (acts)
			return row;
		return NULL;
	}

	/* The padding. */
	return NULL;
}

/* Tells whether a row acts: the switch, the settings, and a device when the service connects them. */
static int
bar_acts(
	const struct bar_row *row)
{
	/* Each kind. */
	if (row->kind == BAR_ROW_SWITCH || row->kind == BAR_ROW_SETTINGS)
		return 1;
	if (row->kind == BAR_ROW_DEVICE && (bar_view.state.features & KL_BACKEND_BT_CAN_CONNECT) != 0U && bar_view.state.state == KL_BACKEND_BT_ON)
		return 1;
	return 0;
}

/* Tells whether a point is on the icon as last drawn on an output's bar. */
static int
bar_in_icon(
	unsigned slot,
	int32_t x,
	int32_t y)
{
	int32_t icon_x;
	int32_t top;
	int placed;
	int shown;

	/* Not shown, or never drawn on that output's bar. */
	shown = bar_shown();
	if (!shown)
		return 0;
	placed = kwl_plane_placed(&bar_view.icons, slot, &icon_x, &top);
	if (!placed)
		return 0;

	/* Its rectangle, a little in from the bar's top and bottom. */
	if (x < icon_x || x >= icon_x + bar_view.icon_width)
		return 0;
	if (y < top + 3 || y >= top + 3 + bar_view.icon_height)
		return 0;
	return 1;
}

/* Tells the switch's position: the one asked while it holds, else the user's switch as the service has it. */
static unsigned
bar_switch_on(
	void)
{
	uint64_t now;

	/* Asked a moment ago, and the state does not agree yet. */
	now = kwl_milliseconds();
	if (now < bar_view.switch_until && bar_view.state.power != bar_view.switch_wanted)
		return bar_view.switch_wanted;
	if (bar_view.state.power)
		return 1U;
	return 0U;
}

/* Gives the words for a state that is not on. */
static const char *
bar_state_text(
	void)
{
	/* Each state. */
	switch (bar_view.state.state) {
	case KL_BACKEND_BT_OFF:
		return kl_tr("Bluetooth is off");
	case KL_BACKEND_BT_STARTING:
		return kl_tr("Starting...");
	case KL_BACKEND_BT_FIRMWARE:
		return kl_tr("Adapter firmware is missing");
	case KL_BACKEND_BT_UNSUPPORTED:
		return kl_tr("Adapter not supported");
	default:
		return kl_tr("Bluetooth is not available");
	}
}

/* Logs the rows' places when they change, for the tests that click them. */
static void
bar_log_layout(
	void)
{
	const struct bar_row *row;
	uint64_t checksum;
	unsigned index;
	size_t at;

	/* A checksum of the rows' kinds, places and texts, and of the menu's place. */
	checksum = 1469598103934665603ULL;
	for (index = 0; index < bar_view.row_count; index++) {
		row = &bar_view.rows[index];
		checksum = (checksum ^ (uint64_t)row->kind) * 1099511628211ULL;
		checksum = (checksum ^ (uint64_t)(uint32_t)row->y) * 1099511628211ULL;
		for (at = 0; row->text[at] != '\0'; at++)
			checksum = (checksum ^ (unsigned char)row->text[at]) * 1099511628211ULL;
	}

	/* And the menu's place. */
	checksum = (checksum ^ (uint64_t)(uint32_t)bar_view.menu_x) * 1099511628211ULL;

	/* Only a layout not logged yet. */
	if (checksum == bar_view.logged_layout)
		return;
	bar_view.logged_layout = checksum;

	/* Each row, with its rectangle. */
	printf("KWL BT menu x=%d y=%d width=%d height=%d rows=%u\n", bar_view.menu_x, bar_view.menu_y, BAR_MENU_WIDTH, bar_view.menu_height, bar_view.row_count);
	for (index = 0; index < bar_view.row_count; index++) {
		row = &bar_view.rows[index];
		printf("KWL BT row index=%u kind=%d x=%d y=%d width=%d height=%d text=%s\n", index, (int)row->kind,
		    bar_view.menu_x, bar_view.menu_y + row->y, BAR_MENU_WIDTH, row->height, row->text);
	}
}

/* Draws one row: a separator, a note, the switch, a device (connected ones say so) or the settings, lit when the pointer is on it. */
static void
bar_draw_row(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct bar_row *row,
	int32_t top,
	unsigned over)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float soft[4] = { 0.40f, 0.46f, 0.56f, 1.0f };
	static const float line[4] = { 0.12f, 0.16f, 0.24f, 0.16f };
	const struct kl_backend_bluetooth_device *device;
	const char *status;
	float accent[4];
	float ink[4];
	int32_t left;
	int32_t right;
	int32_t middle;
	int32_t baseline;
	int32_t width;
	unsigned kept;

	/* The row's edges, its middle and the text's baseline. */
	left = bar_view.menu_x;
	right = bar_view.menu_x + BAR_MENU_WIDTH - 14;
	middle = top + row->height / 2;
	baseline = middle + 5;

	/* A separator is a thin line. */
	if (row->kind == BAR_ROW_SEPARATOR) {
		glass_draw_solid(server, command, (float)(left + 12), (float)(top + row->height / 2), (float)(BAR_MENU_WIDTH - 24), 1.0f, 0.0f, line);
		return;
	}

	/* A note is soft text. */
	if (row->kind == BAR_ROW_NOTE) {
		glass_draw_text(server, command, SIZE_BAR, left + 14, baseline, row->text, BAR_MENU_WIDTH - 28, soft);
		return;
	}

	/* The lit row is a band of the accent with its ink, as they are. */
	memcpy(ink, dark, sizeof(ink));
	kept = server->keep_colours;
	if (over) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, accent);
		kwl_accent_colour(server, server->dark, KWL_ACCENT_INK, 1.0f, ink);
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)(left + 5), (float)(top + 1), (float)(BAR_MENU_WIDTH - 10), (float)(row->height - 2), 6.0f, accent);
	}

	/* The switch's row: its label, then the switch at the right. */
	if (row->kind == BAR_ROW_SWITCH) {
		glass_draw_text(server, command, SIZE_TITLE, left + 14, baseline + 1, row->text, 160, ink);
		kwl_accent_done(server, kept);
		bar_draw_switch(server, command, right, middle, bar_switch_on());
		return;
	}

	/* A device: its name, and at the right whether it is connected (the action it would take when lit). */
	if (row->kind == BAR_ROW_DEVICE) {
		device = &bar_view.devices[row->device];
		status = "";
		if (device->connected)
			status = kl_tr("Connected");
		if (over && device->connected)
			status = kl_tr("Disconnect");
		if (over && !device->connected)
			status = kl_tr("Connect");
		width = glass_text_width(server, SIZE_BAR, status);
		glass_draw_text(server, command, SIZE_BAR, left + 14, baseline, row->text, BAR_MENU_WIDTH - 40 - width, ink);
		if (over)
			glass_draw_text(server, command, SIZE_BAR, right - width, baseline, status, width + 2, ink);
		kwl_accent_done(server, kept);
		if (!over)
			glass_draw_text(server, command, SIZE_BAR, right - width, baseline, status, width + 2, soft);
		return;
	}

	/* The settings: plain text in the row's ink. */
	glass_draw_text(server, command, SIZE_BAR, left + 14, baseline, row->text, BAR_MENU_WIDTH - 28, ink);
	kwl_accent_done(server, kept);
}

/* Draws the switch ending at right: a pill, of the accent when on, with its knob. */
static void
bar_draw_switch(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t right,
	int32_t middle,
	unsigned on)
{
	static const float grey[4] = { 0.62f, 0.66f, 0.72f, 1.0f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	float accent[4];
	unsigned kept;
	int32_t x;

	/* Off: a grey pill with its knob at the left. */
	x = right - 36;
	if (!on) {
		glass_draw_solid(server, command, (float)x, (float)(middle - 10), 36.0f, 20.0f, 10.0f, grey);
		glass_draw_solid(server, command, (float)(x + 2), (float)(middle - 8), 16.0f, 16.0f, 8.0f, white);
		return;
	}

	/* On: a pill of the accent with its knob at the right, as they are. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, accent);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)x, (float)(middle - 10), 36.0f, 20.0f, 10.0f, accent);
	glass_draw_solid(server, command, (float)(x + 18), (float)(middle - 8), 16.0f, 16.0f, 8.0f, white);
	kwl_accent_done(server, kept);
}

/* Logs Settings' start from the menu (its process ID, or -1 and the errno). */
static void
bar_settings_started(
	struct kwl_server *server,
	pid_t pid,
	int error,
	void *context)
{
	/* The line the tests read. */
	(void)server;
	(void)context;
	if (error != 0) {
		printf("KWL BT bar settings pid=-1 errno=%d\n", error);
		return;
	}

	/* Reports the settings program started. */
	printf("KWL BT bar settings pid=%ld\n", (long)pid);
}

/*
 * Looks after the page once a pass: a popup whose controller went goes back
 * to the controls, and a row that has waited too long for an answer is let
 * go.
 */
static void
bar_page_tick(
	struct kwl_server *server)
{
	uint64_t now;
	int shown;

	/* No controller any more. */
	bar_read();
	shown = bar_shown();
	if (!shown) {
		kwl_status_panel_go(server, KWL_STATUS_CONTROLS);
		return;
	}

	/* Nothing waits. */
	if (bar_view.pending_index == 0U)
		return;

	/* The answer may still come. */
	now = kwl_milliseconds();
	if (now - bar_view.pending_ms < BAR_PAGE_WAIT_MS)
		return;

	/* Long enough: the row as the state has it. */
	bar_view.pending_index = 0U;
	kwl_status_panel_damage_page(server, KWL_STATUS_BLUETOOTH);
}

/*
 * Lays out a pane of the page from the state last read: at the left the
 * connected devices and a failure, or the state alone when it is not on; at
 * the right the other paired devices.
 */
static void
bar_page_rows(
	struct kwl_server *server,
	unsigned pane,
	int32_t width)
{
	const struct kl_backend_bluetooth_device *device;
	char line[sizeof(bar_view.failure)];
	size_t start[BAR_FAILURE_LINES];
	size_t length[BAR_FAILURE_LINES];
	unsigned connected;
	unsigned listed;
	unsigned lines;
	unsigned index;

	/* The state as last read. */
	bar_read();
	bar_view.page_row_count = 0U;
	bar_view.page_height = 0;

	/* The heading of each pane; without a controller that is on, the state stands at the left alone. */
	connected = pane == 0U;
	if (pane != 0U)
		bar_page_add_row(BAR_PAGE_HEADING, kl_tr("Other Devices"), KWL_STATUS_HEADING, 0U);
	else if (bar_view.state.state != KL_BACKEND_BT_ON)
		bar_page_add_row(BAR_PAGE_NOTE, bar_state_text(), KWL_STATUS_ROW, 0U);
	else
		bar_page_add_row(BAR_PAGE_HEADING, kl_tr("Connected Devices"), KWL_STATUS_HEADING, 0U);

	/* The paired devices of the pane's kind, all of them; none while not on. */
	listed = 0U;
	if (bar_view.state.state == KL_BACKEND_BT_ON) {
		for (index = 0U; index < bar_view.count; index++) {
			device = &bar_view.devices[index];
			if (!device->paired || (device->connected != 0U) != connected)
				continue;
			bar_page_add_row(BAR_PAGE_DEVICE, device->name, KWL_STATUS_ROW, index);
			listed++;
		}

		/* None of that kind. */
		if (listed == 0U && connected)
			bar_page_add_row(BAR_PAGE_NOTE, kl_tr("Nothing connected"), KWL_STATUS_ROW, 0U);
		else if (listed == 0U)
			bar_page_add_row(BAR_PAGE_NOTE, kl_tr("No other devices"), KWL_STATUS_ROW, 0U);
	}

	/* A failure is said under the left pane's rows, a few lines at most. */
	if (pane != 0U || bar_view.failure[0] == '\0')
		return;
	lines = kwl_text_wrap(server, SIZE_BAR, bar_view.failure, width - 2 * BAR_PAGE_INSET, BAR_FAILURE_LINES, start, length);
	for (index = 0U; index < lines; index++) {
		(void)snprintf(line, sizeof(line), "%.*s", (int)length[index], bar_view.failure + start[index]);
		bar_page_add_row(BAR_PAGE_ALERT, line, BAR_PAGE_LINE, 0U);
	}
}

/* Adds a row under the last of the pane. */
static void
bar_page_add_row(
	enum bar_page_kind kind,
	const char *text,
	int32_t height,
	unsigned device)
{
	struct bar_page_row *row;

	/* No room. */
	if (bar_view.page_row_count >= BAR_PAGE_ROWS_MAX)
		return;

	/* The row. */
	row = &bar_view.page_rows[bar_view.page_row_count++];
	row->kind = kind;
	(void)snprintf(row->text, sizeof(row->text), "%s", text);
	row->y = bar_view.page_height;
	row->height = height;
	row->device = device;
	bar_view.page_height += height;
}

/* Numbers a device's place by its address and type (32-bit FNV-1a), never 0, so that a press finds it in a list that changed. */
static unsigned
bar_page_number(
	const struct kl_backend_bluetooth_device *device)
{
	uint32_t hash;
	size_t at;

	/* Each byte of the address, then the type. */
	hash = 2166136261U;
	for (at = 0U; device->address[at] != '\0'; at++) {
		hash ^= (unsigned char)device->address[at];
		hash *= 16777619U;
	}
	hash ^= device->type;
	hash *= 16777619U;

	/* 0 stands for no device. */
	if (hash == 0U)
		hash = 1U;

	/* Succeeded: the number. */
	return hash;
}

/* Gives the icon of a kind of device. */
static unsigned
bar_page_icon(
	unsigned kind)
{
	/* Each kind the service tells apart. */
	switch (kind) {
	case KL_BACKEND_BT_KIND_KEYBOARD:
		return GLASS_ICON_KEYBOARD;
	case KL_BACKEND_BT_KIND_MOUSE:
		return GLASS_ICON_MOUSE;
	case KL_BACKEND_BT_KIND_AUDIO:
		return GLASS_ICON_HEADPHONES;
	case KL_BACKEND_BT_KIND_PHONE:
		return GLASS_ICON_PHONE;
	case KL_BACKEND_BT_KIND_COMPUTER:
		return GLASS_ICON_MONITOR;
	default:
		return GLASS_ICON_BLUETOOTH;
	}
}

/* Gives the page's title. */
static const char *
bar_page_title(void)
{
	/* Succeeded: the subject's name. */
	return kl_tr("Bluetooth");
}

/* Lists the places of a pane of the page that take a press: each device the service can connect. */
static void
bar_page_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	const struct bar_page_row *row;
	unsigned action;
	unsigned number;
	unsigned index;

	/* The pane's rows. */
	bar_page_rows(server, pane, width);
	list->height = bar_view.page_height;

	/* A service that cannot connect takes no press. */
	if ((bar_view.state.features & KL_BACKEND_BT_CAN_CONNECT) == 0U)
		return;

	/* The left disconnects, the right connects. */
	action = BAR_PAGE_CONNECT;
	if (pane == 0U)
		action = BAR_PAGE_DISCONNECT;
	for (index = 0U; index < bar_view.page_row_count; index++) {
		row = &bar_view.page_rows[index];
		if (row->kind != BAR_PAGE_DEVICE)
			continue;
		number = bar_page_number(&bar_view.devices[row->device]);
		(void)kwl_status_list_add(list, action, number, "device", 0, row->y, width, row->height);
	}
}

/* Draws a pane of the page from its rows. */
static void
bar_page_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	const struct bar_page_row *row;
	const float *colour;
	unsigned index;
	int32_t top;

	UNUSED_PARAMETER(list);

	/* The rows of the state last read. */
	bar_page_rows(server, pane, area->width);

	/* Each row seen in the pane. */
	for (index = 0U; index < bar_view.page_row_count; index++) {
		row = &bar_view.page_rows[index];
		top = area->y + row->y;
		if (top + row->height <= area->top || top >= area->top + area->height)
			continue;

		/* A heading and a device are drawn by their parts. */
		if (row->kind == BAR_PAGE_HEADING) {
			kwl_status_draw_heading(server, command, area, row->y, row->text);
			continue;
		}
		if (row->kind == BAR_PAGE_DEVICE) {
			bar_page_draw_device(server, command, area, row);
			continue;
		}

		/* A note is soft words, a failure warns, each in from the card's edge. */
		colour = kwl_status_soft;
		if (row->kind == BAR_PAGE_ALERT)
			colour = kwl_status_warning;
		glass_draw_text(server, command, SIZE_BAR, area->x + BAR_PAGE_INSET, top + row->height / 2 + 5, row->text, area->width - 2 * BAR_PAGE_INSET, colour);
	}
}

/* Draws a device's row: its icon and name, and its battery when connected; faint with dots while it waits. */
static void
bar_page_draw_device(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	const struct bar_page_row *row)
{
	const struct kl_backend_bluetooth_device *device;
	struct kwl_status_row shown;
	struct kwl_status_rect rect;
	char battery[16];
	unsigned number;

	/* The device of the row. */
	device = &bar_view.devices[row->device];
	memset(&shown, 0, sizeof(shown));
	shown.icon = bar_page_icon(device->kind);
	shown.name = row->text;
	shown.mark = GLASS_ICON_COUNT;

	/* A connected one tells its battery when it says it. */
	if (device->connected && device->battery >= 0) {
		(void)snprintf(battery, sizeof(battery), "%d%%", device->battery);
		shown.word = battery;
	}

	/* One that waits for the service is faint, with dots for its word. */
	number = bar_page_number(device);
	if (number == bar_view.pending_index) {
		shown.faint = 1U;
		shown.word = "\xe2\x80\xa6";
	}

	/* The row. */
	rect.x = 0;
	rect.y = row->y;
	rect.width = area->width;
	rect.height = row->height;
	kwl_status_draw_row(server, command, area, &rect, &shown);
}

/*
 * Takes a press let go on a device's row: asks to disconnect it at the
 * left, to connect it at the right.  A row that waits takes nothing, nor
 * does a device that went or turned over since the press.
 */
static void
bar_page_act(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x)
{
	const struct kl_backend_bluetooth_device *device;
	unsigned connected;
	unsigned number;
	size_t index;
	int error;

	UNUSED_PARAMETER(x);

	/* Still waiting for the answer. */
	if (item->index == bar_view.pending_index)
		return;

	/* The device now, as the press found it: connected at the left, not at the right. */
	bar_read();
	connected = item->action == BAR_PAGE_DISCONNECT;
	for (index = 0U; index < bar_view.count; index++) {
		device = &bar_view.devices[index];
		number = bar_page_number(device);
		if (number == item->index && device->paired && (device->connected != 0U) == connected)
			break;
	}
	if (index == bar_view.count)
		return;

	/* Asked; the row waits for the answer. */
	error = bar_request_device(server, &bar_view.devices[index]);
	if (error != 0)
		return;
	bar_view.pending_index = item->index;
	bar_view.pending_ms = kwl_milliseconds();
}

/* The page comes: a failure of before forgotten, the state read often. */
static void
bar_page_opened(
	struct kwl_server *server)
{
	UNUSED_PARAMETER(server);

	/* Only once until it goes. */
	if (bar_view.page_open)
		return;
	bar_view.page_open = 1U;
	bar_view.failure[0] = '\0';
	bar_view.pending_index = 0U;

	/* The menu, while open, watches already. */
	if (!bar_view.open)
		kwl_bluetooth_bar_watch(1U);
}

/* The page goes: no row waits, and the watching ends unless the menu shows. */
static void
bar_page_closed(
	struct kwl_server *server)
{
	UNUSED_PARAMETER(server);

	/* Only a page that came. */
	if (!bar_view.page_open)
		return;
	bar_view.page_open = 0U;
	bar_view.pending_index = 0U;

	/* The menu, while open, goes on watching. */
	if (!bar_view.open)
		kwl_bluetooth_bar_watch(0U);
}

/* Gives the head's switch, when the service can turn the controller off. */
static void
bar_page_head(
	struct kwl_server *server,
	struct kwl_status_head *head)
{
	char text[96];
	unsigned usable;
	unsigned on;

	UNUSED_PARAMETER(server);

	/* No switch without the power. */
	bar_read();
	head->kind = KWL_STATUS_HEAD_NONE;
	if ((bar_view.state.features & KL_BACKEND_BT_CAN_POWER) == 0U)
		return;

	/* The switch as the menu draws it, faint while it cannot be used. */
	kwl_bluetooth_panel_state(&usable, &on, text, sizeof(text));
	head->kind = KWL_STATUS_HEAD_SWITCH;
	head->usable = usable;
	head->on = on;
}

/* Turns Bluetooth on or off from the head's switch, as the menu's does. */
static void
bar_page_head_act(
	struct kwl_server *server)
{
	kwl_bluetooth_panel_switch(server);
}
