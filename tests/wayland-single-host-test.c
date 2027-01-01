/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of one window at a time, always docked (--single):
 * userland/desktop/wayland/shell.c's layout rules, run on windows made here,
 * with the rest of the compositor faked.
 *
 * Every rule is checked with --single and, to show what changes, without it:
 * one window of the output is shown (with its dialogs), no request and no end
 * of a window floats the windows, a dialog is never docked, and every output
 * starts in the docked mode.  The system bar's pill of buttons has the one
 * that brings a window back left out with --single: the other two close the
 * room, and the hidden one takes no press.  The expected values are worked out
 * from these rules, not from the output.
 *
 *   sh tests/wayland-single-host-test.sh OUTDIR
 */

#include "userland/desktop/wayland/shell.c"

#include <stdio.h>

/* The windows of the check. */
#define TEST_WINDOWS 4U

/* The clients of the check. */
#define TEST_CLIENTS 2U

/* The one server whose rules are run. */
static struct kwl_server test_server;

/* The clients and the windows of the server, rebuilt for each case. */
static struct kwl_client test_client[TEST_CLIENTS];
static struct kwl_object test_window[TEST_WINDOWS];

/* The role and the image every window has: only that they are there is read. */
static struct kwl_object test_role;
static unsigned long long test_image;

/* The configures sent since the case began. */
static unsigned test_configures;

/* The boxes drawn since the case began. */
static unsigned test_boxes;

/* The hover probes recorded since the case began. */
static unsigned test_probes;

/* The checks made, and the checks failed. */
static unsigned test_checks;
static unsigned test_failures;

static void check(int condition, const char *what);
static void setup(unsigned single);
static void add(unsigned index, unsigned client, unsigned order);
static void case_hides(unsigned single);
static void case_goes(unsigned single);
static void case_requests(unsigned single);
static void case_leave(unsigned single);
static void case_dialog(unsigned single);
static void case_bar(unsigned single);
static void case_press(unsigned single);
static void case_begin(void);

/* Fake of App Home: closed. */
float
kwl_home_progress(
	struct kwl_server *server)
{
	(void)server;
	return 0.0f;
}

/* Fake of the desktop surface: no window is it. */
int
kwl_desktop_is(
	const struct kwl_object *surface)
{
	(void)surface;
	return 0;
}

/* Fake of the desktop's icons losing the keyboard. */
void
kwl_desktop_unfocus(
	struct kwl_server *server)
{
	(void)server;
}

/* Fake of the sheet's parent: no window is a sheet. */
struct kwl_object *
kwl_sheet_parent(
	const struct kwl_object *surface)
{
	(void)surface;
	return NULL;
}

/* Fake of a window's sheet: none. */
struct kwl_object *
kwl_sheet_of(
	const struct kwl_object *surface)
{
	(void)surface;
	return NULL;
}

/* Fake of the output a window is on. */
unsigned
kwl_window_output(
	struct kwl_object *surface)
{
	return surface->output;
}

/* Fake of a configure: counted. */
int
kwl_window_send_configure(
	struct kwl_object *surface)
{
	(void)surface;
	test_configures++;
	return 0;
}

/* Fake of the end of an output's arrangements. */
void
kwl_arrange_end_all(
	struct kwl_server *server,
	unsigned slot,
	const char *via)
{
	(void)server;
	(void)slot;
	(void)via;
}

/* Fake of an arranged window's move: none is arranged. */
int
kwl_arrange_move_start(
	struct kwl_server *server,
	struct kwl_object *surface,
	int32_t x,
	int32_t y)
{
	(void)server;
	(void)surface;
	(void)x;
	(void)y;
	return 0;
}

/* Fake of the accent colour of the hint's frame. */
void
kwl_accent_colour(
	const struct kwl_server *server,
	int dark_ground,
	unsigned part,
	float alpha,
	float *out)
{
	(void)server;
	(void)dark_ground;
	(void)part;
	(void)alpha;
	memset(out, 0, 4U * sizeof(*out));
}

/* Fake of an arranged window's glide: none glides. */
int
kwl_arrange_glide(
	struct kwl_server *server,
	const struct kwl_object *surface,
	int32_t body[4])
{
	(void)server;
	(void)surface;
	(void)body;
	return 0;
}

