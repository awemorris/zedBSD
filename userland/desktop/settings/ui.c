/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interface of Settings: the list of pages on the left and the page on
 * the right, each a card floating on the compositor's frosted glass; the
 * history of pages that the titlebar's Back, Forward, Home and breadcrumb
 * walk; the pointer, the wheel, the keys, and a finger's drag on the touch
 * screen, which scrolls the pane it holds and throws it when it lifts.
 *
 * A frame is drawn whole whenever something changed.  Drawing records the
 * clickable regions, and the next input is matched against them.
 */

#include "settings.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/*
 * The panes reach the window's edges, so that their outer edges line up with
 * the floating titlebar's and the titlebar's gap above them is the
 * compositor's alone; on glass they stand apart by the compositor's gap
 * between the titlebar and the window (the file manager's measurements).
 */
#define UI_GAP			10
#define UI_GLASS_GAP		8

/* The longest log line written (a longer one is cut short). */
#define UI_LOG_LINE_MAX		1024

/* The margin round a lit region drawn again alone (its edge and shadow). */
#define UI_DAMAGE_MARGIN	6

/* The list of pages' width, narrower in a narrow window, and the width that counts as narrow. */
#define UI_SIDEBAR_WIDTH	248
#define UI_SIDEBAR_NARROW	208
#define UI_NARROW_WINDOW	900

/* The panes' corners, and the list's rows and the lines between its groups. */
#define UI_PANEL_RADIUS		16.0f
#define UI_ROW_HEIGHT		34
#define UI_ROW_GAP		2
#define UI_GROUP_GAP		13

/* The page's margins inside its pane, and the space between its header and its cards. */
#define UI_PAGE_SIDE		32
#define UI_PAGE_TOP		28
#define UI_PAGE_BOTTOM		32
#define UI_PAGE_HEADER_GAP	20

/* The text size of the list. */
#define UI_TEXT_ROW		15U

/* How far a key's page step leaves of the page on screen, in pixels. */
#define UI_PAGE_OVERLAP		60

/* How far the arrows scroll the page, in pixels. */
#define UI_KEY_STEP		48

/* The room left round a control the keyboard scrolls to, the ring's gap round it, its corners and width. */
#define UI_REVEAL_MARGIN	16
#define UI_RING_GAP		2
#define UI_RING_RADIUS		10.0f
#define UI_RING_WIDTH		2.0f

/* How far a finger moves up or down before its press is a scroll rather than a tap, in pixels. */
#define UI_TOUCH_SLOP		10

/* How far a finger moves back or on before the control it drags moves with it: half of what a resting finger trembles. */
#define UI_DRAG_STILL		1.5

static void ui_layout(struct se_app *app);
static void ui_draw_sidebar(struct se_app *app, struct kl_canvas *canvas);
static void ui_reveal(struct se_app *app, const struct kl_rect *current);
static void ui_log_controls(struct se_app *app);
static void ui_draw_page(struct se_app *app, struct kl_canvas *canvas);
static int ui_hit_at(struct se_app *app, int x, int y, unsigned *kind, int *index);
static void ui_motion(struct se_app *app, const struct se_event *event);
static void ui_button(struct se_app *app, const struct se_event *event);
static void ui_click(struct se_app *app, unsigned kind, int index);
static int ui_touch_press(struct se_app *app, const struct se_event *event, unsigned kind);
static void ui_touch_move(struct se_app *app, const struct se_event *event);
static int ui_touch_release(struct se_app *app, const struct se_event *event);
static int ui_drag_place(struct se_app *app, const struct se_event *event);
static const char *ui_touch_pane_word(int pane);
static int ui_hit_drags(const struct se_app *app, unsigned kind, int index);
static void ui_scroll(struct se_app *app, const struct se_event *event);
static void ui_scroll_rest(struct se_app *app, int pane, const struct se_event *event);
static void ui_scroll_stop(struct se_app *app, const struct se_event *event);
static int ui_scroll_by(struct se_app *app, int pane, int amount);
static void ui_kinetic_take(struct se_app *app, int pane);
static void ui_kinetic_step(struct se_app *app, uint64_t now);
static void ui_kinetic_end(struct se_app *app, uint64_t now, const char *why);
static void ui_kinetic_place(struct se_app *app, double position);
static int ui_pane_scroll(const struct se_app *app, int pane, int *limit, int *height);
static int ui_hit_rect(const struct se_app *app, unsigned kind, int index, struct kl_rect *rect);
static void ui_damage_add(struct se_app *app, const struct kl_rect *rect);
static int ui_damage_near(const struct kl_rect *first, const struct kl_rect *second);
static void ui_rect_union(struct kl_rect *into, const struct kl_rect *rect);
static void ui_draw_frame(struct se_app *app, struct kl_canvas *canvas, const struct kl_rect *part);
static void ui_redraw_region(struct se_app *app, unsigned kind, int index);
static void ui_focus(struct se_app *app, int focused);
static void ui_key(struct se_app *app, const struct se_event *event);
static int ui_control_find(const struct se_app *app, int index);
static int ui_control_step(struct se_app *app, int direction);
static void ui_control_reveal(struct se_app *app, const struct kl_rect *rect);
static void ui_control_slide(struct se_app *app, int position, int direction);
static int ui_control_key(struct se_app *app, const struct se_event *event);
static void ui_control_ring(struct se_app *app, struct kl_canvas *canvas);
static void ui_step_page(struct se_app *app, int direction);
static void ui_scroll_page(struct se_app *app, int amount);
static void ui_back(struct se_app *app);
static void ui_forward(struct se_app *app);
static int ui_clamp(int value, int minimum, int maximum);

/*
 * Makes the interface ready, showing a page first.
 */
void
se_ui_init(
	struct se_app *app,
	struct kl_text *text,
	unsigned page)
{
	/* A page outside the table is Home. */
	if (page >= SE_PAGES)
		page = SE_PAGE_HOME;

	/* The fonts, the list shown, the focus, and nothing under the pointer. */
	app->text = text;
	app->show_sidebar = 1;
	app->focused = 1;
	app->hover_kind = SE_HIT_NONE;
	app->hover_index = -1;
	app->drawn_hover_kind = SE_HIT_NONE;
	app->drawn_hover_index = -1;
	app->press_kind = SE_HIT_NONE;
	app->press_index = -1;

	/* The history starts at the first page, which the list shows. */
	app->page = page;
	app->reveal = 1;
	app->history[0] = page;
	app->history_count = 1;
	app->history_index = 0;

	/* The panes' scroller (none: a touch pad's fingers scroll them without flying, a finger on the screen does not), and the text fields' input (none: no field draws). */
	app->kinetic.scroller = kl_scroller_create();
	(void)se_fields_open(text);

	/* The first frame is due. */
	app->dirty = 1;
	se_log("PAGE %s", se_pages[page].word);
}

/*
 * Lets go of what the interface holds: the panes' scroller, a finger's
 * motion and the text fields' input.
 */
void
se_ui_close(
	struct se_app *app)
{
	/* The scroller, when one was made. */
	if (app->kinetic.scroller != NULL)
		kl_scroller_destroy(app->kinetic.scroller);
	app->kinetic.scroller = NULL;
	app->kinetic.flying = 0;
	app->kinetic.holding = 0;

	/* The finger's motion, before the device it is of. */
	if (app->kinetic.motion != NULL)
		kl_motion_destroy(app->kinetic.motion);
	app->kinetic.motion = NULL;
	if (app->kinetic.device != NULL)
		kl_motion_device_destroy(app->kinetic.device);
	app->kinetic.device = NULL;

	/* The text fields' input. */
	se_fields_close();
}

/*
 * Carries out one input from the window.
 */
void
se_ui_event(
	struct se_app *app,
	const struct se_event *event)
{
	/* The time of the input, for whatever measures time. */
	app->now = event->time;

	/* A press or a key may scroll the page itself: a flight ends there.  A finger on the screen takes care of its own (ui_button). */
	if (event->type == SE_EVENT_KEY || (event->type == SE_EVENT_BUTTON && event->touch == 0))
		ui_kinetic_end(app, event->time, "input");

	/* Each kind of input. */
	switch (event->type) {
	case SE_EVENT_MOTION:
		se_fields_input(event);
		ui_motion(app, event);
		break;
	case SE_EVENT_BUTTON:
		/* The text fields see the press too (a click puts a field's caret). */
		se_fields_input(event);
		ui_button(app, event);
		break;
	case SE_EVENT_AXIS:
		ui_scroll(app, event);
		break;
	case SE_EVENT_AXIS_STOP:
		ui_scroll_stop(app, event);
		break;
	case SE_EVENT_LEAVE:
		/* Fingers that hold a pane let go of it: their lift will not be told. */
		if (app->kinetic.holding != 0)
			ui_kinetic_end(app, event->time, "input");
		app->kinetic.holding = 0;

		/* Nothing is lit once the pointer is gone, in the widgets either: the next frame draws the region lit until now (se_ui_hover_settle). */
		se_fields_input(event);
		app->hover_kind = SE_HIT_NONE;
		app->hover_index = -1;
		app->hover_moved = 1;
		break;
	case SE_EVENT_KEY:
		ui_key(app, event);
		break;
	case SE_EVENT_TEXT:
	case SE_EVENT_TEXT_DELETE:
	case SE_EVENT_PREEDIT:
		/* An input method's text, for the field with the keyboard (widgets.c). */
		se_fields_input(event);
		app->dirty = 1;
		break;
	case SE_EVENT_FOCUS:
		/* The chosen page's row is drawn in the accent only while the window has the focus. */
		ui_focus(app, event->focused);

		/* Default Apps reads its choices again, which Files may have changed. */
		if (event->focused && app->page == SE_PAGE_APPS) {
			app->apps.loaded = 0;
			app->dirty = 1;
		}
		break;
	case SE_EVENT_ACTION:
		se_ui_action(app, event->action);
		break;
	default:
		break;
	}
}

/*
 * Carries out an action of the menus or the keys.
 */
void
se_ui_action(
	struct se_app *app,
	uint32_t action)
{
	/* A page of the Go menu. */
	if (action >= SE_ACTION_PAGE_FIRST && action < SE_ACTION_PAGE_FIRST + SE_PAGES) {
		se_ui_go(app, action - SE_ACTION_PAGE_FIRST);
		return;
	}

	/* Each other action. */
	switch (action) {
	case SE_ACTION_CLOSE_WINDOW:
	case SE_ACTION_QUIT:
		app->request = SE_REQUEST_CLOSE;
		break;
	case SE_ACTION_BACK:
		ui_back(app);
		break;
	case SE_ACTION_FORWARD:
		ui_forward(app);
		break;
	case SE_ACTION_HOME:
		se_ui_go(app, SE_PAGE_HOME);
		break;
	case SE_ACTION_SHOW_SIDEBAR:
		/* The list of pages comes or goes; the page takes the room. */
		app->show_sidebar = !app->show_sidebar;
		app->dirty = 1;
		se_log("SIDEBAR shown=%d", app->show_sidebar);
		break;
	case SE_ACTION_MINIMIZE:
		app->request = SE_REQUEST_MINIMIZE;
		break;
	case SE_ACTION_ZOOM:
		app->request = SE_REQUEST_ZOOM;
		break;
	case SE_ACTION_ABOUT:
		se_ui_go(app, SE_PAGE_ABOUT);
		break;
	case SE_ACTION_FIND:
		se_search_focus(app);
		break;
	default:
		break;
	}
}

/*
 * Lets time pass: a page that shows the time since the machine started
 * (About) is drawn again when the minute changes.
 */
void
se_ui_tick(
	struct se_app *app,
	uint64_t now)
{
	uint64_t minute;
	time_t wall;

	/* A touch pad's scrolling that flies on moves. */
	ui_kinetic_step(app, now);

	/* The popup's busy ring and its idle time. */
	se_dialog_tick(app, now);

	/* The Cloud page's words that a request failed, gone after their time. */
	se_cloud_tick(app, now);

	/* A new minute of the day, or a clock that was set: Date & Time shows it. */
	wall = time(NULL) / 60;
	if (wall != app->wall_minute) {
		app->wall_minute = wall;
		if (app->page == SE_PAGE_DATE_TIME)
			app->dirty = 1;
	}

	/* The minute now, and the time for whatever is drawn. */
	minute = now / 60000U;
	app->now = now;
	if (minute == app->minute)
		return;

	/* A new minute: About shows it. */
	app->minute = minute;
	if (app->page == SE_PAGE_ABOUT)
		app->dirty = 1;
}

/*
 * Reports how long the main loop may sleep for the interface's time, in
 * milliseconds: until the next minute while About shows the time since
 * the machine started or Date & Time the time of day, until the Cloud page's words that a request failed
 * go, else -1 (nothing of the interface is due).
 */
int
se_ui_wait(
	const struct se_app *app,
	uint64_t now)
{
	uint64_t into_minute;
	time_t second;
	int cloud;

	/* The rest of the day's minute, when Date & Time is drawn again. */
	if (app->page == SE_PAGE_DATE_TIME) {
		second = time(NULL) % 60;
		return (int)(60 - second) * 1000;
	}

	/* Only About shows the time; the Cloud page has words that go. */
	if (app->page != SE_PAGE_ABOUT) {
		cloud = se_cloud_wait(app, now);
		return cloud;
	}

	/* Reports the rest of the minute now, when About is drawn again. */
	into_minute = now % 60000U;
	return (int)(60000U - into_minute);
}

/*
 * Shows a page: the history keeps the page being left, and anything
 * forward of it is dropped (as a browser does).  A search being shown
 * ends, so that the page is seen.
 */
void
se_ui_go(
	struct se_app *app,
	unsigned page)
{
	int index;

	/* A page outside the table changes nothing. */
	if (page >= SE_PAGES)
		return;

	/* A popup belongs to the page it opened on: going elsewhere cancels it. */
	if (app->dialog.open != 0 && page != app->page)
		se_dialog_dismiss(app);

	/* The search's results give way to the page chosen, and so does the Welcome (left, not done). */
	se_search_end(app);
	if (app->welcome != 0) {
		app->welcome = 0;
		app->show_sidebar = 1;
		se_log("WELCOME left page=%s", se_pages[page].word);
	}

	/*
	 * The page's controls are listed in the log again at the next frame,
	 * even when they are the same as the last page's (two pages without a
	 * control), so a test that asked for the page finds its LAYOUT line.
	 */
	app->logged_count = -1;
	app->dirty = 1;

	/* A flight was the page's before. */
	ui_kinetic_end(app, app->now, "page");

	/* Default Apps reads its choices again when it is entered. */
	app->apps.loaded = 0;

	/* The keyboard's ring belongs to the page's controls: it goes with them. */
	app->key_shown = 0;

	/* No control of the Cloud page keeps the keyboard: it shows its accounts again. */
	app->cloud.focus = 0;
	se_cloud_files_leave(app);

	/* About's licenses close when a page is chosen, About again too, which shows it from its top. */
	if (app->licenses.view != SE_LICENSES_ABOUT) {
		se_licenses_leave(app);
		app->page_scroll = 0;
	}

	/* The page shown stays, without a new step (said again for whoever asked it). */
	if (page == app->page) {
		se_log("PAGE %s", se_pages[page].word);
		return;
	}

	/* A full history drops its oldest step. */
	index = app->history_index + 1;
	if (index >= SE_HISTORY) {
		memmove(app->history, app->history + 1, sizeof(app->history[0]) * (SE_HISTORY - 1));
		index = SE_HISTORY - 1;
	}

	/* The page becomes the history's newest step. */
	app->history[index] = page;
	app->history_index = index;
	app->history_count = index + 1;

	/* It is shown from its top. */
	app->page = page;
	app->page_scroll = 0;
	app->reveal = 1;
	app->dirty = 1;
	se_log("PAGE %s", se_pages[page].word);
}

/*
 * Draws a frame of the window into a canvas the window's size, recording
 * its clickable regions.
 */
void
se_ui_draw(
	struct se_app *app,
	struct kl_canvas *canvas)
{
	struct kl_rect parts[SE_DAMAGE_PARTS];
	struct kl_rect whole_pixels;
	struct kl_rect whole_units;
	int part_count;
	int index;

	/*
	 * Only the lit regions are drawn again when nothing else changed:
	 * every call draws, clipped to each part in turn, and the rest of the
	 * frame keeps the pixels of the last one.
	 */
	part_count = 0;
	if (app->dirty == 0 && app->dialog.open == 0)
		part_count = app->hover_pending;
	for (index = 0; index < part_count; index++)
		parts[index] = app->hover_damage[index];
	app->hover_pending = 0;

	/* What the frame changes, for its showing: the lit regions, or all of it (none). */
	app->frame_part_count = (unsigned)part_count;
	for (index = 0; index < part_count; index++)
		app->frame_parts[index] = parts[index];

	/*
	 * The frame is being brought up to date; drawing may ask for another
	 * (a scroll it corrected), which the main loop then draws at once.
	 */
	app->dirty = 0;

	/* The frame is drawn with the region under the pointer now lit (se_ui_hover_settle). */
	app->drawn_hover_kind = app->hover_kind;
	app->drawn_hover_index = app->hover_index;
	app->hover_moved = 0;

	/* The panes' places at this logical size. */
	whole_pixels.x = 0;
	whole_pixels.y = 0;
	whole_pixels.width = canvas->width;
	whole_pixels.height = canvas->height;
	kl_canvas_logical(canvas, &whole_pixels, &whole_units);
	app->width = whole_units.width;
	app->height = whole_units.height;
	ui_layout(app);

	/* The whole frame, or each part of it clipped to that part. */
	if (part_count == 0) {
		ui_draw_frame(app, canvas, NULL);
	} else {
		for (index = 0; index < part_count; index++)
			ui_draw_frame(app, canvas, &parts[index]);
	}

	/* The page's controls, in the log when they changed. */
	ui_log_controls(app);
}

/*
 * Turns the change of the region under the pointer since the last frame into
 * the parts the next frame draws: the region lit when that frame was drawn
 * and the one lit now.  The rows crossed in between are not drawn: the
 * pointer crossing the list of pages while a slow frame was drawn made the
 * next one draw every row it crossed (a Pi 4).  Called once before each frame
 * is decided.
 */
void
se_ui_hover_settle(
	struct se_app *app)
{
	/* No change since the last frame. */
	if (app->hover_moved == 0)
		return;
	app->hover_moved = 0;

	/* Back on the region lit when drawn: nothing to draw. */
	if (app->hover_kind == app->drawn_hover_kind && app->hover_index == app->drawn_hover_index)
		return;

	/* The region lit then goes dark, the one under the pointer now lights. */
	if (app->drawn_hover_kind != SE_HIT_NONE)
		ui_redraw_region(app, app->drawn_hover_kind, app->drawn_hover_index);
	if (app->hover_kind != SE_HIT_NONE)
		ui_redraw_region(app, app->hover_kind, app->hover_index);
}

/*
 * Lists the parts of the last frame that stand on the compositor's glass: the
 * list of pages and the page, into up to capacity panels.  Returns how
 * many there are.
 */
size_t
se_ui_panels(
	struct se_app *app,
	struct se_panel *panels,
	size_t capacity)
{
	const struct kl_rect *cards[2];
	size_t count;
	unsigned index;

	/* The two panes, in the order they are drawn. */
	cards[0] = &app->layout.sidebar;
	cards[1] = &app->layout.page;
	count = 0;

	/* Each pane that is shown (a hidden one has no size). */
	for (index = 0; index < 2U; index++) {
		if (cards[index]->width <= 0 || cards[index]->height <= 0)
			continue;
		if (count == capacity)
			break;
		panels[count].rect = *cards[index];
		panels[count].radius = (int)UI_PANEL_RADIUS;
		panels[count].kind = SE_PANEL_CARD;
		count++;
	}

	/* The panes shown. */
	return count;
}

/*
 * Records a clickable region of the frame being drawn; a region recorded
 * later wins where two overlap.
 */
void
se_ui_hit(
	struct se_app *app,
	const struct kl_rect *rect,
	unsigned kind,
	int index)
{
	/* Regions past the table's size are not clickable (they do not happen in practice). */
	if (app->hit_count == SE_HITS)
		return;

	/* The region, after those drawn before it. */
	app->hits[app->hit_count].rect = *rect;
	app->hits[app->hit_count].kind = kind;
	app->hits[app->hit_count].index = index;
	app->hits[app->hit_count].slider = 0;
	app->hits[app->hit_count].knob = 0;
	app->hits[app->hit_count].drags = 0;
	app->hit_count++;
}

/*
 * Tells whether a region is lit: under the pointer, or pressed.
 */
int
se_ui_lit(
	const struct se_app *app,
	unsigned kind,
	int index)
{
	/* The region under the pointer. */
	if (app->hover_kind == kind && app->hover_index == index)
		return 1;

	/* The region a press is holding down. */
	if (app->press_kind == kind && app->press_index == index)
		return 1;

	/* Neither. */
	return 0;
}

/*
 * Works out what the titlebar shows: the history's steps, the breadcrumb
 * (Settings, then the page) and whether the list of pages is shown.
 */
void
se_ui_titlebar_state(
	struct se_app *app,
	struct se_titlebar_state *state)
{
	/* Nothing yet. */
	memset(state, 0, sizeof(*state));

	/* The history's steps. */
	state->can_back = 0;
	if (app->history_index > 0)
		state->can_back = 1;

	/* A search shown can always go back to its page. */
	if (app->search.active != 0)
		state->can_back = 1;

	/* About's licenses can always go back to About. */
	if (app->page == SE_PAGE_ABOUT && app->licenses.view != SE_LICENSES_ABOUT)
		state->can_back = 1;

	/* A step after, when the history has one. */
	state->can_forward = 0;
	if (app->history_index + 1 < app->history_count)
		state->can_forward = 1;

	/* The breadcrumb: Settings, and the search or the page unless it is Home. */
	(void)snprintf(state->parts[0], sizeof(state->parts[0]), "%s", kl_tr("Settings"));
	state->part_count = 1;
	if (app->search.active != 0) {
		(void)snprintf(state->parts[1], sizeof(state->parts[1]), "%s", kl_tr("Search"));
		state->part_count = 2;
	} else if (app->page != SE_PAGE_HOME) {
		(void)snprintf(state->parts[1], sizeof(state->parts[1]), "%s", kl_tr(se_pages[app->page].name));
		state->part_count = 2;
	}

	/* The search's query, and the last request for its field to have the keyboard. */
	(void)snprintf(state->query, sizeof(state->query), "%s", app->search.query);
	state->focus_serial = app->search.focus_serial;

	/* The list of pages. */
	state->sidebar = app->show_sidebar;
}

/*
 * Carries out what was done with the titlebar.
 */
void
se_ui_titlebar(
	struct se_app *app,
	const struct se_titlebar_event *event)
{
	/* The search's text as typed searches at once (the tables are small). */
	if (event->kind == SE_TITLEBAR_CHANGED && event->id == SE_CONTROL_SEARCH) {
		se_search_set(app, event->text);
		return;
	}

	/* The search's editing ended: Enter opens the chosen result, Esc ends the search, leaving (Tab) keeps it for the keys. */
	if (event->kind == SE_TITLEBAR_DONE && event->id == SE_CONTROL_SEARCH) {
		if (event->detail == KL_TEXT_SUBMITTED) {
			(void)se_search_open_chosen(app);
		} else if (event->detail == KL_TEXT_CANCELLED) {
			se_search_end(app);
		}

		/* Nothing else is done with the field's end. */
		return;
	}

	/* Otherwise only a control chosen does anything. */
	if (event->kind != SE_TITLEBAR_ACTIVATED)
		return;

	/* Each control. */
	switch (event->id) {
	case SE_CONTROL_BACK:
		ui_back(app);
		break;
	case SE_CONTROL_FORWARD:
		ui_forward(app);
		break;
	case SE_CONTROL_HOME:
		se_ui_go(app, SE_PAGE_HOME);
		break;
	case SE_CONTROL_PATH:
		/* The breadcrumb's first part is Home; the last is the page shown (or the search). */
		if (event->detail == 0U)
			se_ui_go(app, SE_PAGE_HOME);
		break;
	case SE_CONTROL_SEARCH:
		/* The compositor gives the field the keyboard itself; the typing arrives as text. */
		break;
	case SE_CONTROL_SIDEBAR:
		se_ui_action(app, SE_ACTION_SHOW_SIDEBAR);
		break;
	default:
		break;
	}
}

/*
 * Works out what the menus show: the history's steps, the list shown and
 * the page shown.
 */
void
se_ui_menu_state(
	struct se_app *app,
	struct se_menu_state *state)
{
	/* Nothing yet. */
	memset(state, 0, sizeof(*state));

	/* The history's steps, the list and the page. */
	if (app->history_index > 0)
		state->can_back = 1;

	/* About's licenses can always go back to About. */
	if (app->page == SE_PAGE_ABOUT && app->licenses.view != SE_LICENSES_ABOUT)
		state->can_back = 1;

	/* A step after, when the history has one. */
	if (app->history_index + 1 < app->history_count)
		state->can_forward = 1;

	/* The list and the page. */
	state->sidebar = app->show_sidebar;
	state->page = app->page;
}

/*
 * Writes one line to standard error, prefixed ZSETTINGS (the tests read
 * these lines).
 *
 * The line is made whole first and written with one write: a second Settings
 * shares the session's log while it hands its page over, and pieces written
 * one by one were interleaved with the first one's ("ZSETTINGS ZSETTINGS DONE
 * ...").
 */
void
se_log(
	const char *format,
	...)
{
	char line[UI_LOG_LINE_MAX];
	va_list arguments;
	size_t room;
	size_t length;
	int written;

	/* The prefix and the message (cut short when it is too long), leaving room for the end of the line. */
	(void)memcpy(line, "ZSETTINGS ", sizeof("ZSETTINGS ") - 1U);
	length = sizeof("ZSETTINGS ") - 1U;
	room = sizeof(line) - length - 1U;
	va_start(arguments, format);
	written = vsnprintf(&line[length], room, format, arguments);
	va_end(arguments);
	if (written > 0 && (size_t)written < room)
		length += (size_t)written;
	else if (written > 0)
		length += room - 1U;

	/* The end of the line, and the whole line at once. */
	line[length] = '\n';
	length++;
	(void)write(STDERR_FILENO, line, length);
}

/* Works out the panes' places at the window's size. */
static void
ui_layout(
	struct se_app *app)
{
	struct se_layout *layout;
	int margin;
	int gap;
	int left;
	int width;

	/* No margin around the panes (see UI_GLASS_GAP), and the gap between them: on glass, the titlebar's. */
	margin = 0;
	gap = UI_GAP;
	if (app->glass != 0)
		gap = UI_GLASS_GAP;

	/* The list on the left, when shown, narrower in a narrow window. */
	layout = &app->layout;
	left = margin;
	memset(&layout->sidebar, 0, sizeof(layout->sidebar));
	if (app->show_sidebar != 0) {
		width = UI_SIDEBAR_WIDTH;
		if (app->width < UI_NARROW_WINDOW)
			width = UI_SIDEBAR_NARROW;
		layout->sidebar.x = left;
		layout->sidebar.y = margin;
		layout->sidebar.width = width;
		layout->sidebar.height = app->height - 2 * margin;
		left += width + gap;
	}

	/* The page takes the rest. */
	layout->page.x = left;
	layout->page.y = margin;
	layout->page.width = app->width - margin - left;
	layout->page.height = app->height - 2 * margin;
}

/* Draws the list of pages by group, the page shown lit, scrolled when it is taller than its pane. */
static void
ui_draw_sidebar(
	struct se_app *app,
	struct kl_canvas *canvas)
{
	const struct kl_rect *panel;
	const struct se_page *page;
	struct kl_rect row;
	struct kl_rect current_row;
	kl_color ink;
	kl_color glyph;
	unsigned group;
	unsigned id;
	int current;
	int bold;
	int limit;
	int scroll;
	int y;

	/* The pane: a light veil over the compositor's glass, or a whiter card with a bright edge over the window's ground. */
	panel = &app->layout.sidebar;
	if (app->glass != 0) {
		kl_canvas_round(canvas, (float)panel->x, (float)panel->y, (float)panel->width, (float)panel->height, UI_PANEL_RADIUS, SE_COLOR_GLASS_SIDEBAR);
	} else {
		kl_canvas_round(canvas, (float)panel->x, (float)panel->y, (float)panel->width, (float)panel->height, UI_PANEL_RADIUS, SE_COLOR_PANEL);
		kl_canvas_round_border(canvas, (float)panel->x, (float)panel->y, (float)panel->width, (float)panel->height, UI_PANEL_RADIUS, 1.0f, SE_COLOR_PANEL_EDGE);
	}

	/* The pane itself is a region the wheel scrolls; the rows over it are recorded after it. */
	se_ui_hit(app, panel, SE_HIT_SIDEBAR, 0);

	/* The rows stay inside the pane. */
	kl_canvas_clip_push(canvas, panel);

	/* Each page after Home, a line between two groups; the page shown's row is kept (none for Home). */
	memset(&current_row, 0, sizeof(current_row));
	group = se_pages[SE_PAGE_HOME + 1].group;
	scroll = app->sidebar_scroll;
	if (app->kinetic.pane == SE_KINETIC_SIDEBAR)
		scroll += app->kinetic.past;
	y = panel->y + 10 - scroll;
	for (id = SE_PAGE_HOME + 1; id < SE_PAGES; id++) {
		page = &se_pages[id];

		/* A new group starts after a thin line. */
		if (page->group != group) {
			group = page->group;
			y += UI_GROUP_GAP / 2;
			kl_canvas_line(canvas, (float)panel->x + 18.0f, (float)y + 0.5f, (float)(panel->x + panel->width) - 18.0f, (float)y + 0.5f, 1.0f, SE_COLOR_SEPARATOR);
			y += UI_GROUP_GAP - UI_GROUP_GAP / 2;
		}

		/* The row, lit when it is the page shown or under the pointer. */
		row.x = panel->x + 10;
		row.y = y;
		row.width = panel->width - 20;
		row.height = UI_ROW_HEIGHT;
		current = 0;
		if (app->page == id) {
			current = 1;
			current_row = row;
		}

		/* The row's ink, and its ground: the accent's for the page shown (grey without the focus), a shade under the pointer. */
		ink = SE_COLOR_TEXT;
		glyph = SE_COLOR_ICON;
		bold = 0;
		if (current != 0 && app->focused != 0) {
			kl_canvas_round(canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 10.0f, SE_COLOR_SELECTION);
			ink = SE_COLOR_ACCENT_TEXT;
			glyph = SE_COLOR_ACCENT;
			bold = 1;
		} else if (current != 0) {
			kl_canvas_round(canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 10.0f, SE_COLOR_SELECTION_INACTIVE);
			bold = 1;
		} else if (app->hover_kind == SE_HIT_PAGE_ROW && app->hover_index == (int)id) {
			kl_canvas_round(canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 10.0f, SE_COLOR_HOVER);
		}

		/* The picture and the name. */
		se_glyph_draw(canvas, page->glyph, (float)row.x + 10.0f, (float)row.y + 7.0f, 20.0f, glyph);
		(void)kl_text_draw_fit(app->text, canvas, row.x + 42, kl_text_center(UI_TEXT_ROW, row.y, row.height), kl_tr(page->name), UI_TEXT_ROW, bold, row.width - 50, ink);
		se_ui_hit(app, &row, SE_HIT_PAGE_ROW, (int)id);
		y += UI_ROW_HEIGHT + UI_ROW_GAP;
	}

	/* How tall the list is, for its scroll; a list that shrank below its scroll comes back up next frame. */
	kl_canvas_clip_pop(canvas);
	app->sidebar_extent = y + scroll - panel->y + 8;
	limit = app->sidebar_extent - panel->height;
	if (limit < 0)
		limit = 0;
	if (app->sidebar_scroll > limit) {
		app->sidebar_scroll = limit;
		app->dirty = 1;
	}

	/* A page just shown is scrolled into sight. */
	if (app->reveal != 0)
		ui_reveal(app, &current_row);
}

/* Scrolls the list so that the page shown's row is in sight (at the next frame), once after the page changed. */
static void
ui_reveal(
	struct se_app *app,
	const struct kl_rect *current)
{
	const struct kl_rect *panel;
	int scroll;
	int limit;

	/* Only once for a change of page; Home has no row. */
	app->reveal = 0;
	if (current->height <= 0)
		return;

	/* A row above the pane's top comes down to it, one below its bottom comes up to it. */
	panel = &app->layout.sidebar;
	scroll = app->sidebar_scroll;
	if (current->y < panel->y + 8)
		scroll -= panel->y + 8 - current->y;
	if (current->y + current->height > panel->y + panel->height - 8)
		scroll += current->y + current->height - (panel->y + panel->height - 8);

	/* Within the list's extent. */
	limit = app->sidebar_extent - panel->height;
	scroll = ui_clamp(scroll, 0, limit);

	/* A change needs a frame. */
	if (scroll != app->sidebar_scroll) {
		app->sidebar_scroll = scroll;
		app->dirty = 1;
	}
}

/* Draws the page shown in its pane: its header and its cards, scrolled. */
static void
ui_draw_page(
	struct se_app *app,
	struct kl_canvas *canvas)
{
	const struct kl_rect *panel;
	const struct se_page *page;
	const struct se_page *header;
	struct kl_rect content;
	int bottom;
	int limit;
	int scroll;
	int x;
	int width;
	int top;

	/* The pane: a light veil over the compositor's glass, or a whiter card with a bright edge over the window's ground. */
	panel = &app->layout.page;
	if (app->glass != 0) {
		kl_canvas_round(canvas, (float)panel->x, (float)panel->y, (float)panel->width, (float)panel->height, UI_PANEL_RADIUS, SE_COLOR_GLASS_PAGE);
	} else {
		kl_canvas_round(canvas, (float)panel->x, (float)panel->y, (float)panel->width, (float)panel->height, UI_PANEL_RADIUS, SE_COLOR_PANEL);
		kl_canvas_round_border(canvas, (float)panel->x, (float)panel->y, (float)panel->width, (float)panel->height, UI_PANEL_RADIUS, 1.0f, SE_COLOR_PANEL_EDGE);
	}

	/* The pane itself is a region the wheel scrolls; the page's controls are recorded after it. */
	se_ui_hit(app, panel, SE_HIT_PAGE, 0);

	/* The page stays inside the pane, in a column within its margins. */
	kl_canvas_clip_push(canvas, panel);
	x = panel->x + UI_PAGE_SIDE;
	width = panel->width - 2 * UI_PAGE_SIDE;
	page = &se_pages[app->page];

	/* Its scroll, and how far past an end a touch pad's fingers have it. */
	scroll = app->page_scroll;
	if (app->kinetic.pane == SE_KINETIC_PAGE)
		scroll += app->kinetic.past;

	/*
	 * The Welcome's step above its bar; else the search's results in
	 * place of the page while a query is typed; else the header, then the
	 * page's own cards.
	 */
	if (app->welcome != 0) {
		content = *panel;
		content.height -= se_welcome_bar_height();
		kl_canvas_clip_push(canvas, &content);
		bottom = se_welcome_draw(app, canvas, x, panel->y + UI_PAGE_TOP - scroll, width);
		bottom += se_welcome_bar_height();
		kl_canvas_clip_pop(canvas);
		se_welcome_bar(app, canvas, panel);
	} else if (app->search.active != 0) {
		bottom = se_search_draw(app, canvas, x, panel->y + UI_PAGE_TOP - scroll, width);
	} else {
		/* The accounts' page tells its header itself: its files view has another. */
		header = page;
		top = panel->y + UI_PAGE_TOP - scroll;
		if (app->page == SE_PAGE_CLOUD) {
			header = se_cloud_header(app);

			/* The files view has the way back above its header. */
			top = se_cloud_files_back(app, canvas, x, top, width);
		}

		bottom = se_page_header(app, canvas, header, x, top, width);
		if (page->draw != NULL)
			bottom = page->draw(app, canvas, x, bottom + UI_PAGE_HEADER_GAP, width);
	}

	/* The ring round the control the keyboard is on, inside the pane. */
	ui_control_ring(app, canvas);

	/* The pane's clip ends with the page. */
	kl_canvas_clip_pop(canvas);

	/* How tall the page is, for its scroll; a page that shrank below its scroll comes back up next frame. */
	app->page_extent = bottom + scroll - panel->y + UI_PAGE_BOTTOM;
	limit = app->page_extent - panel->height;
	if (limit < 0)
		limit = 0;
	if (app->page_scroll > limit) {
		app->page_scroll = limit;
		app->dirty = 1;
	}
}

/*
 * Finds the region of the last frame at a point: the latest recorded one
 * that holds it.  A region of the list or of the page counts only inside
 * its pane (a row scrolled out of sight is not clicked).  Returns 1 with
 * its kind and index, or 0 when there is none.
 */
static int
ui_hit_at(
	struct se_app *app,
	int x,
	int y,
	unsigned *kind,
	int *index)
{
	const struct se_hit *hit;
	const struct kl_rect *pane;
	int found;

	/* From the latest region back, so that the one drawn over wins. */
	for (found = app->hit_count - 1; found >= 0; found--) {
		hit = &app->hits[found];
		if (x < hit->rect.x ||
		    y < hit->rect.y ||
		    x >= hit->rect.x + hit->rect.width ||
		    y >= hit->rect.y + hit->rect.height)
			continue;

		/* The pane the region lies in: the list's rows in the list, the page's controls in the page. */
		pane = NULL;
		if (hit->kind == SE_HIT_PAGE_ROW)
			pane = &app->layout.sidebar;
		if (hit->kind == SE_HIT_TILE ||
		    hit->kind == SE_HIT_CONTROL ||
		    hit->kind == SE_HIT_RESULT)
			pane = &app->layout.page;

		/* A region scrolled out of its pane does not take the point. */
		if (pane != NULL) {
			if (x < pane->x ||
			    y < pane->y ||
			    x >= pane->x + pane->width ||
			    y >= pane->y + pane->height)
				continue;
		}

		/* The region. */
		*kind = hit->kind;
		*index = hit->index;
		return 1;
	}

	/* Nothing clickable there. */
	*kind = SE_HIT_NONE;
	*index = -1;
	return 0;
}

/* Lights the region under the pointer. */
static void
ui_motion(
	struct se_app *app,
	const struct se_event *event)
{
	const struct se_page *page;
	unsigned kind;
	int index;
	int x;

	/* A finger held on a pane scrolls it once it has moved far enough. */
	if (app->touch.held != 0 && event->touch != 0) {
		ui_touch_move(app, event);
		return;
	}

	/* A press held on a page's control that drags (a slider) follows the pointer. */
	page = &se_pages[app->page];
	if (app->press_kind == SE_HIT_CONTROL &&
	    page->drag != NULL &&
	    app->search.active == 0 &&
	    app->dialog.open == 0) {
		x = ui_drag_place(app, event);
		page->drag(app, app->press_index, x, SE_DRAG_MOVE);
		return;
	}

	/* The region under the pointer; only a row, a tile or a control is lit. */
	(void)ui_hit_at(app, event->x, event->y, &kind, &index);
	if (kind == SE_HIT_SIDEBAR || kind == SE_HIT_PAGE) {
		kind = SE_HIT_NONE;
		index = -1;
	}

	/* An unchanged lit region needs nothing. */
	if (kind == app->hover_kind && index == app->hover_index)
		return;

	/* A change of the lit region: the next frame draws what changed (se_ui_hover_settle). */
	app->hover_kind = kind;
	app->hover_index = index;
	app->hover_moved = 1;

	/* Drawing only the lit regions would cut the keyboard's ring: the whole frame then. */
	if (app->key_shown != 0)
		app->dirty = 1;
}

/* Takes a press and a release of the left button: a click is a release over the region the press was on. */
static void
ui_button(
	struct se_app *app,
	const struct se_event *event)
{
	const struct se_page *page;
	unsigned kind;
	int index;
	int scrolled;
	int caught;
	int drags;
	int x;

	/* Only the left button does anything. */
	if (event->button != SE_BUTTON_LEFT)
		return;

	/* A press takes over from the keyboard, whose ring goes. */
	if (event->pressed != 0)
		app->key_shown = 0;

	/* The region under the pointer. */
	(void)ui_hit_at(app, event->x, event->y, &kind, &index);

	/* Under a popup a press holds its control down and a release over it clicks: no drag, no scroll. */
	if (app->dialog.open != 0) {
		/* A flight ends and a finger holds no pane. */
		ui_kinetic_end(app, event->time, "input");
		app->touch.held = 0;

		if (event->pressed != 0) {
			app->press_kind = kind;
			app->press_index = index;
		} else {
			if (kind == app->press_kind && index == app->press_index)
				ui_click(app, kind, index);
			app->press_kind = SE_HIT_NONE;
			app->press_index = -1;
		}

		/* Drawn again. */
		app->dirty = 1;
		return;
	}

	/* A press holds the region down; a page's control that drags starts its drag (a finger on a slider drags it, not the page). */
	page = &se_pages[app->page];
	if (event->pressed != 0) {
		/* A finger takes its pane first: the press that stops a gliding one presses nothing. */
		if (event->touch != 0) {
			caught = ui_touch_press(app, event, kind);
			if (caught != 0) {
				kind = SE_HIT_NONE;
				index = -1;
			}
		}

		/* What is held down. */
		app->press_kind = kind;
		app->press_index = index;
		app->dirty = 1;

		/* A pointer drags any control of a page that drags; a finger only one that moves. */
		drags = 1;
		if (event->touch != 0)
			drags = ui_hit_drags(app, kind, index);
		if (kind == SE_HIT_CONTROL &&
		    page->drag != NULL &&
		    app->search.active == 0 &&
		    drags != 0) {
			/* The control has the finger, not the pane. */
			app->touch.held = 0;
			ui_kinetic_end(app, event->time, "input");
			x = ui_drag_place(app, event);
			page->drag(app, index, x, SE_DRAG_START);
		}
		return;
	}

	/* A finger lifted: its pane flies on, or comes back. */
	scrolled = ui_touch_release(app, event);

	/* The release ends a drag wherever it lands. */
	if (app->press_kind == SE_HIT_CONTROL &&
	    page->drag != NULL &&
	    app->search.active == 0) {
		x = ui_drag_place(app, event);
		page->drag(app, app->press_index, x, SE_DRAG_END);
	}

	/* A release over the same region clicks it, unless the finger scrolled. */
	if (scrolled == 0 && kind == app->press_kind && index == app->press_index)
		ui_click(app, kind, index);

	/* Nothing is held down any more. */
	app->press_kind = SE_HIT_NONE;
	app->press_index = -1;
	app->dirty = 1;
}

/* Carries out a click on a region. */
static void
ui_click(
	struct se_app *app,
	unsigned kind,
	int index)
{
	const struct se_page *page;
	int taken;

	/* Under a popup only its own controls click. */
	if (app->dialog.open != 0) {
		if (kind == SE_HIT_CONTROL)
			(void)se_dialog_press(app, index);
		return;
	}

	/* A row of the list and a tile of Home both open their page. */
	if (kind == SE_HIT_PAGE_ROW || kind == SE_HIT_TILE) {
		se_ui_go(app, (unsigned)index);
		return;
	}

	/* A result of the search opens its page. */
	if (kind == SE_HIT_RESULT) {
		se_search_press(app, index);
		return;
	}

	/* The Welcome's own controls. */
	if (kind == SE_HIT_CONTROL && app->welcome != 0) {
		taken = se_welcome_press(app, index);
		if (taken)
			return;
	}

	/* A page's own control is the page's to carry out. */
	if (kind == SE_HIT_CONTROL) {
		page = &se_pages[app->page];
		if (page->press != NULL)
			page->press(app, index);
		app->dirty = 1;
	}
}

/*
 * A finger lands: it stops what flies and holds the pane under it, so that a
 * drag of it scrolls that pane (the list's rows scroll the list).  Returns 1
 * when it caught the pane gliding, a touch that presses nothing.
 */
static int
ui_touch_press(
	struct se_app *app,
	const struct se_event *event,
	unsigned kind)
{
	const struct kl_rect *page;
	struct se_touch_scroll *touch;
	uint64_t now_us;
	double x;
	double y;
	int pane;
	int gliding;
	int caught;

	/* A control it drags starts where it lands. */
	touch = &app->touch;
	touch->drag_x = event->touch_x;
	touch->drag_y = event->touch_y;

	/* The pane under the finger: the list for its rows and its ground, else the page when the finger is on it, else none. */
	page = &app->layout.page;
	pane = SE_KINETIC_NONE;
	if (kind == SE_HIT_PAGE_ROW || kind == SE_HIT_SIDEBAR) {
		pane = SE_KINETIC_SIDEBAR;
	} else if (event->x >= page->x &&
		   event->x < page->x + page->width &&
		   event->y >= page->y &&
		   event->y < page->y + page->height) {
		pane = SE_KINETIC_PAGE;
	}

	/* Whether this is the pane that flies, before the flight ends here. */
	gliding = 0;
	if (app->kinetic.flying != 0 && app->kinetic.pane == pane)
		gliding = 1;
	ui_kinetic_end(app, event->time, "input");
	app->kinetic.holding = 0;
	touch->held = 0;

	/* Outside both panes a finger only clicks. */
	if (pane == SE_KINETIC_NONE || app->kinetic.scroller == NULL)
		return 0;

	/* The scroller takes another pane than the one it flies from where that pane is; it holds its own already, past an end too. */
	if (gliding == 0)
		ui_kinetic_take(app, pane);

	/* The press stops it, and the pane shows where the scroller has it. */
	now_us = (uint64_t)event->time * 1000U;
	caught = kl_scroller_press(app->kinetic.scroller, now_us);
	(void)kl_scroller_step(app->kinetic.scroller, now_us, &x, &y);
	ui_kinetic_place(app, y);

	/* The finger is held where it touched, not yet a scroll. */
	touch->held = 1;
	touch->scrolling = 0;
	touch->start_x = event->touch_x;
	touch->start_y = event->touch_y;

	/* Its moves are kept for its speed at the lift; the motion is made at the first finger. */
	if (app->kinetic.motion == NULL) {
		if (app->kinetic.device == NULL)
			app->kinetic.device = kl_motion_device_create();
		app->kinetic.motion = kl_motion_create(app->kinetic.device);
	}
	kl_motion_begin(app->kinetic.motion);
	(void)kl_motion_add(app->kinetic.motion, event->touch_us, now_us, event->touch_x, event->touch_y);

	/* Succeeded: whether the finger caught a gliding pane. */
	return caught;
}

/* Follows a held finger: once it has moved far enough up or down, its pane scrolls with it and its press clicks nothing. */
static void
ui_touch_move(
	struct se_app *app,
	const struct se_event *event)
{
	struct se_touch_scroll *touch;
	uint64_t now_us;
	double x;
	double y;
	double moved_x;
	double moved_y;
	double distance_x;
	double distance_y;

	/* Every move counts toward the finger's speed, a small one too. */
	now_us = (uint64_t)event->time * 1000U;
	(void)kl_motion_add(app->kinetic.motion, event->touch_us, now_us, event->touch_x, event->touch_y);

	/* How far the finger has moved since it touched. */
	touch = &app->touch;
	moved_x = event->touch_x - touch->start_x;
	moved_y = event->touch_y - touch->start_y;
	distance_x = fabs(moved_x);
	distance_y = fabs(moved_y);

	/* A small move, or one more sideways than up or down, is still a tap. */
	if (touch->scrolling == 0) {
		if (distance_y < UI_TOUCH_SLOP)
			return;
		if (distance_x > distance_y)
			return;

		/* From here the finger scrolls: the region it pressed is let go without a click. */
		touch->scrolling = 1;
		app->press_kind = SE_HIT_NONE;
		app->press_index = -1;
		app->hover_kind = SE_HIT_NONE;
		app->hover_index = -1;
		se_log("TOUCH scroll start pane=%s", ui_touch_pane_word(app->kinetic.pane));
	}

	/* The content follows the finger's whole way from where it touched, past an end too. */
	kl_scroller_drag(app->kinetic.scroller, 0.0, moved_y);
	(void)kl_scroller_step(app->kinetic.scroller, now_us, &x, &y);
	ui_kinetic_place(app, y);
}

/*
 * Lets a held finger go: the pane it scrolled is thrown at its speed (not
 * one the compositor took), and one past an end comes back to it.  Returns 1
 * when the finger had scrolled its pane (its release then clicks nothing),
 * else 0.
 */
static int
ui_touch_release(
	struct se_app *app,
	const struct se_event *event)
{
	struct se_touch_scroll *touch;
	double vx;
	double vy;
	int scrolled;
	int flung;
	int scroll;
	int limit;
	int height;

	/* No finger held, nothing scrolled. */
	touch = &app->touch;
	if (touch->held == 0)
		return 0;

	/* The finger is gone. */
	scrolled = touch->scrolling;
	touch->held = 0;
	touch->scrolling = 0;

	/* Its speed at the lift, when it scrolled and was not taken away. */
	vx = 0.0;
	vy = 0.0;
	if (scrolled != 0 && event->cancelled == 0)
		(void)kl_motion_velocity(app->kinetic.motion, event->touch_us, &vx, &vy);
	kl_motion_end(app->kinetic.motion);

	/* The pane flies on at that speed, or settles back from past an end; the ticks move it on. */
	flung = kl_scroller_release(app->kinetic.scroller, (uint64_t)event->time * 1000U, 0.0, vy);
	if (flung != 0 || app->kinetic.past != 0) {
		app->kinetic.flying = 1;
		app->kinetic.started = event->time;
		app->kinetic.from = ui_pane_scroll(app, app->kinetic.pane, &limit, &height);
		app->dirty = 1;
	}

	/* A scroll it made says where its pane was at the lift (the tests read it). */
	if (scrolled != 0) {
		scroll = ui_pane_scroll(app, app->kinetic.pane, &limit, &height);
		se_log("TOUCH scroll end pane=%s scroll=%d velocity=%.0f", ui_touch_pane_word(app->kinetic.pane), scroll, vy);
	}

	/* Reports whether the finger scrolled. */
	return scrolled;
}

/*
 * Gives where across the window a dragged control is to be, and sets where
 * down it (drag_y).  It goes with the mouse's pointer, and behind a finger on
 * a slack string, so that its value does not flicker under a finger that
 * rests; where the finger's last move left it is where a lift leaves it.
 */
static int
ui_drag_place(
	struct se_app *app,
	const struct se_event *event)
{
	struct se_touch_scroll *touch;

	/* The mouse's pointer does not tremble. */
	if (event->touch == 0) {
		app->drag_y = event->y;
		return event->x;
	}

	/* A finger's move pulls the place behind it once the slack is used up. */
	touch = &app->touch;
	if (event->type == SE_EVENT_MOTION) {
		touch->drag_x = fmin(fmax(touch->drag_x, event->touch_x - UI_DRAG_STILL), event->touch_x + UI_DRAG_STILL);
		touch->drag_y = fmin(fmax(touch->drag_y, event->touch_y - UI_DRAG_STILL), event->touch_y + UI_DRAG_STILL);
	}

	/* The whole units there. */
	app->drag_y = (int)lround(touch->drag_y);
	return (int)lround(touch->drag_x);
}

/* Names a pane (SE_KINETIC_PAGE or SE_KINETIC_SIDEBAR), for the log. */
static const char *
ui_touch_pane_word(
	int pane)
{
	/* The list of pages. */
	if (pane == SE_KINETIC_SIDEBAR)
		return "list";

	/* The page. */
	return "page";
}

/* Tells whether the region a point is on (the latest recorded of its kind and index) is one a finger's drag moves. */
static int
ui_hit_drags(
	const struct se_app *app,
	unsigned kind,
	int index)
{
	int found;

	/* From the latest region back, the one ui_hit_at takes. */
	for (found = app->hit_count - 1; found >= 0; found--) {
		if (app->hits[found].kind != kind || app->hits[found].index != index)
			continue;
		return app->hits[found].drags;
	}

	/* No such region. */
	return 0;
}

/* Gives a pane to the panes' scroller from where it is, within its ends. */
static void
ui_kinetic_take(
	struct se_app *app,
	int pane)
{
	int scroll;
	int limit;
	int height;

	/* The scroller holds this pane from now on. */
	app->kinetic.pane = pane;
	scroll = ui_pane_scroll(app, pane, &limit, &height);
	(void)kl_scroller_set_bounds(app->kinetic.scroller, 0.0, 0.0, 0.0, (double)limit, 1.0, (double)height);
	kl_scroller_set_position(app->kinetic.scroller, 0.0, (double)scroll);
}

/*
 * Scrolls the pane under the pointer by the wheel.  A touch pad's fingers
 * hold the pane they began on until they lift: libkeiland's scroller moves it
 * with them and keeps their moves for the velocity; a wheel ends a flight.
 */
static void
ui_scroll(
	struct se_app *app,
	const struct se_event *event)
{
	const struct kl_rect *list;
	double x;
	double y;
	int pane;

	/* Nothing scrolls under a popup. */
	if (app->dialog.open != 0)
		return;

	/* The list when the pointer is over it, else the page. */
	list = &app->layout.sidebar;
	pane = SE_KINETIC_PAGE;
	if (event->x >= list->x &&
	    event->x < list->x + list->width &&
	    event->y >= list->y &&
	    event->y < list->y + list->height)
		pane = SE_KINETIC_SIDEBAR;

	/* Fingers that have not moved only stop a flight. */
	if (event->source == SE_SOURCE_FINGER && event->distance == 0.0) {
		ui_scroll_rest(app, pane, event);
		return;
	}

	/* A wheel (or fingers without a scroller) moves the pane at once, and stops what flies. */
	ui_kinetic_end(app, event->time, "input");
	if (event->source != SE_SOURCE_FINGER || app->kinetic.scroller == NULL) {
		app->kinetic.holding = 0;
		(void)ui_scroll_by(app, pane, event->scroll);
		return;
	}

	/* The fingers' first move: the scroller takes the pane from where it is, within its ends, and a finger on the screen lets it go. */
	if (app->kinetic.holding == 0) {
		app->kinetic.holding = 1;
		app->touch.held = 0;
		ui_kinetic_take(app, pane);
		se_log("KINETIC hold pane=%s", pane == SE_KINETIC_SIDEBAR ? "list" : "page");
	}

	/* The scroller follows the fingers (their times are the compositor's, its steps the clock's), and the pane follows it. */
	(void)kl_scroller_axis(app->kinetic.scroller, 0.0, event->distance, (uint64_t)event->axis_ms * 1000U, (uint64_t)event->time * 1000U);
	(void)kl_scroller_step(app->kinetic.scroller, (uint64_t)event->time * 1000U, &x, &y);
	ui_kinetic_place(app, y);
}

/*
 * Two fingers come to the touch pad and have not moved.  A flight stops; when
 * they are over the pane that flies, the scroller takes it from where it is,
 * so that a throw after it goes on faster, as after any catch.  A pane at
 * rest is left alone.
 */
static void
ui_scroll_rest(
	struct se_app *app,
	int pane,
	const struct se_event *event)
{
	double x;
	double y;
	int limit;
	int height;
	int scroll;

	/* Nothing flies. */
	if (app->kinetic.flying == 0)
		return;
	ui_kinetic_end(app, event->time, "input");

	/* Fingers over another pane stop the flight where it is. */
	if (pane != app->kinetic.pane) {
		scroll = ui_pane_scroll(app, app->kinetic.pane, &limit, &height);
		kl_scroller_set_position(app->kinetic.scroller, 0.0, (double)scroll);
		return;
	}

	/* The scroller holds the pane from where it is; their moves go on from here. */
	app->kinetic.holding = 1;
	app->touch.held = 0;
	(void)kl_scroller_axis(app->kinetic.scroller, 0.0, 0.0, (uint64_t)event->axis_ms * 1000U, (uint64_t)event->time * 1000U);
	(void)kl_scroller_step(app->kinetic.scroller, (uint64_t)event->time * 1000U, &x, &y);
	ui_kinetic_place(app, y);
}

/*
 * The touch pad's fingers lift: the pane they held flies on at their
 * velocity, as libkeiland's scroller throws it, unless they rested; one held
 * past its end comes back to it.
 */
static void
ui_scroll_stop(
	struct se_app *app,
	const struct se_event *event)
{
	double vx;
	double vy;
	int limit;
	int height;
	int flung;

	/* Only a pane the fingers hold. */
	if (app->kinetic.holding == 0)
		return;
	app->kinetic.holding = 0;

	/* The scroller throws it at their velocity, by the compositor's times of their moves; too slow a one throws nothing. */
	flung = kl_scroller_axis_stop(app->kinetic.scroller, (uint64_t)event->axis_ms * 1000U, (uint64_t)event->time * 1000U, &vx, &vy);
	if (flung == 0 && app->kinetic.past == 0) {
		se_log("KINETIC none pane=%s velocity=%.0f", app->kinetic.pane == SE_KINETIC_SIDEBAR ? "list" : "page", vy);
		return;
	}

	/* The flight, which the ticks move on. */
	app->kinetic.flying = 1;
	app->kinetic.started = event->time;
	app->kinetic.from = ui_pane_scroll(app, app->kinetic.pane, &limit, &height);
	app->dirty = 1;
	se_log("KINETIC start pane=%s velocity=%.0f", app->kinetic.pane == SE_KINETIC_SIDEBAR ? "list" : "page", vy);
}

/*
 * Scrolls a pane (SE_KINETIC_PAGE or SE_KINETIC_SIDEBAR) by an amount
 * within its ends; returns 1 when it moved.
 */
static int
ui_scroll_by(
	struct se_app *app,
	int pane,
	int amount)
{
	int before;
	int limit;

	/* The page. */
	if (pane != SE_KINETIC_SIDEBAR) {
		before = app->page_scroll;
		ui_scroll_page(app, amount);
		if (app->page_scroll == before)
			return 0;
		return 1;
	}

	/* The list. */
	before = app->sidebar_scroll;
	limit = app->sidebar_extent - app->layout.sidebar.height;
	app->sidebar_scroll = ui_clamp(app->sidebar_scroll + amount, 0, limit);
	if (app->sidebar_scroll == before)
		return 0;
	app->dirty = 1;

	/* Succeeded: the list moved. */
	return 1;
}

/*
 * Moves a flight on to a time: the pane where libkeiland's scroller has it,
 * past an end and back too; the flight ends when the scroller rests.  Each
 * step asks for a frame.
 */
static void
ui_kinetic_step(
	struct se_app *app,
	uint64_t now)
{
	double x;
	double y;
	int moving;

	/* Nothing flies. */
	if (app->kinetic.flying == 0)
		return;
	app->dirty = 1;

	/* The pane where the scroller has it now. */
	moving = kl_scroller_step(app->kinetic.scroller, now * 1000U, &x, &y);
	ui_kinetic_place(app, y);

	/* At rest: the flight is over. */
	if (moving == 0)
		ui_kinetic_end(app, now, "rest");
}

/*
 * Ends a flight, if one is under way, and draws the pane within its ends
 * again.  The log says why, how long it flew, how far the pane went, where
 * it is and the furthest it scrolls.
 */
static void
ui_kinetic_end(
	struct se_app *app,
	uint64_t now,
	const char *why)
{
	int scroll;
	int limit;
	int height;

	/* The flight's line. */
	if (app->kinetic.flying != 0) {
		scroll = ui_pane_scroll(app, app->kinetic.pane, &limit, &height);
		se_log("KINETIC stop pane=%s why=%s ms=%d moved=%d scroll=%d limit=%d", app->kinetic.pane == SE_KINETIC_SIDEBAR ? "list" : "page", why,
		    (int)(now - app->kinetic.started), scroll - app->kinetic.from, scroll, limit);
	}
	app->kinetic.flying = 0;

	/* Nothing shows past an end. */
	if (app->kinetic.past != 0)
		app->dirty = 1;
	app->kinetic.past = 0;
}

/*
 * Puts the pane the fingers scroll where the scroller has it (rounded): its
 * scroll within its ends, and how far past one it shows.
 */
static void
ui_kinetic_place(
	struct se_app *app,
	double position)
{
	int scroll;
	int wanted;
	int within;
	int limit;
	int height;

	/* The pane's scroll now, and the one the scroller has, within the ends. */
	scroll = ui_pane_scroll(app, app->kinetic.pane, &limit, &height);
	wanted = (int)lround(position);
	within = ui_clamp(wanted, 0, limit);

	/* The pane moved by the difference; the rest shows past the end. */
	if (within != scroll)
		(void)ui_scroll_by(app, app->kinetic.pane, within - scroll);
	if (app->kinetic.past != wanted - within)
		app->dirty = 1;
	app->kinetic.past = wanted - within;
}

/* Gives a pane's scroll, the furthest it scrolls and its height (SE_KINETIC_PAGE or SE_KINETIC_SIDEBAR). */
static int
ui_pane_scroll(
	const struct se_app *app,
	int pane,
	int *limit,
	int *height)
{
	/* The list. */
	if (pane == SE_KINETIC_SIDEBAR) {
		*height = app->layout.sidebar.height;
		*limit = app->sidebar_extent - *height;
		if (*limit < 0)
			*limit = 0;
		return app->sidebar_scroll;
	}

	/* The page. */
	*height = app->layout.page.height;
	*limit = app->page_extent - *height;
	if (*limit < 0)
		*limit = 0;

	/* Succeeded: the page's scroll. */
	return app->page_scroll;
}

/* Carries out a key: the history, the pages in the list's order, the page's scroll, and closing. */
static void
ui_key(
	struct se_app *app,
	const struct se_event *event)
{
	const struct kl_rect *pane;
	const struct se_page *page;
	int used;

	/* Only a press does anything. */
	if (event->pressed == 0)
		return;

	/* A popup takes every key. */
	used = se_dialog_key(app, event);
	if (used != 0) {
		app->dirty = 1;
		return;
	}

	/* Ctrl+F gives the keyboard to the titlebar's search (when the compositor's menus did not take it). */
	if ((event->modifiers & SE_MOD_CTRL) != 0U && event->key == SE_KEY_F) {
		se_search_focus(app);
		return;
	}

	/* While the search's results are shown, Up, Down, Enter and Esc are the search's. */
	if (app->search.active != 0) {
		/* Up chooses the result before. */
		if (event->key == SE_KEY_UP) {
			se_search_step(app, -1);
			return;
		}

		/* Down chooses the result after. */
		if (event->key == SE_KEY_DOWN) {
			se_search_step(app, 1);
			return;
		}

		/* Enter opens the chosen result. */
		if (event->key == SE_KEY_ENTER) {
			(void)se_search_open_chosen(app);
			return;
		}

		/* Esc ends the search. */
		if (event->key == SE_KEY_ESC) {
			se_search_end(app);
			return;
		}
	}

	/* The page takes the key first (a text field that has the keyboard), unless the results hide it. */
	page = &se_pages[app->page];
	if (page->key != NULL && app->search.active == 0) {
		used = page->key(app, event);
		if (used != 0) {
			app->key_shown = 0;
			app->dirty = 1;
			return;
		}
	}

	/* The page's controls take Tab, and the keys that press or move the one ringed. */
	if (app->search.active == 0 && app->welcome == 0) {
		used = ui_control_key(app, event);
		if (used != 0) {
			app->dirty = 1;
			return;
		}
	}

	/* The Welcome's keys: Enter, Esc, Alt with the arrows. */
	if (app->welcome != 0) {
		used = se_welcome_key(app, event);
		if (used != 0) {
			app->dirty = 1;
			return;
		}
	}

	/* Alt with the arrows walks the history. */
	if ((event->modifiers & SE_MOD_ALT) != 0U) {
		if (event->key == SE_KEY_LEFT)
			ui_back(app);
		if (event->key == SE_KEY_RIGHT)
			ui_forward(app);
		return;
	}

	/* Ctrl+W and Ctrl+Q close the window (when the compositor's menus did not take them). */
	if ((event->modifiers & SE_MOD_CTRL) != 0U) {
		if (event->key == SE_KEY_W || event->key == SE_KEY_Q)
			app->request = SE_REQUEST_CLOSE;
		return;
	}

	/* Each key alone. */
	pane = &app->layout.page;
	switch (event->key) {
	case SE_KEY_UP:
		app->key_shown = 0;
		app->dirty = 1;
		ui_step_page(app, -1);
		break;
	case SE_KEY_DOWN:
		app->key_shown = 0;
		app->dirty = 1;
		ui_step_page(app, 1);
		break;
	case SE_KEY_PAGE_UP:
		ui_scroll_page(app, -(pane->height - UI_PAGE_OVERLAP));
		break;
	case SE_KEY_PAGE_DOWN:
		ui_scroll_page(app, pane->height - UI_PAGE_OVERLAP);
		break;
	case SE_KEY_HOME:
		ui_scroll_page(app, -app->page_extent);
		break;
	case SE_KEY_END:
		ui_scroll_page(app, app->page_extent);
		break;
	case SE_KEY_ESC:
		/* Esc goes back, as a browser does. */
		ui_back(app);
		break;
	default:
		break;
	}
}

/* Finds the region of the last frame that is a page's control of an index: its place among the hits, or -1. */
static int
ui_control_find(
	const struct se_app *app,
	int index)
{
	int position;

	/* The first one recorded. */
	for (position = 0; position < app->hit_count; position++) {
		if (app->hits[position].kind == SE_HIT_CONTROL && app->hits[position].index == index)
			return position;
	}

	/* Not on the page. */
	return -1;
}

/*
 * Moves the keyboard's ring to the next control of the page (direction 1) or
 * the one before (-1), round the ends; without a ring yet, to the first or the
 * last.  Returns 1, or 0 when the page has no control to move to.
 */
static int
ui_control_step(
	struct se_app *app,
	int direction)
{
	const struct se_hit *hit;
	int position;
	int found;
	int tried;

	/* Where the ring is now; without one, before the first control or after the last. */
	position = -1;
	if (app->key_shown != 0)
		position = ui_control_find(app, app->key_control);
	if (position < 0 && direction < 0)
		position = app->hit_count;

	/* The next control round the page that is not the one the ring is on. */
	found = -1;
	for (tried = 0; tried < app->hit_count && found < 0; tried++) {
		position += direction;
		if (position >= app->hit_count)
			position = 0;
		if (position < 0)
			position = app->hit_count - 1;
		hit = &app->hits[position];
		if (hit->kind != SE_HIT_CONTROL)
			continue;
		if (app->key_shown != 0 && hit->index == app->key_control)
			continue;
		found = position;
	}

	/* A page without controls. */
	if (found < 0)
		return 0;

	/* The ring on it, and the page scrolled to show it. */
	app->key_control = app->hits[found].index;
	app->key_shown = 1;
	ui_control_reveal(app, &app->hits[found].rect);
	app->dirty = 1;
	se_log("KEYS control=%d", app->key_control);

	/* Moved. */
	return 1;
}

/* Scrolls the page until a control's rectangle is in its pane, with room round it. */
static void
ui_control_reveal(
	struct se_app *app,
	const struct kl_rect *rect)
{
	const struct kl_rect *page;
	int amount;

	/* How far it lies above or below the pane. */
	page = &app->layout.page;
	amount = 0;
	if (rect->y < page->y) {
		amount = rect->y - page->y - UI_REVEAL_MARGIN;
	} else if (rect->y + rect->height > page->y + page->height) {
		amount = rect->y + rect->height - page->y - page->height + UI_REVEAL_MARGIN;
	}

	/* Scrolled by it, within the page. */
	if (amount != 0)
		ui_scroll_page(app, amount);
}

/* Moves the slider at a place among the hits by one of its steps, as a drag that starts and ends there. */
static void
ui_control_slide(
	struct se_app *app,
	int position,
	int direction)
{
	const struct se_page *page;
	struct se_hit hit;
	int step;
	int first;
	int last;
	int x;

	/* Only a slider of a page that drags (the hit is copied: the drag's start draws again). */
	hit = app->hits[position];
	page = &se_pages[app->page];
	if (hit.slider == 0 || page->drag == NULL)
		return;

	/* One step along the track from the knob, not past its ends. */
	step = (hit.rect.width - 24 + hit.slider / 2) / hit.slider;
	if (step < 1)
		step = 1;
	x = hit.knob + direction * step;
	first = hit.rect.x + 12;
	last = hit.rect.x + hit.rect.width - 12;
	if (x < first)
		x = first;
	if (x > last)
		x = last;

	/* Held and let go at once, so that the value is kept. */
	app->drag_y = hit.rect.y + hit.rect.height / 2;
	page->drag(app, hit.index, x, SE_DRAG_START);
	page->drag(app, hit.index, x, SE_DRAG_END);
	app->dirty = 1;
}

/*
 * Carries out a key for the page's controls: Tab and Shift+Tab move the ring,
 * and while it shows, Space and Enter press its control, Left and Right step
 * it, and Esc takes it away.  Returns 1 when the key was used.
 */
static int
ui_control_key(
	struct se_app *app,
	const struct se_event *event)
{
	int position;

	/* Tab moves the ring, back with Shift; no other key here takes a modifier. */
	if (event->key == SE_KEY_TAB) {
		if ((event->modifiers & ~SE_MOD_SHIFT) != 0U)
			return 0;
		if ((event->modifiers & SE_MOD_SHIFT) != 0U)
			return ui_control_step(app, -1);
		return ui_control_step(app, 1);
	}
	if (event->modifiers != 0U || app->key_shown == 0)
		return 0;

	/* Esc takes the ring away and nothing else. */
	if (event->key == SE_KEY_ESC) {
		app->key_shown = 0;
		return 1;
	}

	/* The control ringed; gone from the page, the ring goes with it. */
	position = ui_control_find(app, app->key_control);
	if (position < 0) {
		app->key_shown = 0;
		return 0;
	}

	/* Space and Enter click it, once: a held key's repeats do not press again. */
	if (event->key == SE_KEY_SPACE || event->key == SE_KEY_ENTER) {
		if (event->repeat == 0)
			ui_click(app, SE_HIT_CONTROL, app->key_control);
		return 1;
	}

	/* Left and Right step a slider, and do nothing on another control. */
	if (event->key == SE_KEY_LEFT) {
		ui_control_slide(app, position, -1);
		return 1;
	}
	if (event->key == SE_KEY_RIGHT) {
		ui_control_slide(app, position, 1);
		return 1;
	}

	/* Not a key of the ring's. */
	return 0;
}

/* Draws the ring round the keyboard's control in the frame drawn, or takes the ring away when that control is not in it. */
static void
ui_control_ring(
	struct se_app *app,
	struct kl_canvas *canvas)
{
	const struct kl_rect *rect;
	int position;

	/* None shown, and none under a popup, the search's results or the Welcome. */
	if (app->key_shown == 0)
		return;
	if (app->dialog.open != 0 || app->search.active != 0 || app->welcome != 0) {
		app->key_shown = 0;
		return;
	}

	/* The control, where this frame drew it. */
	position = ui_control_find(app, app->key_control);
	if (position < 0) {
		app->key_shown = 0;
		return;
	}

	/* The accent's ring, just round it. */
	rect = &app->hits[position].rect;
	kl_canvas_round_border(canvas, (float)(rect->x - UI_RING_GAP), (float)(rect->y - UI_RING_GAP), (float)(rect->width + 2 * UI_RING_GAP), (float)(rect->height + 2 * UI_RING_GAP), UI_RING_RADIUS, UI_RING_WIDTH, SE_COLOR_ACCENT);
}

/* Shows the page before or after the one shown, in the list's order (Home goes to the first). */
static void
ui_step_page(
	struct se_app *app,
	int direction)
{
	unsigned page;

	/* From Home, down is the first page and up stays. */
	if (app->page == SE_PAGE_HOME) {
		if (direction > 0)
			se_ui_go(app, SE_PAGE_HOME + 1);
		return;
	}

	/* The neighbour in the list; the ends stay. */
	page = app->page;
	if (direction < 0 && page > SE_PAGE_HOME + 1)
		page--;
	if (direction > 0 && page + 1 < SE_PAGES)
		page++;
	se_ui_go(app, page);
}

/* Scrolls the page by an amount of pixels, within its extent. */
static void
ui_scroll_page(
	struct se_app *app,
	int amount)
{
	int limit;
	int scroll;

	/* The furthest the page scrolls is its extent less its pane. */
	limit = app->page_extent - app->layout.page.height;
	scroll = ui_clamp(app->page_scroll + amount, 0, limit);

	/* A change needs a frame. */
	if (scroll != app->page_scroll) {
		app->page_scroll = scroll;
		app->dirty = 1;
	}
}

/* Shows the page before in the history. */
static void
ui_back(
	struct se_app *app)
{
	int stepped;

	/* A search shown goes back to the page it covers. */
	if (app->search.active != 0) {
		se_search_end(app);
		return;
	}

	/* About's licenses step back one view first. */
	if (app->page == SE_PAGE_ABOUT) {
		stepped = se_licenses_back(app);
		if (stepped)
			return;
	}

	/* The first step has nothing before it. */
	if (app->history_index <= 0)
		return;

	/* The step before, from its top, without the keyboard's ring. */
	app->key_shown = 0;
	app->history_index--;
	app->page = app->history[app->history_index];
	app->page_scroll = 0;
	app->reveal = 1;
	app->apps.loaded = 0;
	app->dirty = 1;
	se_log("PAGE %s back", se_pages[app->page].word);
}

/* Shows the page after in the history. */
static void
ui_forward(
	struct se_app *app)
{
	/* The newest step has nothing after it. */
	if (app->history_index + 1 >= app->history_count)
		return;

	/* A search shown gives way to the step after, and About's licenses close behind it. */
	se_search_end(app);
	se_licenses_leave(app);

	/* The step after, from its top, without the keyboard's ring. */
	app->key_shown = 0;
	app->history_index++;
	app->page = app->history[app->history_index];
	app->page_scroll = 0;
	app->reveal = 1;
	app->apps.loaded = 0;
	app->dirty = 1;
	se_log("PAGE %s forward", se_pages[app->page].word);
}

/* Keeps a value between a minimum and a maximum (a maximum below the minimum counts as the minimum). */
static int
ui_clamp(
	int value,
	int minimum,
	int maximum)
{
	/* A maximum below the minimum leaves only the minimum. */
	if (maximum < minimum)
		maximum = minimum;

	/* Below the range. */
	if (value < minimum)
		return minimum;

	/* Above the range. */
	if (value > maximum)
		return maximum;

	/* Within it. */
	return value;
}

/*
 * Lists the page's controls in the log when they differ from the last
 * list ("ZSETTINGS CONTROL index=N x= y= width= height=", window
 * coordinates; a search's result is a RESULT line), so that a test finds
 * a control it is to click.
 */
static void
ui_log_controls(
	struct se_app *app)
{
	const struct se_hit *hit;
	int count;
	int index;
	int same;
	int differs;

	/* The controls of this frame, gathered at the front of the list kept. */
	count = 0;
	same = 1;
	for (index = 0; index < app->hit_count; index++) {
		hit = &app->hits[index];
		if (hit->kind != SE_HIT_CONTROL && hit->kind != SE_HIT_RESULT)
			continue;

		/* A control past the logged ones, or that differs from the one logged at its place. */
		if (count >= app->logged_count) {
			same = 0;
		} else {
			differs = memcmp(&app->logged[count], hit, sizeof(*hit));
			if (differs != 0)
				same = 0;
		}

		/* It is kept for the next frame. */
		app->logged[count] = *hit;
		count++;
	}

	/* Nothing moved, came or went. */
	if (same != 0 && count == app->logged_count)
		return;

	/* The new list. */
	app->logged_count = count;
	se_log("LAYOUT page=%s controls=%d", se_pages[app->page].word, count);
	for (index = 0; index < count; index++) {
		hit = &app->logged[index];
		if (hit->kind == SE_HIT_RESULT) {
			se_log("RESULT index=%d x=%d y=%d width=%d height=%d", hit->index, hit->rect.x, hit->rect.y, hit->rect.width, hit->rect.height);
		} else {
			se_log("CONTROL index=%d x=%d y=%d width=%d height=%d", hit->index, hit->rect.x, hit->rect.y, hit->rect.width, hit->rect.height);
		}
	}
}

/* Finds the rectangle of a region of the last frame by its kind and index; returns 1 when it is there. */
static int
ui_hit_rect(
	const struct se_app *app,
	unsigned kind,
	int index,
	struct kl_rect *rect)
{
	int found;

	/* From the latest region back, as the pointer finds them. */
	for (found = app->hit_count - 1; found >= 0; found--) {
		if (app->hits[found].kind != kind || app->hits[found].index != index)
			continue;
		*rect = app->hits[found].rect;
		return 1;
	}

	/* Not in the last frame. */
	return 0;
}

/*
 * Draws the window's frame, all of it (part NULL) or clipped to one part
 * of the window, the rest keeping the last frame's pixels.
 */
static void
ui_draw_frame(
	struct se_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *part)
{
	struct kl_rect whole;

	/* The clickable regions are recorded again by this drawing. */
	app->hit_count = 0;

	/* The window's ground: clear on glass (the desktop shows between the panes), else a quiet light gradient. */
	whole.x = 0;
	whole.y = 0;
	whole.width = app->width;
	whole.height = app->height;
	if (part != NULL)
		kl_canvas_clip_push(canvas, part);
	if (app->glass != 0) {
		kl_canvas_clear(canvas);
	} else {
		kl_canvas_gradient(canvas, &whole, SE_COLOR_BACKGROUND_TOP, SE_COLOR_BACKGROUND_BOTTOM);
	}

	/* The list of pages, when shown, then the page; the text fields in their own frame of input (widgets.c). */
	se_fields_begin(app->now * 1000U);
	if (app->show_sidebar != 0)
		ui_draw_sidebar(app, canvas);
	ui_draw_page(app, canvas);
	se_dialog_draw(app, canvas);
	(void)se_fields_end(app->now * 1000U);
	if (part != NULL)
		kl_canvas_clip_pop(canvas);
}

/*
 * Adds a region, with UI_DAMAGE_MARGIN round it (a lit row's edge and
 * shadow), to the parts of the window the next frame draws, and asks for that
 * frame: merged with a near part, else a part of its own (SE_DAMAGE_PARTS at
 * most), else merged with the last part.
 */
static void
ui_damage_add(
	struct se_app *app,
	const struct kl_rect *rect)
{
	struct kl_rect grown;
	int near;

	/* The region and its margin. */
	grown.x = rect->x - UI_DAMAGE_MARGIN;
	grown.y = rect->y - UI_DAMAGE_MARGIN;
	grown.width = rect->width + 2 * UI_DAMAGE_MARGIN;
	grown.height = rect->height + 2 * UI_DAMAGE_MARGIN;

	/* The first region is the first part. */
	if (app->hover_pending == 0) {
		app->hover_damage[0] = grown;
		app->hover_pending = 1;
		return;
	}

	/* Whether the region is near the first part. */
	near = ui_damage_near(&app->hover_damage[0], &grown);

	/* A region near the first part widens it; one far from it is a part of its own, or widens the last part without room. */
	if (near != 0) {
		ui_rect_union(&app->hover_damage[0], &grown);
	} else if (app->hover_pending < SE_DAMAGE_PARTS) {
		app->hover_damage[app->hover_pending] = grown;
		app->hover_pending++;
	} else {
		ui_rect_union(&app->hover_damage[SE_DAMAGE_PARTS - 1], &grown);
	}

	/* A single part is all there is. */
	if (app->hover_pending < 2)
		return;

	/* Two parts that have grown near each other become one. */
	near = ui_damage_near(&app->hover_damage[0], &app->hover_damage[1]);
	if (near != 0) {
		ui_rect_union(&app->hover_damage[0], &app->hover_damage[1]);
		app->hover_pending = 1;
	}
}

/*
 * Tells whether two damage regions are drawn as one part (1): when they
 * overlap, or when the box round both is not much larger than the two
 * together, so one pass over the frame costs less than two.
 */
static int
ui_damage_near(
	const struct kl_rect *first,
	const struct kl_rect *second)
{
	struct kl_rect box;
	long box_area;
	long apart_area;

	/* The box round both, and what the two cover on their own. */
	box = *first;
	ui_rect_union(&box, second);
	box_area = (long)box.width * (long)box.height;
	apart_area = (long)first->width * (long)first->height + (long)second->width * (long)second->height;

	/* A box at most half again as large as the two is drawn as one. */
	if (2L * box_area <= 3L * apart_area)
		return 1;

	/* Reports that they are far apart. */
	return 0;
}

/* Widens a rectangle to hold another as well. */
static void
ui_rect_union(
	struct kl_rect *into,
	const struct kl_rect *rect)
{
	int right;
	int bottom;

	/* The far edges of both. */
	right = into->x + into->width;
	if (rect->x + rect->width > right)
		right = rect->x + rect->width;
	bottom = into->y + into->height;
	if (rect->y + rect->height > bottom)
		bottom = rect->y + rect->height;

	/* The near edges of both, and the size between them. */
	if (rect->x < into->x)
		into->x = rect->x;
	if (rect->y < into->y)
		into->y = rect->y;
	into->width = right - into->x;
	into->height = bottom - into->y;
}

/*
 * Asks for one region of the last frame to be drawn again alone, or for the
 * whole frame when the region is not in it.  A frame drawn whole anyway needs
 * nothing more.
 */
static void
ui_redraw_region(
	struct se_app *app,
	unsigned kind,
	int index)
{
	struct kl_rect rect;
	int found;

	/* The whole frame is drawn anyway. */
	if (app->dirty != 0)
		return;

	/* The region's place in the last frame. */
	memset(&rect, 0, sizeof(rect));
	found = ui_hit_rect(app, kind, index, &rect);

	/* A region the last frame did not draw: the whole frame is drawn again. */
	if (found == 0) {
		app->dirty = 1;
		return;
	}

	/* Only the region is drawn again. */
	ui_damage_add(app, &rect);
}

/*
 * Follows the window's keyboard focus.  The chosen page's row in the list
 * is the only thing drawn differently with and without it (the accent, or
 * grey), so only that row is drawn again, and nothing when the focus did
 * not change or no row of the list shows the page.
 */
static void
ui_focus(
	struct se_app *app,
	int focused)
{
	/* A focus the window already had changes nothing. */
	if (focused == app->focused)
		return;

	/* The focus from now on, which the list's drawing reads. */
	app->focused = focused;

	/* Without the list of pages nothing shows the focus. */
	if (app->show_sidebar == 0)
		return;

	/* Home has no row in the list. */
	if (app->page == SE_PAGE_HOME)
		return;

	/* The chosen page's row is drawn again in its new colours. */
	ui_redraw_region(app, SE_HIT_PAGE_ROW, (int)app->page);
}
