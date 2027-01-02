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
 * The controls are the Bluetooth page of the system indicator's popup
 * (kwl_status_bluetooth_page, status-panel.c): the connected devices at
 * the left, the other paired ones at the right, every one listed, and the
 * switch in the page's head.  A press on a row connects or disconnects it,
 * and the row waits, faint, until the service answers (or 10 seconds).  A
 * request that failed says so on a line under the connected devices until
 * the next one.  While the page shows the state is read often
 * (kwl_bluetooth_bar_watch).
 *
 * All of it comes through bluetooth-shell.c, which has libkeiland-backend's
 * Bluetooth: nothing here speaks to the service.
 * Log: "KWL BT bar answer ...", "KWL BT bar panel switch ...", "KWL BT icon ...".
 */

#include "kwl.h"
#include "glass.h"
#include "status-page.h"
#include "text-wrap.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* A parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The lines a failure takes at most. */
#define BAR_FAILURE_LINES	3

/* How long the switch keeps the position asked, for the state to agree. */
#define BAR_SWITCH_HOLD_MS	4000U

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
 * icon's place was logged, the switch's position asked and until when it
 * holds, the last failure, and the page of the popup: whether it shows,
 * the rows last laid out, and the device waiting for an answer (its
 * number, 0 for none) with when it was asked.
 */
static struct {
	struct kl_backend_bluetooth_state state;
	struct kl_backend_bluetooth_device devices[KL_BACKEND_BT_DEVICES_MAX];
	size_t count;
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
static unsigned bar_switch_on(void);
static const char *bar_state_text(void);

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
 * Gives what the bar's icon draws of the state as it is now, as a number that
 * changes when the drawing does: 0 without a controller (no icon), 1 while not
 * on, 2 on, 3 on with a device connected.
 */
unsigned
kwl_bluetooth_bar_look(
	void)
{
	size_t index;
	int shown;

	/* As last read. */
	bar_read();
	shown = bar_shown();
	if (!shown)
		return 0U;

	/* Pale while not on. */
	if (bar_view.state.state != KL_BACKEND_BT_ON)
		return 1U;

	/* The dots while a device is connected. */
	for (index = 0; index < bar_view.count; index++) {
		if (bar_view.devices[index].connected)
			return 3U;
	}

	/* Succeeded: on, nothing connected. */
	return 2U;
}

/*
 * Draws the icon in its 20-pixel square from x, and logs where it first
 * stood on the system bar.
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
	int32_t middle;
	unsigned connected;
	size_t index;
	int shown;

	/* Only with a controller. */
	shown = bar_shown();
	if (!shown)
		return;

	/* The icon's place on the system bar (a little larger than the drawing), logged once. */
	if (!bar_view.icon_logged && server->view_output == KWL_PLANE_ANCHOR) {
		bar_view.icon_logged = 1U;
		printf("KWL BT icon x=%d y=%d width=%d height=%d\n", x - 5, top + 3, 30, KWL_GLASS_BAR - 6);
	}

	/* The icon's middle on the bar. */
	middle = top + KWL_GLASS_BAR_MIDDLE;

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

	/* The switch's position, and the state. */
	*on = bar_switch_on();
	if (bar_view.state.state == KL_BACKEND_BT_ON) {
		(void)snprintf(text, size, "%s", kl_tr("On"));
	} else {
		(void)snprintf(text, size, "%s", bar_state_text());
	}
}

/* Turns Bluetooth on or off from the status panel's tile or the page's switch. */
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

	/* The other position, held until the state agrees. */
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

/*
 * Looks after the bar once a pass: the answer to the bar's request (a
 * failure kept for the page), the switch let go once the state agrees,
 * and the popup's page while it shows.
 */
void
kwl_bluetooth_bar_tick(
	struct kwl_server *server)
{
	int answered;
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

	/* The state read often while the page shows. */
	kwl_bluetooth_bar_watch(1U);
}

/* The page goes: no row waits, and the watching ends. */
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

	/* No more watching. */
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

	/* The switch's position, faint while it cannot be used. */
	kwl_bluetooth_panel_state(&usable, &on, text, sizeof(text));
	head->kind = KWL_STATUS_HEAD_SWITCH;
	head->usable = usable;
	head->on = on;
}

/* Turns Bluetooth on or off from the head's switch, as the tile does. */
static void
bar_page_head_act(
	struct kwl_server *server)
{
	kwl_bluetooth_panel_switch(server);
}