/* Fake of the half's hint: no window is at a side. */
int
kwl_half_hint(
	struct kwl_server *server,
	struct kwl_arrange_rect *frame)
{
	(void)server;
	(void)frame;
	return 0;
}

/* The highest shown window of an output on the desktop shown. */
struct kwl_object *
kwl_output_top_window(
	struct kwl_server *server,
	unsigned slot)
{
	struct kwl_object *top;
	struct kwl_object *window;
	unsigned index;

	top = NULL;

	/* The highest of the windows shown there. */
	for (index = 0U; index < TEST_WINDOWS; index++) {
		window = &test_window[index];
		if (!window->mapped ||
		    window->dead ||
		    window->minimized ||
		    window->output != slot ||
		    window->desktop != server->desktop)
			continue;
		if (top == NULL || window->map_order > top->map_order)
			top = window;
	}

	/* Reports the window in front, or none. */
	return top;
}

/* Fake of the window in front: the anchor's. */
struct kwl_object *
kwl_top_window(
	struct kwl_server *server)
{
	struct kwl_object *top;

	top = kwl_output_top_window(server, KWL_PLANE_ANCHOR);
	return top;
}

/* Fake of the keyboard's focus. */
void
kwl_seat_focus(
	struct kwl_server *server)
{
	(void)server;
}

/* Fake of a window's size: every image is 400 by 300. */
void
kwl_surface_size(
	const struct kwl_object *surface,
	uint32_t *width,
	uint32_t *height)
{
	(void)surface;
	*width = 400U;
	*height = 300U;
}

/* Fake of a window's geometry: every window is 400 by 300. */
void
kwl_decoration_geometry(
	const struct kwl_object *surface,
	uint32_t *width,
	uint32_t *height)
{
	(void)surface;
	*width = 400U;
	*height = 300U;
}

/* Fake of the clock. */
uint64_t
kwl_milliseconds(
	void)
{
	return 1000U;
}

/* Fake of the on-screen keyboard: it takes no room. */
void
kwl_keyboard_reserved(
	int32_t *right,
	int32_t *bottom)
{
	*right = 0;
	*bottom = 0;
}

/* Fake of the keyboard's room as it slides: none. */
void
kwl_keyboard_reserved_now(
	int32_t *right,
	int32_t *bottom)
{
	*right = 0;
	*bottom = 0;
}

/* Fake of an output's place: the anchor's, the whole screen. */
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

/* Fake of a solid box: counted. */
void
glass_draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	(void)server;
	(void)command;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)color;
	test_boxes++;
}

/* Fake of a shape. */
void
glass_shape_init(
	struct glass_shape *shape,
	float x,
	float y,
	float width,
	float height)
{
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	memset(shape, 0, sizeof(*shape));
}

/* Fake of a shape's drawing. */
void
glass_shape_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct glass_shape *shape)
{
	(void)server;
	(void)command;
	(void)shape;
}

/* Fake of the bar's date: a fixed one. */
void
kwl_language_date(
	const struct tm *local,
	int form,
	char *out,
	size_t size)
{
	(void)local;
	(void)form;
	(void)snprintf(out, size, "%s", "date");
}

/* Fake of a text's width. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	(void)text;
	return 100;
}

/* Fake of the input method's indicator: none shows. */
int32_t
kwl_ime_indicator_width(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

/* Fake of the removable media's icon: none shows. */
int32_t
kwl_media_width(
	void)
{
	return 0;
}

/* Fake of the screen recording's mark: none shows. */
int
kwl_record_mark_width(
	void)
{
	return 0;
}

/* Fake of the recording marks: none shows. */
int
kwl_recording_bar_width(
	void)
{
	return 0;
}

/* Fake of the online accounts' icon: none shows. */
int
kwl_online_bar_width(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

/* Fake of Bluetooth's icon: none shows. */
int
kwl_bluetooth_bar_width(
	void)
{
	return 0;
}

/* Fake of a hover probe: counted. */
void
kwl_hover_probe(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	(void)server;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	test_probes++;
}

int
main(void)
{
	unsigned single;

	/* Every line shows at once, so a crash tells which case it was in. */
	setvbuf(stdout, NULL, _IONBF, 0);

	/* Every rule with and without --single. */
	for (single = 0U; single <= 1U; single++) {
		case_hides(single);
		case_goes(single);
		case_requests(single);
		case_leave(single);
		case_dialog(single);
		case_bar(single);
		case_press(single);
	}

	/* The start of the desktop. */
	case_begin();

	/* Reports the count of the failures. */
	if (test_failures != 0U) {
		printf("wayland-single: FAIL %u of %u\n", test_failures, test_checks);
		return 1;
	}

	/* Succeeded: every rule holds. */
	printf("wayland-single: %u checks\n", test_checks);
	printf("wayland-single: PASS\n");
	return 0;
}

/* Records one check. */
static void
check(
	int condition,
	const char *what)
{
	test_checks++;
	if (condition)
		return;

	test_failures++;
	printf("FAIL: %s\n", what);
}

/*
 * Makes a server of three docked windows on the desktop shown, the third in
 * front: the first two of one client, the third of another.
 */
static void
setup(
	unsigned single)
{
	memset(&test_server, 0, sizeof(test_server));
	memset(test_client, 0, sizeof(test_client));
	memset(test_window, 0, sizeof(test_window));

	/* A desktop of the glass look, 1280 by 720. */
	test_server.glass = 1U;
	test_server.windowed = 1U;
	test_server.width = 1280U;
	test_server.height = 720U;
	test_server.single = single;
	test_server.layout_mode[KWL_PLANE_ANCHOR] = KWL_LAYOUT_DOCKED;

	/* Two clients, and their windows. */
	test_server.clients = &test_client[0];
	test_client[0].next = &test_client[1];
	add(0U, 0U, 1U);
	add(1U, 0U, 2U);
	add(2U, 1U, 3U);
	test_server.map_order = 3U;

	/* Nothing sent or drawn yet. */
	test_configures = 0U;
	test_boxes = 0U;
}

/* Puts a docked window of a client on the screen. */
static void
add(
	unsigned index,
	unsigned client,
	unsigned order)
{
	struct kwl_object *window;

	window = &test_window[index];
	memset(window, 0, sizeof(*window));
	window->kind = KWL_SURFACE;
	window->mapped = 1U;
	window->maximized = 1U;
	window->role = &test_role;
	window->id = index + 1U;
	window->map_order = order;
	window->client = &test_client[client];
	window->current = (void *)&test_image;
	window->restore_x = 200;
	window->restore_y = 200;
	window->restore_width = 400U;
	window->restore_height = 300U;

	/* In its client's list of objects. */
	window->next = test_client[client].objects;
	test_client[client].objects = window;
	test_client[client].server = &test_server;
	test_client[client].number = client + 1U;
}

/* The windows shown beside the window in front. */
static void
case_hides(
	unsigned single)
{
	int hidden;

	/* A second window of the front window's application: one at a time shows it no more. */
	setup(single);
	test_window[1].map_order = 4U;
	hidden = layout_hides(&test_server, &test_window[1]);
	check(hidden == 0, "the window in front shows");
	hidden = layout_hides(&test_server, &test_window[0]);
	check(hidden == (int)single, "a second window of the front application");
	hidden = layout_hides(&test_server, &test_window[2]);
	check(hidden == 1, "another application's window is hidden");

	/* A dialog over the window in front shows with it. */
	add(3U, 0U, 5U);
	test_window[3].maximized = 0U;
	test_window[3].parent_window = &test_window[1];
	hidden = layout_hides(&test_server, &test_window[3]);
	check(hidden == 0, "a dialog shows");
	hidden = layout_hides(&test_server, &test_window[1]);
	check(hidden == 0, "the parent under the dialog in front shows");
	hidden = layout_hides(&test_server, &test_window[0]);
	check(hidden == (int)single, "a window beside the dialog's parent");

	/* Two windows each the other's parent still answer. */
	setup(single);
	test_window[0].parent_window = &test_window[1];
	test_window[1].parent_window = &test_window[0];
	test_window[1].map_order = 4U;
	hidden = layout_hides(&test_server, &test_window[1]);
	check(hidden == 0, "a ring of parents: the window in front shows");

	/* The window behind in the ring answers too: an endless walk would meet the time limit. */
	(void)layout_hides(&test_server, &test_window[0]);
}

/* The window in front minimized, closed or sent to another desktop. */
static void
case_goes(
	unsigned single)
{
	unsigned way;
	unsigned docked;

	/* The three ways a window leaves the front. */
	for (way = 0U; way < 3U; way++) {
		setup(single);
		layout_follow(&test_server);
		check(test_server.dock_owner[0][0] == &test_window[2], "the window in front owns the desktop");

		/* Minimized by the person, closed by its client, or sent to another desktop. */
		if (way == 0U) {
			window_minimize(&test_server, &test_window[2]);
		} else if (way == 1U) {
			test_window[2].mapped = 0U;
			layout_follow(&test_server);
		} else {
			test_window[2].desktop = 1U;
			layout_follow(&test_server);
		}

		/* One at a time the docked mode stays; without it every window floats. */
		docked = 0U;
		if (single != 0U)
			docked = 1U;
		check(test_window[0].maximized == docked && test_window[1].maximized == docked, "the windows behind");
		if (single != 0U) {
			check(test_server.layout_mode[0] == KWL_LAYOUT_DOCKED, "the mode stays docked");
			check(test_server.dock_owner[0][0] == &test_window[1], "the next window owns the desktop");
		} else {
			check(test_server.layout_mode[0] == KWL_LAYOUT_WINDOWED, "the mode becomes windowed");
		}
	}
}

/* The client's requests and the bar's pull. */
static void
case_requests(
	unsigned single)
{
	/* Unmaximize of the window in front. */
	setup(single);
	kwl_glass_toplevel_request(&test_server, &test_window[2], KWL_TOPLEVEL_UNMAXIMIZE);
	if (single != 0U) {
		check(test_window[2].maximized == 1U, "unmaximize in front keeps it docked");
		check(test_configures == 1U, "unmaximize in front is answered by a configure");
		check(test_server.layout_mode[0] == KWL_LAYOUT_DOCKED, "unmaximize in front keeps the mode");
	} else {
		check(test_window[2].maximized == 0U, "unmaximize in front floats it");
		check(test_server.layout_mode[0] == KWL_LAYOUT_WINDOWED, "unmaximize in front ends the mode");
	}

	/* Unmaximize of a window behind. */
	setup(single);
	kwl_glass_toplevel_request(&test_server, &test_window[0], KWL_TOPLEVEL_UNMAXIMIZE);
	if (single != 0U) {
		check(test_window[0].maximized == 1U, "unmaximize behind keeps it docked");
		check(test_configures == 1U, "unmaximize behind is answered by a configure");
	} else {
		check(test_window[0].maximized == 0U, "unmaximize behind floats it");
	}
	check(test_server.layout_mode[0] == KWL_LAYOUT_DOCKED, "unmaximize behind keeps the mode");

	/* A move the client asks for. */
	setup(single);
	kwl_glass_toplevel_request(&test_server, &test_window[2], KWL_TOPLEVEL_MOVE);
	if (single != 0U) {
		check(test_server.drag == NULL, "a docked window does not move");
		check(test_window[2].maximized == 1U, "a move keeps it docked");
	} else {
		check(test_server.drag == &test_window[2], "a move takes the window off the dock");
		check(test_window[2].maximized == 0U, "a move floats it");
	}

	/* A press on a docked window's title in the system bar that went far. */
	setup(single);
	kwl_glass_press_move(&test_server, &test_window[2], 1U, 100, 10);
	if (single != 0U) {
		check(test_server.pull == NULL, "a docked title is not pulled");
	} else {
		check(test_server.pull == &test_window[2], "a docked title is pulled");
	}
}

/* The end of the docked mode, asked for a window and asked for none. */
static void
case_leave(
	unsigned single)
{
	unsigned docked;

	/* Asked to bring a window back. */
	setup(single);
	layout_leave(&test_server, KWL_PLANE_ANCHOR, &test_window[2], 100, 100, "button");
	docked = 0U;
	if (single != 0U)
		docked = 1U;
	check(test_window[2].maximized == docked, "the window asked back");
	check(test_window[0].maximized == docked, "a window behind the one asked back");
	if (single != 0U) {
		check(test_server.layout_mode[0] == KWL_LAYOUT_DOCKED, "the mode stays docked");
		check(test_configures == 0U, "nothing is told a new size");
	} else {
		check(test_server.layout_mode[0] == KWL_LAYOUT_WINDOWED, "the mode ends");
	}

	/* Asked for no window (an output going away): every window floats, and the mode is kept only one at a time. */
	setup(single);
	kwl_glass_leave_quiet(&test_server, KWL_PLANE_ANCHOR, "retreat");
	check(test_window[0].maximized == 0U && test_window[1].maximized == 0U && test_window[2].maximized == 0U, "every window floats");
	if (single != 0U) {
		check(test_server.layout_mode[0] == KWL_LAYOUT_DOCKED, "the mode is kept docked");
	} else {
		check(test_server.layout_mode[0] == KWL_LAYOUT_WINDOWED, "the mode is windowed");
	}
}

/* A dialog asked to dock, and moved over the bar. */
static void
case_dialog(
	unsigned single)
{
	struct kwl_object *dialog;

	setup(single);
	add(3U, 0U, 4U);
	dialog = &test_window[3];
	dialog->maximized = 0U;
	dialog->parent_window = &test_window[1];
	dialog->x = 500;
	dialog->y = 100;

	/* A move of it over the bar shows the docked space only when it may dock. */
	test_server.drag = dialog;
	test_server.pointer_y = KWL_GLASS_BAR - 1;
	draw_dock_hint(&test_server, NULL);
	if (single != 0U) {
		check(test_boxes == 0U, "no docked space is shown for a dialog");
	} else {
		check(test_boxes != 0U, "the docked space is shown");
	}
	test_server.drag = NULL;

	/* Without --single the docking goes on into the system bar's drawing, which is not faked here. */
	if (single == 0U)
		return;

	/* A drag from (200, 200) let go over the bar docks nothing, and it goes back there. */
	window_dock(&test_server, dialog, 200, 200, "drag");
	check(dialog->maximized == 0U, "a dialog is not docked");
	check(dialog->x == 200 && dialog->y == 200, "it goes back to where it was");

	/* A place off the screen is brought inside it. */
	window_dock(&test_server, dialog, -50, 0, "drag");
	check(dialog->maximized == 0U, "a dialog from off the screen is not docked");
	check(dialog->x >= 0 && dialog->y >= KWL_GLASS_BAR, "the dialog is kept inside the space");
}

/* The system bar's pill of buttons on a screen 1280 wide. */
static void
case_bar(
	unsigned single)
{
	struct shell_bar bar;
	struct shell_bar floating;
	unsigned shown;

	/* The bar as it is with the docked layout all the way in, over a struct of old bytes. */
	setup(single);
	test_server.bar_dock = 1.0f;
	memset(&bar, 0xff, sizeof(bar));
	bar_layout(&test_server, &bar);

	/* The same bar without --single, to compare the room made. */
	setup(0U);
	test_server.bar_dock = 1.0f;
	memset(&floating, 0xff, sizeof(floating));
	bar_layout(&test_server, &floating);

	/* The pill of three: 8 from the edge, 3 * 34 + 6 wide; closing at the right end. */
	check(floating.buttons_width == 108, "three buttons: the pill's width");
	check(floating.buttons_x == 1164, "three buttons: the pill's left");
	check(floating.buttons[BUTTON_CLOSE] == 1252, "three buttons: closing");
	check(floating.buttons[BUTTON_MAXIMIZE] == 1218, "three buttons: restoring");
	check(floating.buttons[BUTTON_MINIMIZE] == 1184, "three buttons: minimizing");
	check(bar.single == single, "the bar knows of --single");

	/* One at a time: two buttons, closing where it was, minimizing where restoring was. */
	setup(single);
	if (single != 0U) {
		check(bar.buttons_width == 74, "two buttons: the pill's width");
		check(bar.buttons_x == 1198, "two buttons: the pill's left");
		check(bar.buttons[BUTTON_CLOSE] == 1252, "two buttons: closing stays");
		check(bar.buttons[BUTTON_MINIMIZE] == 1218, "two buttons: minimizing");
		check(bar.buttons[BUTTON_MAXIMIZE] == 1252, "two buttons: restoring takes closing's place");
		check(bar.clock_pill_x == floating.clock_pill_x + 34, "two buttons: the clock has 34 more");
		check(bar.status_x == floating.status_x + 34, "two buttons: the status has 34 more");
	} else {
		check(bar.buttons_width == floating.buttons_width && bar.buttons[BUTTON_MAXIMIZE] == 1218, "without --single the pill is as it was");
	}

	/* The hover boxes: one for each button shown. */
	test_probes = 0U;
	probe_bar_buttons(&test_server, &bar);
	shown = 3U;
	if (single != 0U)
		shown = 2U;
	check(test_probes == shown, "a hover box for each button shown");
}

/* The presses on the pill of buttons, on a bar filled here. */
static void
case_press(
	unsigned single)
{
	struct shell_bar bar;
	int pressed;
	int expected;
	int shown;

	/* Closing at 300, restoring at 266 and minimizing at 232, the bar at the top. */
	memset(&bar, 0, sizeof(bar));
	bar.single = single;
	bar.buttons[BUTTON_CLOSE] = 300;
	bar.buttons[BUTTON_MAXIMIZE] = 266;
	bar.buttons[BUTTON_MINIMIZE] = 232;

	/* The button that brings a window back is shown only without --single. */
	expected = 1;
	if (single != 0U)
		expected = 0;
	shown = bar_button_shown(&bar, BUTTON_MAXIMIZE);
	check(shown == expected, "the restoring button is shown");
	shown = bar_button_shown(&bar, BUTTON_CLOSE);
	check(shown == 1, "the closing button is shown");
	shown = bar_button_shown(&bar, BUTTON_MINIMIZE);
	check(shown == 1, "the minimizing button is shown");

	/* A press on each centre, and outside the pill. */
	pressed = bar_button_at(&bar, 300, 10);
	check(pressed == BUTTON_CLOSE, "a press on closing");
	pressed = bar_button_at(&bar, 232, 10);
	check(pressed == BUTTON_MINIMIZE, "a press on minimizing");
	pressed = bar_button_at(&bar, 100, 10);
	check(pressed == -1, "a press outside the pill");

	/* Where restoring is, a hidden button takes no press. */
	expected = BUTTON_MAXIMIZE;
	if (single != 0U)
		expected = -1;
	pressed = bar_button_at(&bar, 266, 10);
	check(pressed == expected, "a press where restoring is");

	/* With the hidden one at closing's centre, as the layout leaves it, closing answers. */
	if (single != 0U) {
		bar.buttons[BUTTON_MAXIMIZE] = 300;
		pressed = bar_button_at(&bar, 300, 10);
		check(pressed == BUTTON_CLOSE, "a press on closing with restoring under it");
	}
}

/* The start of the desktop. */
static void
case_begin(
	void)
{
	unsigned slot;

	/* One window at a time: every output starts docked, and asking twice changes nothing. */
	setup(1U);
	test_server.layout_mode[KWL_PLANE_ANCHOR] = KWL_LAYOUT_WINDOWED;
	kwl_glass_single_begin(&test_server);
	kwl_glass_single_begin(&test_server);
	for (slot = 0U; slot < KWL_PLANE_SLOTS; slot++)
		check(test_server.layout_mode[slot] == KWL_LAYOUT_DOCKED, "every output starts docked");

	/* Without it nothing changes. */
	setup(0U);
	test_server.layout_mode[KWL_PLANE_ANCHOR] = KWL_LAYOUT_WINDOWED;
	kwl_glass_single_begin(&test_server);
	for (slot = 0U; slot < KWL_PLANE_SLOTS; slot++)
		check(test_server.layout_mode[slot] == KWL_LAYOUT_WINDOWED, "every output starts windowed");
}
