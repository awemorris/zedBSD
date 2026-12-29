/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's view (WS155 p000; calendar.h).
 *
 * Three panes in Files' style: on the compositor's glass they are cards apart,
 * reaching the window's edges, with no ground between (the desktop shows
 * through); on an opaque window, white cards on a quiet blue ground.  At
 * the left the sidebar -- the places (Month View, Today, Search,
 * Settings), the calendars with their colors to show or hide, and a small
 * card of encouragement; in the middle the bar of the view (back and
 * forward a month, Today, Month / Week / Day, the search) over the months
 * one under another, Sunday's column a faint red and Saturday's a faint
 * blue, today in the accent, each day's events as small pills of their
 * calendar's color and its memos as outlined pills with a note; at the
 * right the panel to add an event -- a card for each kind with its icon in
 * 3D, to drag onto a date -- over the application's one memo (dragged by
 * its header onto a date, a copy is kept there as a memo) and the day
 * chosen: a small desk calendar in 3D, the date, and its events and memos
 * in full.  An item opens in the editor (to change, keep or delete it)
 * with a double click or tap on its pill in the months, or a click on its
 * row in the card of the day, the week or the day (ws155-p006); a click or
 * tap on a day where it has no item -- in the months, the week or the day
 * -- opens the editor on a new event of that day.  A kind of event dropped
 * on a day -- a cell of the months, a grey day of the month before or
 * after, or a column of the week or the day -- is kept there at once as an
 * event of the whole day and opened in the editor; Cancel leaves it kept,
 * Delete removes it.
 * A window too narrow for the panel shows the editor as a card over the
 * months, which takes every click on them while it is open.
 *
 * The motion is little and calm: the small desk calendar's page turns
 * over when the day chosen changes, and the cell something is dropped on
 * sinks for a moment.  Nothing moves by itself; with the motion reduced,
 * every change is at once.
 */

#include "calendar.h"
#include "event-text.h"
#include "model.h"

#include "userland/desktop/typed-log.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Pi. */
#define CAL_PI			3.14159265f

/*
 * The cards reach the window's edges, lining up with the floating titlebar.
 * Default pane widths, the minimum middle width before panes shrink, and the
 * narrow-window overlay editor card's fixed inset and width.
 */
#define CAL_SIDEBAR		212
#define CAL_PANEL		300
#define CAL_MAIN_LEAST		544
#define CAL_OVER_INSET		12
#define CAL_OVER_WIDTH		300

/* The widths under which the panel, and then the sidebar, are not shown. */
#define CAL_NO_PANEL		1020
#define CAL_NO_SIDEBAR		760

/* The months: the bar over them, the days' row, a month's heading, the margin, the least height of a cell. */
#define CAL_TOPBAR		60
#define CAL_WEEKDAYS		30
#define CAL_HEADING		52
#define CAL_GRID_PAD		12
#define CAL_CELL_MIN		84

/* An event's pill: its height and the space between. */
#define CAL_PILL		18
#define CAL_PILL_GAP		3

/* The panel's cards of the kinds of event, and the size of their icons. */
#define CAL_KIND_HEIGHT		108
#define CAL_ICON		56

/* The 3D target's factor over the picture, and the desk calendar's distance from the camera. */
#define CAL_SUPERSAMPLE		2
#define CAL_DESK_DISTANCE	6.4f

/* The motion's times: a page's turn, a cell's sink, a frame while something moves. */
#define CAL_FLIP_US		560000U
#define CAL_SINK_US		300000U
#define CAL_MOVING_MS		16

/* The memo: its header's and its words' heights, and the small desk calendar of the day chosen. */
#define CAL_MEMO_HEADER		30
#define CAL_MEMO_HEIGHT		150
#define CAL_MEMO_LEAST		60
#define CAL_DAY_MIN		(CAL_DAY_DESK_HEIGHT + 44)
#define CAL_DAY_DESK_WIDTH	76
#define CAL_DAY_DESK_HEIGHT	88

/* How far a press on a kind's card moves before it is a drag, and how long a notice shows. */
#define CAL_DRAG_START		6.0
#define CAL_NOTICE_US		4000000U

/* A page's picture. */
#define CAL_PAGE_WIDTH		240
#define CAL_PAGE_HEIGHT		272

/* The most events a cell lists. */
#define CAL_DAY_EVENTS		16U

/* The widgets' ids. */
#define CAL_ID_PREVIOUS		1U
#define CAL_ID_NEXT		2U
#define CAL_ID_TODAY		3U
#define CAL_ID_SEGMENT		4U
#define CAL_ID_MORE		6U
#define CAL_ID_PLACE		7U
#define CAL_ID_LIST		8U
#define CAL_ID_ADD_LIST		9U
#define CAL_ID_GRID		10U
#define CAL_ID_CELL		11U
#define CAL_ID_KIND		12U
#define CAL_ID_CUSTOM		13U
#define CAL_ID_MEMO_GRIP	14U
#define CAL_ID_MEMO_TEXT	15U
#define CAL_ID_DAY_ITEM		16U
#define CAL_ID_EDIT_TITLE	17U
#define CAL_ID_EDIT_START	18U
#define CAL_ID_EDIT_END		19U
#define CAL_ID_EDIT_ALL_DAY	20U
#define CAL_ID_EDIT_LIST	21U
#define CAL_ID_EDIT_SAVE	22U
#define CAL_ID_EDIT_DELETE	23U
#define CAL_ID_EDIT_CANCEL	24U
#define CAL_ID_LIST_ITEM	25U
#define CAL_ID_EDIT_VEIL	26U
#define CAL_ID_DAY_BLANK	27U
#define CAL_ID_EDIT_DATE	28U
#define CAL_ID_EDIT_TEXT	29U
#define CAL_ID_EDIT_DELETE_ALL	30U
#define CAL_ID_EDIT_KEEP	31U
#define CAL_ID_PANE		0xfd00U

/* The editor's date field, and what it places from the bottom of the editor: the calendars and the buttons. */
#define CAL_DATE_WIDTH		112
#define CAL_EDIT_LISTS		98
#define CAL_EDIT_BUTTONS	32

/* The years a date written in the editor may be in. */
#define CAL_EDIT_YEAR_FIRST	1900
#define CAL_EDIT_YEAR_LAST	2999

/* What is under a point in a month's cell: no item, an item's pill, or "+N more". */
#define VIEW_PILL_NONE		0
#define VIEW_PILL_ITEM		1
#define VIEW_PILL_MORE		2

/* The new event's hours: from 9 to 10. */
#define CAL_NEW_START		(9 * 60)
#define CAL_NEW_END		(10 * 60)

/* The colors: the ground (the dark appearance's is the theme's), the cards, Sunday's and Saturday's, the text of their numbers. */
#define CAL_COLOR_GROUND_TOP	kl_theme_choose(KL_RGB(0xeef4fd), kl_theme_default()->ground_top)
#define CAL_COLOR_GROUND_BOTTOM	kl_theme_choose(KL_RGB(0xdde8f8), kl_theme_default()->ground_bottom)
#define CAL_COLOR_CARD		kl_theme_choose(KL_RGBA(0xffffff, 238), KL_RGBA(0x262b34, 238))
#define CAL_COLOR_KIND_GLASS	kl_theme_choose(KL_RGBA(0xffffff, 110), KL_RGBA(0x2a2f38, 110))
#define CAL_COLOR_MEMO		KL_RGB(0xf59e0b)
#define CAL_COLOR_MEMO_EDGE	KL_RGBA(0x64748b, 120)
#define CAL_COLOR_SUNDAY	KL_RGBA(0xe5484d, 12)
#define CAL_COLOR_SATURDAY	KL_RGBA(0x2f7cf6U, 12)
#define CAL_COLOR_SUNDAY_TEXT	KL_RGB(0xd2434a)
#define CAL_COLOR_SATURDAY_TEXT	KL_RGB(0x2b6fd6)
#define CAL_COLOR_WHITE		KL_RGB(0xffffff)
#define CAL_COLOR_SURFACE	kl_theme_choose(KL_RGB(0xffffff), KL_RGB(0x23272f))

/*
 * One item of a day: an event or a memo kept there (its words), its time
 * as words (empty for all day), its calendar, and its index in the store.
 */
struct view_entry {
	const char *title;
	char time[16];
	enum cal_list list;
	const char *memo;
	long index;
	int start;
	int end;
	int all_day;
	int continued;
	unsigned marks;
	struct cal_date first;
	struct cal_date last;
};

/* Where the parts of a frame are. */
struct view_layout {
	struct kl_rect sidebar;
	struct kl_rect main;
	struct kl_rect panel;
	struct kl_rect topbar;
	struct kl_rect weekdays;
	struct kl_rect grid;
};

/* The places of the sidebar. */
static const char *const view_places[] = { "Month View", "Today" };
static const enum kl_icon view_place_icons[] = { KL_ICON_GRID, KL_ICON_RECENTS };

/* The kinds of event of the panel, in the icons' order, with what each holds and its calendar. */
static const char *const view_kinds[] = { "Work", "Personal", "Study", "Family" };
static const char *const view_kind_lines[] = { "Meeting, Task, Deadline", "Health, Hobby, Errand", "Class, Exam, Reading", "Birthday, School, Trip" };
static const enum cal_list view_kind_lists[] = { CAL_WORK, CAL_PERSONAL, CAL_STUDY, CAL_FAMILY };

/* The titles of a new event, by calendar. */
static const char *const view_new_titles[CAL_LISTS] = { "New Work Event", "New Personal Event", "New Family Event", "New Study Event" };

/* The views of the bar. */
static const char *const view_segments[] = { "Month", "Week", "Day" };

/* Card gap and corner radius for opaque (0) and glass (1) looks. */
static const struct pn_look view_looks[2] = {
	{ 12, 16.0f },
	{ 8, 16.0f }
};

/*
 * Resizable pane specifications in shrink order: the right-hand panel
 * shrinks before the left-hand calendars sidebar when room runs short.
 */
static const struct pn_spec view_pane_specs[2] = {
	{ "calendar.pane.panel", PN_RIGHT, 280, 460 },
	{ "calendar.pane.calendars", PN_LEFT, 180, 320 }
};

static const struct pn_look *view_look(const struct cal_view *view);
static void view_layout(const struct cal_view *view, int width, int height, struct view_layout *layout);
static void view_card(const struct cal_view *view, const struct kl_style *style, const struct kl_rect *rect, kl_color veil);
static void view_ground(struct cal_view *view, const struct kl_style *style, const struct view_layout *layout, int width, int height);
static void view_ground_draw(const struct cal_view *view, const struct kl_style *style, const struct view_layout *layout, int width, int height);
static void view_redraw_day(struct cal_view *view, const struct cal_date *before);
static void view_sidebar(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_topbar(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_weekdays(const struct kl_style *style, const struct kl_rect *area);
static void view_grid(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_cell(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *cell, const struct kl_rect *band, const struct cal_date *date, int inside, uint64_t now_us);
static void view_panel(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_desk(struct cal_view *view, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static int view_page(struct cal_view *view, const struct kl_style *style, int index, const struct cal_date *date);
static void view_keep_under(struct cal_view *view, const struct kl_style *style, const struct kl_rect *area);
static void view_let_go(struct cal_view *view, int kind, double x, double y, uint64_t now_us);
static unsigned view_drag_source(struct cal_view *view, struct kl_ui *ui, uint32_t id, int kind, const struct kl_rect *rect, uint64_t now_us);
static int view_memo(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, int top, int height, uint64_t now_us);
static void view_chosen_day(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *card, uint64_t now_us);
static void view_editor(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_editor_over(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *main, uint64_t now_us);
static void view_new(struct cal_view *view, enum cal_list list, const struct cal_date *date);
static void view_blank(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
static void view_edit(struct cal_view *view, long index, const struct view_entry *turn, uint64_t now_us);
static long view_edit_resolve(struct cal_view *view, uint64_t now_us);
static int view_fixed_when(const struct cal_view *view, const struct kl_style *style, int x, int y);
static void view_delete_confirm(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, struct kl_rect *button, uint64_t now_us);
static void view_edit_save(struct cal_view *view, uint64_t now_us);
static void view_edit_delete(struct cal_view *view, uint64_t now_us);
static int view_parse_minute(const char *text, int *minute);
static void view_copy_title(char *to, size_t size, const char *from);
static void view_list(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static int view_kind_cards(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_memo_drop(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
static void view_note_icon(struct kl_canvas *canvas, float x, float y, float size);
static int view_words(const struct kl_style *style, const char *text, int x, int y, int width, unsigned pixels, kl_color color, int draw);
static void view_ghost(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style);
static size_t view_day(const struct cal_view *view, const struct cal_date *date, struct view_entry *entries, size_t size);
static void view_model_show(const struct cal_view *view);
static void view_select(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
static void view_show(struct cal_view *view, const struct cal_date *date, uint64_t now_us);
static void view_drop(struct cal_view *view, enum cal_list list, const struct cal_date *date, uint64_t now_us);
static int view_add(struct cal_view *view, const struct cal_item *item, uint64_t now_us, long *kept);
static void view_unsaved(struct cal_view *view, const struct cal_item *item);
static void view_edit_details(struct cal_view *view, const struct cal_date *date, const char *text);
static int view_parse_date(const char *text, struct cal_date *date);
static int view_field_date(const struct cal_view *view, struct cal_date *date);
static enum cal_list view_first_list(const struct cal_view *view);
static const struct cal_cell *view_text_target(const struct cal_view *view, double x, double y);
static int view_under_card(const struct cal_view *view, double x, double y);
static const struct cal_cell *view_target(const struct cal_view *view, double x, double y);
static void view_target_mark(const struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect);
static void view_reveal(struct cal_view *view, const struct cal_date *date);
static void view_notice(struct cal_view *view, const char *message, uint64_t now_us);
static int view_month_top(const struct cal_view *view, int index, int cell_height);
static int view_month_rows(const struct cal_view *view, int index, struct cal_date *first);
static int view_cell_height(const struct kl_rect *grid);
static int view_in_clip(const struct kl_canvas *canvas, const struct kl_rect *rect);
static int view_pill_at(struct cal_view *view, struct kl_ui *ui, const struct kl_rect *cell, const struct cal_date *date, struct view_entry *found);
static void view_centred(const struct kl_style *style, int cx, int baseline, const char *text, unsigned pixels, int bold, kl_color color);
static void view_centred_fit(const struct kl_style *style, int cx, int baseline, const char *text, unsigned pixels, int bold, int max_width, kl_color color);
static float view_ease(float t);

/*
 * Makes the view's state for a day as today: the day chosen and shown is
 * today, the months go six before and after it, the icons are drawn.
 */
int
cal_view_init(
	struct cal_view *view,
	const struct cal_date *today,
	uint64_t now_us)
{
	struct r3_target target;
	struct r3_matrix turn;
	struct r3_matrix tilt;
	struct r3_matrix place;
	int error;
	int i;

	/* The days. */
	memset(view, 0, sizeof(view[0]));
	view->today = *today;
	view->selected = *today;
	view->shown = *today;
	view->first_month = *today;
	view->first_month.day = 1;
	cal_add_months(&view->first_month, -(CAL_MONTHS / 2));
	view->scroll_to = CAL_MONTHS / 2 + 1;
	view->scroll_glide = 0;
	view->dragging = -1;
	view->started_us = now_us;
	view->edit_index = -1;
	kl_text_area_set(&view->memo, cal_store_memo());

	/* Initializes the resizable pane state for the panel and sidebar. */
	error = pn_init(&view->panes, view_pane_specs, 2U, CAL_MAIN_LEAST, CAL_ID_PANE);
	if (error != 0)
		return error;

	/* The months' scroll, down only. */
	error = kl_scroll_init(&view->scroll, KL_SCROLL_Y);
	if (error != 0)
		return error;

	/* The mesh the 3D things are made in. */
	view->mesh = malloc(sizeof(view->mesh[0]));
	if (view->mesh == NULL) {
		kl_scroll_release(&view->scroll);
		return ENOMEM;
	}

	/* The icons of the kinds, drawn once in 3D, twice as large and averaged down. */
	error = r3_target_init(&target, CAL_ICON * CAL_SUPERSAMPLE, CAL_ICON * CAL_SUPERSAMPLE);
	if (error != 0) {
		cal_view_release(view);
		return error;
	}

	/* Each kind's icon. */
	for (i = 0; i < SC_ICONS; i++) {
		/* The icon's picture. */
		error = kl_image_create(&view->icons[i], CAL_ICON, CAL_ICON);
		if (error != 0)
			break;

		/* Turned a little to show its sides, and lit from the upper left. */
		r3_target_clear(&target);
		target.focal = (float)target.width * 1.9f;
		r3_rotate_y(&turn, -0.5f);
		r3_rotate_x(&tilt, 0.32f);
		r3_translate(&place, 0.0f, 0.0f, 4.2f);
		r3_combine(&tilt, &turn, &turn);
		r3_combine(&place, &turn, &turn);
		sc_mesh_clear(view->mesh);
		sc_icon(view->mesh, (enum sc_icon)i);
		sc_draw(&target, view->mesh, &turn, NULL);
		r3_resolve(&target, CAL_SUPERSAMPLE, &view->icons[i]);
	}

	/* The target goes; a picture not made fails the view. */
	r3_target_release(&target);
	if (error != 0) {
		cal_view_release(view);
		return error;
	}

	/* Succeeded: the first frame draws the rest. */
	cal_log("READY today=%04d-%02d-%02d", today->year, today->month, today->day);
	return 0;
}

/*
 * Frees what the view's state holds.
 */
void
cal_view_release(
	struct cal_view *view)
{
	int i;

	/* The pictures. */
	for (i = 0; i < SC_ICONS; i++)
		kl_image_release(&view->icons[i]);
	for (i = 0; i < SC_TEXTURES; i++)
		kl_image_release(&view->pages[i]);
	kl_image_release(&view->picture);
	kl_image_release(&view->under);
	kl_image_release(&view->ground);

	/* The 3D target, the mesh and the scroll. */
	r3_target_release(&view->target);
	free(view->mesh);
	view->mesh = NULL;
	kl_scroll_release(&view->scroll);

	/* The event the editor opened. */
	ce_group_free(view->edit_group);
	view->edit_group = NULL;
}

/*
 * Carries out an action of the menu, a key or a button.
 */
void
cal_view_action(
	struct cal_view *view,
	unsigned action,
	uint64_t now_us)
{
	struct cal_date date;

	/* Each action. */
	switch (action) {
	case CAL_ACTION_TODAY:
		/* Today chosen, its month brought into view. */
		view_select(view, &view->today, now_us);
		view_reveal(view, &view->today);
		break;
	case CAL_ACTION_PREVIOUS:
	case CAL_ACTION_NEXT:
		/* The day chosen a month back or on, its month brought into view. */
		date = view->selected;
		if (action == CAL_ACTION_PREVIOUS)
			cal_add_months(&date, -1);
		else
			cal_add_months(&date, 1);
		view_select(view, &date, now_us);
		view->scroll_to = cal_month_index(&view->first_month, &date) + 1;
		view->scroll_glide = 1;
		break;
	case CAL_ACTION_MOTION:
		/* The motion reduced or brought back (a page turning ends at once). */
		if (view->reduce_motion)
			view->reduce_motion = 0;
		else
			view->reduce_motion = 1;
		if (view->flipping) {
			view->flipping = 0;
			view->shown = view->flip_to;
		}

		/* A cell sinking comes back at once. */
		view->sinking = 0;
		cal_log("MOTION reduced=%d", view->reduce_motion);
		break;
	case CAL_ACTION_QUIT:
		view->quit = 1;
		break;
	default:
		break;
	}
}

/*
 * Takes a key no widget took: the arrows move the day chosen by a day or a
 * week, Page Up and Page Down by a month, T goes to today.
 */
void
cal_view_key(
	struct cal_view *view,
	uint32_t key,
	unsigned modifiers,
	uint64_t now_us)
{
	struct cal_date date;
	int days;
	int index;

	/* The keys with a modifier are the menu's. */
	if ((modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return;

	/* Each key. */
	days = 0;
	switch (key) {
	case KL_KEY_LEFT:
		days = -1;
		break;
	case KL_KEY_RIGHT:
		days = 1;
		break;
	case KL_KEY_UP:
		days = -7;
		break;
	case KL_KEY_DOWN:
		days = 7;
		break;
	case KL_KEY_PAGEUP:
		cal_view_action(view, CAL_ACTION_PREVIOUS, now_us);
		return;
	case KL_KEY_PAGEDOWN:
		cal_view_action(view, CAL_ACTION_NEXT, now_us);
		return;
	case 20U:
		/* T. */
		cal_view_action(view, CAL_ACTION_TODAY, now_us);
		return;
	default:
		return;
	}

	/* The day moved, within the months shown. */
	date = view->selected;
	cal_add_days(&date, days);
	index = cal_month_index(&view->first_month, &date);
	if (index < 0 || index >= CAL_MONTHS)
		return;

	/* Chosen; a new month comes into view. */
	if (date.month != view->selected.month) {
		view->scroll_to = index + 1;
		view->scroll_glide = 1;
	}

	/* The day chosen. */
	view_select(view, &date, now_us);
}

/*
 * Draws a frame of the view in a window of a size, between the caller's
 * kl_ui_begin and kl_ui_end, and takes what the input did to its widgets.
 */
void
cal_view_draw(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	struct view_layout layout;
	struct cal_date selected;
	struct kl_rect between;
	const struct pn_look *look;
	int normal[2];
	unsigned shown;
	unsigned hidden;
	long edit_index;
	int editing;
	int mode;
	int same;

	/* What a click in the frame may change of what was drawn before it (the panel is drawn before the months). */
	view->drag_source_count = 0U;
	selected = view->selected;
	hidden = view->hidden;
	edit_index = view->edit_index;
	editing = view->editing;
	mode = view->mode;

	/* A page that has turned shows its new day. */
	if (view->flipping && now_us - view->flip_us >= CAL_FLIP_US) {
		view->flipping = 0;
		view->shown = view->flip_to;
	}

	/* A cell that has sunk comes back. */
	if (view->sinking && now_us - view->sink_us >= CAL_SINK_US)
		view->sinking = 0;

	/* Computes current pane widths for this window size and look before laying out cards. */
	look = view_look(view);
	normal[CAL_PANE_PANEL] = CAL_PANEL;
	normal[CAL_PANE_CALENDARS] = CAL_SIDEBAR;
	shown = 0U;
	if (width >= CAL_NO_PANEL)
		shown |= 1U << CAL_PANE_PANEL;
	if (width >= CAL_NO_SIDEBAR)
		shown |= 1U << CAL_PANE_CALENDARS;
	pn_layout(&view->panes, width, look->gap, normal, shown);

	/* The ground and the cards, from their picture. */
	view_layout(view, width, height, &layout);
	view_ground(view, style, &layout, width, height);

	/* What is on the sidebar's card and its gap handle, when there is room for it. */
	if (layout.sidebar.width > 0) {
		view_sidebar(view, ui, style, &layout.sidebar, now_us);
		between.x = layout.sidebar.x + layout.sidebar.width;
		between.y = layout.sidebar.y;
		between.width = layout.main.x - between.x;
		between.height = layout.sidebar.height;
		pn_handle(&view->panes, ui, style, CAL_PANE_CALENDARS, &between);
	}

	/*
	 * The panel, when there is room for it, before the months: a drop it
	 * takes (on the cells of the frame shown) is in the months drawn next.
	 * What the last frame kept under the desk calendar stays kept only
	 * while the desk calendar is in the frame (view_desk), and the card of
	 * the day chosen is known only while it is drawn.
	 */
	view->desk_seen = 0;
	memset(&view->day_card, 0, sizeof(view->day_card));
	if (layout.panel.width > 0)
		view_panel(view, ui, style, &layout.panel, now_us);
	if (!view->desk_seen)
		view->desk_valid = 0;

	/* On the months' card: its bar, the days of the week, the months. */
	view_topbar(view, ui, style, &layout.topbar, now_us);
	if (view->mode == CAL_MODE_MONTH) {
		view_weekdays(style, &layout.weekdays);
		view_grid(view, ui, style, &layout.grid, now_us);
	} else {
		view->cell_count = 0;
		view_list(view, ui, style, &layout.grid, now_us);
	}

	/* Registers the right-hand panel's gap handle after the middle view for Tab order. */
	if (layout.panel.width > 0) {
		between.x = layout.main.x + layout.main.width;
		between.y = layout.panel.y;
		between.width = layout.panel.x - between.x;
		between.height = layout.panel.height;
		pn_handle(&view->panes, ui, style, CAL_PANE_PANEL, &between);
	}

	/* An event being edited with no room for the panel: the editor over the months. */
	if (view->editing && layout.panel.width == 0)
		view_editor_over(view, ui, style, &layout.main, now_us);
	else
		view->edit_card.width = 0;

	/* A kind of event being dragged, over everything. */
	view_ghost(view, ui, style);

	/* Over the bottom of the months: while a text is dragged off the days, what a drop there does; else the notice while it shows. */
	if (view->text_over && view_text_target(view, view->text_x, view->text_y) == NULL)
		kl_chip(style, layout.main.x + layout.main.width / 2, layout.main.y + layout.main.height - 16, "Drop to use the date in the text");
	else if (view->notice[0] != '\0' && now_us < view->notice_until)
		kl_chip(style, layout.main.x + layout.main.width / 2, layout.main.y + layout.main.height - 16, view->notice);

	/* Draws any active pane hover bar, focus ring, or drag line over the cards. */
	pn_over(&view->panes, style);

	/*
	 * A click that opened or closed the editor, or changed what the months
	 * show asks for the whole view again: what was drawn before it (the
	 * panel) shows the old, and the frames of the desk calendar alone that
	 * follow would keep it (ws210-p014).
	 */
	view->redraw_count = 0;
	if (hidden != view->hidden || edit_index != view->edit_index)
		view->again = 1;
	if (editing != view->editing || mode != view->mode)
		view->again = 1;

	/*
	 * A click that chose another day in the months, and nothing else: the
	 * parts it changed are drawn again in the same frame (ws210-p014,
	 * 2026-10-12: the whole view drawn again in the next one made a click
	 * show on the Pi 4 some 800 ms late); with something else, the whole
	 * view again.
	 */
	same = cal_same_day(&selected, &view->selected);
	if (!same) {
		if (view->again || view->mode != CAL_MODE_MONTH) {
			view->again = 1;
		} else {
			view_redraw_day(view, &selected);
		}
	}
}

/*
 * Lists the parts of the view that stand on the compositor's glass (its cards)
 * for a window of a size, into up to capacity panels; returns how many.
 */
size_t
cal_view_panels(
	const struct cal_view *view,
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	struct view_layout layout;
	struct kl_rect cards[3];
	const struct pn_look *look;
	size_t count;

	/* Builds the glass panels from the cards laid out for the current look. */
	view_layout(view, width, height, &layout);
	look = view_look(view);
	cards[0] = layout.sidebar;
	cards[1] = layout.main;
	cards[2] = layout.panel;
	count = pn_glass(cards, 3U, look->radius, panels, capacity);

	/* Reports how many glass panels were listed. */
	return count;
}

/*
 * Reports how long the window may wait for input (ms) before the next
 * frame is due by itself, or -1 for no time.
 */
int
cal_view_wait(
	const struct cal_view *view,
	uint64_t now_us)
{
	uint64_t left;

	/* A page turning, a cell sinking or a drag: every frame. */
	if (view->flipping || view->sinking || view->dragging >= 0)
		return CAL_MOVING_MS;

	/* A notice, until it goes. */
	if (view->notice[0] != '\0' && now_us < view->notice_until) {
		left = view->notice_until - now_us;
		return (int)(left / 1000U) + 1;
	}

	/* Nothing moves. */
	return -1;
}

/*
 * Reports whether something of the view moves by itself (a page turning,
 * a cell sinking, a card dragged), so that it wants frames while it does;
 * a notice that shows until a time does not (ws210-p014).
 */
int
cal_view_animating(
	const struct cal_view *view)
{
	/* A page turning, a cell sinking or a drag. */
	if (view->flipping || view->sinking || view->dragging >= 0)
		return 1;

	/* Nothing moves. */
	return 0;
}

/*
 * Reports whether the next frame may be the desk calendar's alone: only it
 * moves (it turns a page), and the last full frame kept what is under it.
 */
int
cal_view_desk_only(
	const struct cal_view *view)
{
	/* A cell sinking or a drag needs the whole frame. */
	if (view->sinking || view->dragging >= 0)
		return 0;

	/* The last frame kept what is under the desk calendar. */
	if (!view->desk_valid)
		return 0;

	/* Only the desk calendar moves. */
	return 1;
}

/*
 * Finds the cell of a day of the months the last frame drew at a point:
 * 1 with its part in the window, 0 when there is none there (a grey day
 * of another month and the columns of the week and the day are none, as
 * the window draws such a cell alone again).
 */
int
cal_view_cell_at(
	const struct cal_view *view,
	double x,
	double y,
	struct kl_rect *rect)
{
	const struct kl_rect *cell;
	size_t index;

	/* Only the months have cells that are drawn alone. */
	if (view->mode != CAL_MODE_MONTH)
		return 0;

	/* Each cell of the last frame. */
	for (index = 0; index < view->cell_count; index++) {
		/* A grey day of another month. */
		if (!view->cells[index].inside)
			continue;

		/* A cell away from the point. */
		cell = &view->cells[index].rect;
		if (x < (double)cell->x || x >= (double)(cell->x + cell->width))
			continue;
		if (y < (double)cell->y || y >= (double)(cell->y + cell->height))
			continue;

		/* Found. */
		*rect = *cell;
		return 1;
	}

	/* No cell there. */
	return 0;
}

/*
 * Draws a frame of the desk calendar alone over what the last full frame
 * kept under it (the rest of the canvas is as that frame left it); no
 * widget is drawn, so the caller does not begin or end a frame of input.
 */
void
cal_view_draw_desk(
	struct cal_view *view,
	const struct kl_style *style,
	uint64_t now_us)
{
	size_t row;
	size_t width;
	uint32_t *line;

	/* A page that has turned shows its new day. */
	if (view->flipping && now_us - view->flip_us >= CAL_FLIP_US) {
		view->flipping = 0;
		view->shown = view->flip_to;
	}

	/* What was under it, back on the canvas. */
	width = (size_t)view->desk_area.width;
	for (row = 0; row < (size_t)view->desk_area.height; row++) {
		line = style->canvas->pixels + ((size_t)view->desk_area.y + row) * style->canvas->stride + (size_t)view->desk_area.x;
		memcpy(line, view->under.pixels + row * view->under.stride, width * sizeof(line[0]));
	}

	/* The desk calendar over it (which keeps it again). */
	view_desk(view, style, &view->desk_area, now_us);
}

/* Reports the card gap and corner radius for the view's opaque or glass look. */
static const struct pn_look *
view_look(
	const struct cal_view *view)
{
	/* Selects the glass look when the window stands on compositor glass. */
	if (view->glass)
		return &view_looks[1];

	/* Selects the opaque card look otherwise. */
	return &view_looks[0];
}

/*
 * Lays out the cards in a window of a size: the sidebar, the months and
 * the panel side by side (the panel, then the sidebar, left out of a
 * narrow window), and the bar, the days' row and the months in the
 * middle one.
 */
static void
view_layout(
	const struct cal_view *view,
	int width,
	int height,
	struct view_layout *layout)
{
	const struct pn_look *look;
	int sidebar_width;
	int panel_width;
	int margin;
	int gap;
	int left;
	int right;

	/* No margin (the cards reach the window's edges), and the gap from the current look. */
	memset(layout, 0, sizeof(layout[0]));
	look = view_look(view);
	margin = 0;
	gap = look->gap;

	/* The sidebar, when the window is wide enough and the pane is visible. */
	left = margin;
	sidebar_width = pn_width(&view->panes, CAL_PANE_CALENDARS);
	if (width >= CAL_NO_SIDEBAR && sidebar_width > 0) {
		layout->sidebar.x = margin;
		layout->sidebar.y = margin;
		layout->sidebar.width = sidebar_width;
		layout->sidebar.height = height - 2 * margin;
		left = margin + sidebar_width + gap;
	}

	/* The panel, when the window is wider still and the pane is visible. */
	right = width - margin;
	panel_width = pn_width(&view->panes, CAL_PANE_PANEL);
	if (width >= CAL_NO_PANEL && panel_width > 0) {
		layout->panel.x = width - margin - panel_width;
		layout->panel.y = margin;
		layout->panel.width = panel_width;
		layout->panel.height = height - 2 * margin;
		right = layout->panel.x - gap;
	}

	/* The months' card between them, with its bar, its days' row and the months. */
	layout->main.x = left;
	layout->main.y = margin;
	layout->main.width = right - left;
	layout->main.height = height - 2 * margin;
	layout->topbar = layout->main;
	layout->topbar.height = CAL_TOPBAR;
	layout->weekdays = layout->main;
	layout->weekdays.y = layout->main.y + CAL_TOPBAR;
	layout->weekdays.height = CAL_WEEKDAYS;
	layout->grid = layout->main;
	layout->grid.y = layout->weekdays.y + CAL_WEEKDAYS;
	layout->grid.height = layout->main.height - CAL_TOPBAR - CAL_WEEKDAYS - 4;
}

/*
 * Draws a card's ground: on glass a light veil (the compositor's glass is under
 * it, as under Files' panels), else nearly white with a soft shadow and an
 * edge.
 */
static void
view_card(
	const struct cal_view *view,
	const struct kl_style *style,
	const struct kl_rect *rect,
	kl_color veil)
{
	const struct pn_look *look;

	/* Uses the corner radius from the current look table. */
	look = view_look(view);

	/* On glass, the veil alone. */
	if (view->glass) {
		kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, look->radius, veil);
		return;
	}

	/* Opaque: the shadow, the card and its edge. */
	kl_canvas_shadow(style->canvas, (float)rect->x, (float)rect->y + 2.0f, (float)rect->width, (float)rect->height, look->radius, 10.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, look->radius, CAL_COLOR_CARD);
	kl_canvas_round_border(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, look->radius, 1.0f, style->theme->panel_edge);
}

/*
 * Draws the ground and the cards of a frame within the canvas's clip from
 * a picture of them made once for the window's size, the glass, the cards
 * and the colours (ws210-p014, 2026-10-12: drawn anew for each frame, they
 * were 75 ms of a whole frame's 200 on the Pi 4).  Without the picture,
 * they are drawn on the canvas.
 */
static void
view_ground(
	struct cal_view *view,
	const struct kl_style *style,
	const struct view_layout *layout,
	int width,
	int height)
{
	struct kl_style picture_style;
	struct kl_canvas canvas;
	struct kl_rect cards[3];
	struct kl_rect clip;
	kl_color colors[CAL_GROUND_COLORS];
	const uint32_t *from;
	uint32_t *to;
	size_t row;
	int pixel_width;
	int pixel_height;
	unsigned scale;
	int differ;
	int same;
	int error;

	pixel_width = style->canvas->width;
	pixel_height = style->canvas->height;
	scale = style->canvas->scale;

	/* The colours and the cards of the picture now. */
	colors[0] = CAL_COLOR_GROUND_TOP;
	colors[1] = CAL_COLOR_GROUND_BOTTOM;
	colors[2] = style->theme->glass_sidebar;
	colors[3] = style->theme->glass_content;
	colors[4] = style->theme->shadow;
	colors[5] = CAL_COLOR_CARD;
	colors[6] = style->theme->panel_edge;
	cards[0] = layout->sidebar;
	cards[1] = layout->panel;
	cards[2] = layout->main;

	/* The picture kept, when it was made for the same. */
	same = 0;
	if (view->ground_valid &&
	    view->ground.width == pixel_width &&
	    view->ground.height == pixel_height &&
	    view->ground_scale == scale &&
	    view->ground_glass == view->glass)
		same = 1;
	if (same) {
		differ = memcmp(view->ground_colors, colors, sizeof(colors));
		if (differ != 0)
			same = 0;
	}
	if (same) {
		differ = memcmp(view->ground_cards, cards, sizeof(cards));
		if (differ != 0)
			same = 0;
	}

	/* Made again otherwise: its pixels at the size, a canvas on them, the ground and the cards drawn on it. */
	if (!same) {
		view->ground_valid = 0;
		if (view->ground.width != pixel_width || view->ground.height != pixel_height) {
			kl_image_release(&view->ground);
			error = kl_image_create(&view->ground, pixel_width, pixel_height);
			if (error != 0) {
				view_ground_draw(view, style, layout, width, height);
				return;
			}
		}

		/* The canvas on the picture. */
		error = kl_canvas_init(&canvas, view->ground.pixels, view->ground.stride, pixel_width, pixel_height);
		if (error != 0) {
			view_ground_draw(view, style, layout, width, height);
			return;
		}
		kl_canvas_set_scale(&canvas, scale);

		/* Drawn, and kept for these. */
		picture_style = *style;
		picture_style.canvas = &canvas;
		view_ground_draw(view, &picture_style, layout, width, height);
		kl_canvas_release(&canvas);
		view->ground_valid = 1;
		view->ground_scale = scale;
		view->ground_glass = view->glass;
		memcpy(view->ground_colors, colors, sizeof(colors));
		memcpy(view->ground_cards, cards, sizeof(cards));
	}

	/* The part of the picture within the clip and the window. */
	clip = style->canvas->clip;
	if (clip.x + clip.width > pixel_width)
		clip.width = pixel_width - clip.x;
	if (clip.y + clip.height > pixel_height)
		clip.height = pixel_height - clip.y;
	if (clip.width <= 0 || clip.height <= 0)
		return;

	/* Copied onto the canvas, row by row. */
	for (row = 0; row < (size_t)clip.height; row++) {
		from = view->ground.pixels + ((size_t)clip.y + row) * view->ground.stride + (size_t)clip.x;
		to = style->canvas->pixels + ((size_t)clip.y + row) * style->canvas->stride + (size_t)clip.x;
		memcpy(to, from, (size_t)clip.width * sizeof(to[0]));
	}
}

/*
 * Draws the ground (clear on glass, else a quiet blue) and the cards of
 * the sidebar, the panel and the months, where there is room for them.
 */
static void
view_ground_draw(
	const struct cal_view *view,
	const struct kl_style *style,
	const struct view_layout *layout,
	int width,
	int height)
{
	struct kl_rect whole;

	/* The ground. */
	whole.x = 0;
	whole.y = 0;
	whole.width = width;
	whole.height = height;
	if (view->glass) {
		kl_canvas_clear(style->canvas);
	} else {
		kl_canvas_gradient(style->canvas, &whole, CAL_COLOR_GROUND_TOP, CAL_COLOR_GROUND_BOTTOM);
	}

	/* The sidebar's card, then the panel's, then the months'. */
	if (layout->sidebar.width > 0)
		view_card(view, style, &layout->sidebar, style->theme->glass_sidebar);
	if (layout->panel.width > 0)
		view_card(view, style, &layout->panel, style->theme->glass_content);
	view_card(view, style, &layout->main, style->theme->glass_content);
}

/*
 * Draws the sidebar: the application's mark and name, the places, the
 * calendars to show or hide, and the card of encouragement at the bottom.
 */
static void
view_sidebar(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect row;
	struct kl_rect tip;
	const char *line;
	kl_color color;
	unsigned hit;
	size_t length;
	int clicked;
	int current;
	int shown;
	int x;
	int y;
	int i;

	/* The mark: a small page with a red band, and the name. */
	x = area->x + 16;
	y = area->y + 16;
	kl_canvas_round(style->canvas, (float)x, (float)y, 32.0f, 32.0f, 8.0f, style->theme->accent);
	kl_canvas_round(style->canvas, (float)x + 6.0f, (float)y + 7.0f, 20.0f, 19.0f, 4.0f, CAL_COLOR_WHITE);
	kl_canvas_round(style->canvas, (float)x + 6.0f, (float)y + 7.0f, 20.0f, 6.0f, 3.0f, KL_RGB(0xe5484d));
	(void)kl_text_draw(style->text, style->canvas, x + 42, y + 22, "Calendar", strlen("Calendar"), 17U, 1, style->theme->text);

	/* The places. */
	y = area->y + 64;
	for (i = 0; i < 2; i++) {
		/* One place; Month View is the one shown. */
		row.x = area->x + 8;
		row.y = y;
		row.width = area->width - 16;
		row.height = 34;
		current = 0;
		if (i == 0)
			current = 1;
		clicked = kl_sidebar_item(ui, style, CAL_ID_PLACE, (uint32_t)i, &row, view_place_icons[i], view_places[i], current);
		y += 36;

		/* Not clicked: nothing to do. */
		if (!clicked)
			continue;

		/* Today goes to today. */
		if (i == 1)
			cal_view_action(view, CAL_ACTION_TODAY, now_us);
	}

	/* The calendars: a box of its color each, filled while shown; a click shows or hides it. */
	row.x = area->x + 16;
	row.y = y + 10;
	row.width = area->width - 32;
	row.height = 1;
	kl_canvas_fill(style->canvas, &row, style->theme->row_separator);
	y = kl_sidebar_section(style, area->x + 8, y + 14, area->width - 16, "My Calendars");
	for (i = 0; i < CAL_LISTS; i++) {
		/* The row and its input. */
		row.x = area->x + 8;
		row.y = y;
		row.width = area->width - 16;
		row.height = 32;
		hit = kl_ui_hit(ui, CAL_ID_LIST, (uint32_t)i, &row);
		shown = 1;
		if ((view->hidden & (1U << i)) != 0U)
			shown = 0;

		/* A click shows or hides it. */
		if ((hit & KL_HIT_CLICKED) != 0U) {
			view->hidden ^= 1U << i;
			shown = 0;
			if ((view->hidden & (1U << i)) == 0U)
				shown = 1;
			cal_log("LIST %s shown=%d", cal_list_name((enum cal_list)i), shown);
		}

		/* The ground under the pointer. */
		if ((hit & KL_HIT_HOT) != 0U)
			kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 9.0f, style->theme->hover);

		/* The box: filled with a check while shown, an outline while hidden. */
		color = cal_list_color((enum cal_list)i);
		if (shown) {
			kl_canvas_round(style->canvas, (float)row.x + 10.0f, (float)row.y + 8.0f, 16.0f, 16.0f, 4.0f, color);
			kl_canvas_line(style->canvas, (float)row.x + 13.5f, (float)row.y + 16.0f, (float)row.x + 17.0f, (float)row.y + 19.5f, 2.0f, CAL_COLOR_WHITE);
			kl_canvas_line(style->canvas, (float)row.x + 17.0f, (float)row.y + 19.5f, (float)row.x + 22.5f, (float)row.y + 12.5f, 2.0f, CAL_COLOR_WHITE);
		} else {
			kl_canvas_round_border(style->canvas, (float)row.x + 10.0f, (float)row.y + 8.0f, 16.0f, 16.0f, 4.0f, 1.5f, color);
		}

		/* Its name. */
		(void)kl_text_draw(style->text, style->canvas, row.x + 38, row.y + 21, cal_list_name((enum cal_list)i), strlen(cal_list_name((enum cal_list)i)), 14U, 0, style->theme->text);
		y += 34;
	}

	/* Add Calendar: not in the mock. */
	row.x = area->x + 8;
	row.y = y;
	row.width = area->width - 16;
	row.height = 32;
	hit = kl_ui_hit(ui, CAL_ID_ADD_LIST, 0U, &row);
	if ((hit & KL_HIT_CLICKED) != 0U)
		view_notice(view, "Adding a calendar is not in this version yet.", now_us);

	/* The row: the ground under the pointer, a plus and the words. */
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 9.0f, style->theme->hover);
	kl_icon_draw(style->canvas, KL_ICON_PLUS, (float)row.x + 9.0f, (float)row.y + 7.0f, 18.0f, style->theme->text_secondary);
	(void)kl_text_draw(style->text, style->canvas, row.x + 38, row.y + 21, "Add Calendar", strlen("Add Calendar"), 14U, 0, style->theme->text_secondary);

	/* The card of encouragement at the bottom, when there is room. */
	tip.x = area->x + 12;
	tip.width = area->width - 24;
	tip.height = 122;
	tip.y = area->y + area->height - 12 - tip.height;
	if (tip.y < y + 44)
		return;
	kl_canvas_round(style->canvas, (float)tip.x, (float)tip.y, (float)tip.width, (float)tip.height, 14.0f, KL_RGBA(style->theme->accent, 22));
	kl_canvas_image(style->canvas, &view->icons[SC_ICON_STUDY], (float)tip.x + 8.0f, (float)tip.y + 6.0f, 40.0f, 40.0f, 0.0f, 1.0f);
	(void)kl_text_draw_fit(style->text, style->canvas, tip.x + 12, tip.y + 66, "A more organized you", 13U, 1, tip.width - 24, style->theme->text);
	line = "Plan today for a brighter tomorrow.";
	length = kl_text_break(style->text, line, 12U, 0, tip.width - 24);
	(void)kl_text_draw(style->text, style->canvas, tip.x + 12, tip.y + 88, line, length, 12U, 0, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, tip.x + 12, tip.y + 106, line + length, 12U, 0, tip.width - 24, style->theme->text_secondary);
}

/*
 * Draws the bar over the months: back and forward a month and Today at
 * the left, Month / Week / Day in the middle, the search and the menu at
 * the right.
 */
static void
view_topbar(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect button;
	struct kl_rect segment;
	enum kl_icon chevron;
	kl_color ink;
	unsigned hits[3];
	unsigned hit;
	int pressed;
	int middle;
	int chosen;
	int i;

	/* Back and forward: a chevron in a soft circle each. */
	middle = area->y + area->height / 2;
	for (i = 0; i < 2; i++) {
		/* The button and its input. */
		button.x = area->x + 16 + i * 38;
		button.y = middle - 16;
		button.width = 32;
		button.height = 32;
		hit = kl_ui_hit(ui, CAL_ID_PREVIOUS + (uint32_t)i, 0U, &button);
		if ((hit & KL_HIT_CLICKED) != 0U)
			cal_view_action(view, CAL_ACTION_PREVIOUS + (unsigned)i, now_us);

		/* Drawn, darker under the pointer. */
		if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
			kl_canvas_circle(style->canvas, (float)button.x + 16.0f, (float)button.y + 16.0f, 16.0f, style->theme->hover);

		/* Its chevron, back or forward. */
		chevron = KL_ICON_FORWARD;
		if (i == 0)
			chevron = KL_ICON_BACK;
		kl_icon_draw(style->canvas, chevron, (float)button.x + 7.0f, (float)button.y + 7.0f, 18.0f, style->theme->icon);
	}

	/* Today. */
	button.x = area->x + 16 + 80;
	button.y = middle - 16;
	button.width = 72;
	button.height = 32;
	pressed = kl_button(ui, style, CAL_ID_TODAY, &button, "Today", 0U);
	if (pressed)
		cal_view_action(view, CAL_ACTION_TODAY, now_us);

	/* Month / Week / Day in the middle. */
	segment.width = 3 * 62 + 6;
	segment.height = 32;
	segment.x = area->x + (area->width - segment.width) / 2;
	segment.y = middle - 16;
	kl_canvas_round(style->canvas, (float)segment.x, (float)segment.y, (float)segment.width, (float)segment.height, 10.0f, KL_RGBA(0x8a96aa, 30));
	for (i = 0; i < 3; i++) {
		/* One segment's input first, so that a click shows its view in this frame. */
		button.x = segment.x + 3 + i * 62;
		button.y = segment.y + 3;
		button.width = 62;
		button.height = 26;
		hits[i] = kl_ui_hit(ui, CAL_ID_SEGMENT, (uint32_t)i, &button);
		if ((hits[i] & KL_HIT_CLICKED) != 0U) {
			view->mode = i;
			cal_log("MODE %s", view_segments[i]);
		}
	}

	/* Then each drawn. */
	for (i = 0; i < 3; i++) {
		/* One segment. */
		button.x = segment.x + 3 + i * 62;
		button.y = segment.y + 3;
		button.width = 62;
		button.height = 26;
		hit = hits[i];

		/* The one chosen in the accent and bold, the others plain. */
		ink = style->theme->text;
		chosen = 0;
		if (i == view->mode) {
			kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->accent);
			ink = style->theme->accent_ink;
			chosen = 1;
		} else if ((hit & KL_HIT_HOT) != 0U) {
			kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->hover);
		}

		/* Its name. */
		view_centred(style, button.x + button.width / 2, button.y + 18, view_segments[i], 13U, chosen, ink);
	}

	/* The menu at the right, and the search before it. */
	button.x = area->x + area->width - 16 - 32;
	button.y = middle - 16;
	button.width = 32;
	button.height = 32;
	hit = kl_ui_hit(ui, CAL_ID_MORE, 0U, &button);
	if ((hit & KL_HIT_CLICKED) != 0U)
		view_notice(view, "The menu is not in this version yet.", now_us);

	/* The menu's three dots, on a soft circle under the pointer. */
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_circle(style->canvas, (float)button.x + 16.0f, (float)button.y + 16.0f, 16.0f, style->theme->hover);
	for (i = 0; i < 3; i++)
		kl_canvas_circle(style->canvas, (float)button.x + 9.0f + 7.0f * (float)i, (float)button.y + 16.0f, 1.8f, style->theme->icon);
}

/*
 * Draws the days of the week over the months' columns, Sunday in red and
 * Saturday in blue.
 */
static void
view_weekdays(
	const struct kl_style *style,
	const struct kl_rect *area)
{
	static const char *const names[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
	kl_color ink;
	int column;
	int i;

	/* Each day's name in the middle of its column. */
	column = (area->width - 2 * CAL_GRID_PAD) / 7;
	for (i = 0; i < 7; i++) {
		/* Its color. */
		ink = style->theme->text_secondary;
		if (i == 0)
			ink = CAL_COLOR_SUNDAY_TEXT;
		else if (i == 6)
			ink = CAL_COLOR_SATURDAY_TEXT;
		view_centred(style, area->x + CAL_GRID_PAD + column * i + column / 2, area->y + 20, names[i], 12U, 1, ink);
	}
}

/*
 * Draws the months one under another in their band, scrolled: each its
 * heading and its weeks of cells.
 */
static void
view_grid(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct cal_date first;
	struct cal_date date;
	struct kl_rect cell;
	struct kl_rect line;
	char heading[64];
	int cell_height;
	int column;
	int content;
	int top;
	int rows;
	int lead;
	int length;
	int inside;
	int month;
	int row;
	int i;

	/* The cells' size, and the months' height. */
	cell_height = view_cell_height(area);
	column = (area->width - 2 * CAL_GRID_PAD) / 7;
	content = view_month_top(view, CAL_MONTHS, cell_height) + CAL_GRID_PAD;
	kl_scroll_set_size(&view->scroll, (double)area->width, (double)content, (double)area->width, (double)area->height);

	/* A month to go to (counted from 1): its heading at the top. */
	if (view->scroll_to > 0) {
		top = view_month_top(view, view->scroll_to - 1, cell_height);
		kl_scroll_move_to(&view->scroll, 0.0, (double)top, view->scroll_glide && !view->reduce_motion, now_us);
		view->scroll_to = 0;
	}

	/* The viewport takes the wheel and a finger's drag; its cells are found again. */
	kl_ui_scroll_region(ui, CAL_ID_GRID, area, &view->scroll);
	kl_canvas_clip_push(style->canvas, area);
	view->cell_count = 0;

	/* Each month whose block shows. */
	for (month = 0; month < CAL_MONTHS; month++) {
		/* Where it is, and whether it shows. */
		top = area->y + view_month_top(view, month, cell_height) - (int)view->scroll.y;
		rows = view_month_rows(view, month, &first);
		if (top > area->y + area->height || top + CAL_HEADING + rows * cell_height < area->y)
			continue;

		/* Its heading: the month bold, the year lighter. */
		(void)snprintf(heading, sizeof(heading), "%s", cal_month_name(first.month));
		(void)kl_text_draw(style->text, style->canvas, area->x + CAL_GRID_PAD + 4, top + 36, heading, strlen(heading), 22U, 1, style->theme->text);
		(void)snprintf(heading, sizeof(heading), "%d", first.year);
		(void)kl_text_draw(style->text, style->canvas, area->x + CAL_GRID_PAD + 12 + kl_text_width(style->text, cal_month_name(first.month), strlen(cal_month_name(first.month)), 22U, 1), top + 36, heading, strlen(heading), 22U, 0, style->theme->text_faint);

		/* Its weeks: the first starts on the Sunday before the 1st. */
		lead = cal_weekday(&first);
		length = cal_days_in_month(first.year, first.month);
		for (row = 0; row < rows; row++) {
			for (i = 0; i < 7; i++) {
				/* The cell and its day (a day of the month before or after is grey). */
				cell.x = area->x + CAL_GRID_PAD + column * i;
				cell.y = top + CAL_HEADING + row * cell_height;
				cell.width = column;
				cell.height = cell_height;
				date = first;
				cal_add_days(&date, row * 7 + i - lead);
				inside = 0;
				if (row * 7 + i - lead >= 0 && row * 7 + i - lead < length)
					inside = 1;

				/* A cell out of the band is not drawn. */
				if (cell.y > area->y + area->height || cell.y + cell.height < area->y)
					continue;

				/* The cell. */
				view_cell(view, ui, style, &cell, area, &date, inside, now_us);
			}
		}

		/* The lines between the weeks and the edge of the month. */
		for (row = 0; row <= rows; row++) {
			line.x = area->x + CAL_GRID_PAD;
			line.y = top + CAL_HEADING + row * cell_height;
			line.width = column * 7;
			line.height = 1;
			kl_canvas_fill(style->canvas, &line, style->theme->row_separator);
		}
	}

	/* The clip goes, and the bar shows while the months move. */
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->scroll, style->canvas, area, style->theme, now_us);
}

/*
 * Draws one cell: its ground (Sunday's and Saturday's, today's, sinking
 * after a drop), its number, its events as pills, the ring of the day
 * chosen or of a drop's target; a day of the month takes clicks (a
 * double click or tap on a pill opens its item in the editor), and a grey
 * day of another month takes a drop alone.
 */
static void
view_cell(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *cell,
	const struct kl_rect *band,
	const struct cal_date *date,
	int inside,
	uint64_t now_us)
{
	struct view_entry entries[CAL_DAY_EVENTS];
	struct kl_rect ground;
	struct kl_rect seen;
	char number[16];
	char more[32];
	kl_color ink;
	kl_color color;
	kl_color tint;
	struct view_entry clicked;
	int under;
	int sinking;
	int chosen;
	int shown;
	float depth;
	unsigned hit;
	size_t count;
	size_t fits;
	size_t i;
	int weekday;
	int today;
	int y;

	/* The weekend's grounds. */
	weekday = cal_weekday(date);
	ground = *cell;
	if (weekday == 0)
		kl_canvas_fill(style->canvas, &ground, CAL_COLOR_SUNDAY);
	else if (weekday == 6)
		kl_canvas_fill(style->canvas, &ground, CAL_COLOR_SATURDAY);

	/* The part of it within the months' band, which alone takes input. */
	seen = *cell;
	if (seen.y < band->y) {
		seen.height -= band->y - seen.y;
		seen.y = band->y;
	}

	/* Cut at the band's bottom too. */
	if (seen.y + seen.height > band->y + band->height)
		seen.height = band->y + band->height - seen.y;

	/* Where a drop finds it. */
	if (view->cell_count < CAL_CELLS_MAX && seen.height > 0) {
		view->cells[view->cell_count].rect = seen;
		view->cells[view->cell_count].date = *date;
		view->cells[view->cell_count].inside = inside;
		view->cell_count++;
	}

	/* A day of the month before or after: its number, grey, and a drag's target. */
	(void)snprintf(number, sizeof(number), "%d", date->day);
	if (!inside) {
		(void)kl_text_draw(style->text, style->canvas, cell->x + 10, cell->y + 21, number, strlen(number), 13U, 0, style->theme->text_faint);
		view_target_mark(view, ui, style, cell);
		return;
	}

	/* Its input. */
	hit = 0;
	if (seen.height > 0)
		hit = kl_ui_hit(ui, CAL_ID_CELL, (uint32_t)(date->year * 10000 + date->month * 100 + date->day), &seen);
	if ((hit & KL_HIT_CLICKED) != 0U) {
		kl_ui_clear_focus(ui);
		view_select(view, date, now_us);
	}

	/* What of the cell a click or tap was on. */
	under = VIEW_PILL_NONE;
	memset(&clicked, 0, sizeof(clicked));
	if ((hit & KL_HIT_CLICKED) != 0U)
		under = view_pill_at(view, ui, cell, date, &clicked);

	/*
	 * A double click or tap on one of its pills opens that item in the
	 * editor (its first click only chose the day); one click or tap where
	 * there is no item opens a new event of the day -- the second of a
	 * double click there leaves the new event as the first opened it.
	 */
	if ((hit & KL_HIT_DOUBLE) != 0U) {
		if (under == VIEW_PILL_ITEM)
			view_edit(view, clicked.index, &clicked, now_us);
	} else if (under == VIEW_PILL_NONE && (hit & KL_HIT_CLICKED) != 0U) {
		view_blank(view, date, now_us);
	}

	/* Today's cell, logged when it moves (the tests drop on it). */
	today = cal_same_day(date, &view->today);
	if (today && seen.height > 0 && (seen.x != view->today_x || seen.y != view->today_y)) {
		view->today_x = seen.x;
		view->today_y = seen.y;
		cal_log("CELL today x=%d y=%d width=%d height=%d", seen.x, seen.y, seen.width, seen.height);
	}

	/*
	 * A cell outside the part of the frame being drawn shows nothing of
	 * what follows, which is drawn within the cell: its events are not
	 * looked up nor its words set (ws210-p014: a frame of the lit row of
	 * the sidebar spent half its time on the months' cells, the Pi 4).
	 */
	shown = view_in_clip(style->canvas, cell);
	if (!shown)
		return;

	/* Sinking after a drop: pressed in a little, and shaded, for a moment. */
	sinking = 0;
	if (view->sinking)
		sinking = cal_same_day(date, &view->sink_date);
	if (sinking) {
		depth = sinf(CAL_PI * (float)(now_us - view->sink_us) / (float)CAL_SINK_US);
		ground.x += (int)(3.0f * depth);
		ground.y += (int)(3.0f * depth);
		ground.width -= (int)(6.0f * depth);
		ground.height -= (int)(6.0f * depth);
		kl_canvas_round(style->canvas, (float)ground.x, (float)ground.y, (float)ground.width, (float)ground.height, 8.0f, KL_RGBA(style->theme->accent, (unsigned)(60.0f * depth)));
	}

	/* The number's color: red on a Sunday, blue on a Saturday. */
	ink = style->theme->text;
	if (weekday == 0)
		ink = CAL_COLOR_SUNDAY_TEXT;
	else if (weekday == 6)
		ink = CAL_COLOR_SATURDAY_TEXT;

	/* Today: the cell in the accent's tint, its number white in an accent circle. */
	today = cal_same_day(date, &view->today);
	if (today) {
		kl_canvas_round(style->canvas, (float)ground.x + 2.0f, (float)ground.y + 2.0f, (float)ground.width - 4.0f, (float)ground.height - 4.0f, 8.0f, KL_RGBA(style->theme->accent, 30));
		kl_canvas_circle(style->canvas, (float)cell->x + 17.0f, (float)ground.y + 16.0f, 12.0f, style->theme->accent);
		ink = style->theme->accent_ink;
	}

	/* The number. */
	if (today) {
		view_centred(style, cell->x + 17, ground.y + 21, number, 13U, 1, ink);
	} else {
		(void)kl_text_draw(style->text, style->canvas, cell->x + 10, ground.y + 21, number, strlen(number), 13U, 0, ink);
	}

	/* The events as pills, as many as fit; "+N more" for the rest. */
	count = view_day(view, date, entries, CAL_DAY_EVENTS);
	fits = (size_t)((cell->height - 34) / (CAL_PILL + CAL_PILL_GAP));
	if (count > fits && fits > 0U)
		fits--;
	y = ground.y + 30;
	for (i = 0; i < count && i < fits; i++) {
		/* A memo: an outlined pill with its note, apart from the events. */
		if (entries[i].memo != NULL) {
			kl_canvas_round(style->canvas, (float)cell->x + 5.0f, (float)y, (float)cell->width - 10.0f, (float)CAL_PILL, 6.0f, kl_theme_choose(KL_RGBA(0xffffff, 200), KL_RGBA(0x2a2f38, 200)));
			kl_canvas_round_border(style->canvas, (float)cell->x + 5.0f, (float)y, (float)cell->width - 10.0f, (float)CAL_PILL, 6.0f, 1.0f, CAL_COLOR_MEMO_EDGE);
			view_note_icon(style->canvas, (float)cell->x + 8.0f, (float)y + 3.0f, 12.0f);
			(void)kl_text_draw_fit(style->text, style->canvas, cell->x + 24, y + 13, entries[i].title, 11U, 0, cell->width - 33, style->theme->text);
			y += CAL_PILL + CAL_PILL_GAP;
			continue;
		}

		/* Its colors: its calendar's tint and the text's. */
		color = cal_list_color(entries[i].list);
		tint = (color & 0xffffffU) | 0x30000000U;
		ink = style->theme->text;

		/* The pill, a dot of its color, the title. */
		kl_canvas_round(style->canvas, (float)cell->x + 5.0f, (float)y, (float)cell->width - 10.0f, (float)CAL_PILL, 6.0f, tint);
		kl_canvas_circle(style->canvas, (float)cell->x + 12.0f, (float)y + 9.0f, 3.0f, color);
		(void)kl_text_draw_fit(style->text, style->canvas, cell->x + 19, y + 13, entries[i].title, 11U, 0, cell->width - 28, ink);
		y += CAL_PILL + CAL_PILL_GAP;
	}

	/* The rest, counted. */
	if (count > i) {
		(void)snprintf(more, sizeof(more), "+%zu more", count - i);
		(void)kl_text_draw(style->text, style->canvas, cell->x + 10, y + 12, more, strlen(more), 11U, 0, style->theme->text_secondary);
	}

	/* The day chosen: a ring of the accent. */
	chosen = cal_same_day(date, &view->selected);
	if (chosen)
		kl_canvas_round_border(style->canvas, (float)ground.x + 2.0f, (float)ground.y + 2.0f, (float)ground.width - 4.0f, (float)ground.height - 4.0f, 8.0f, 2.0f, style->theme->accent);

	/* The target of a drag: a ring and a tint. */
	view_target_mark(view, ui, style, cell);
}

/* Draws the ring and tint of a drag's target over a part when the point of the drag is in it. */
static void
view_target_mark(
	const struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect)
{
	double px;
	double py;

	/* A text over the window, or a kind or memo dragged that has moved. */
	if (view->text_over) {
		/* A part under the editor's card takes no text. */
		px = view->text_x;
		py = view->text_y;
		if (view_under_card(view, px, py))
			return;
	} else if (view->dragging < 0 || !view->drag_moved) {
		return;
	} else if (view->touch_drag) {
		px = view->drag_x;
		py = view->drag_y;
	} else {
		kl_ui_pointer(ui, &px, &py);
	}

	/* Another part. */
	if (px < rect->x || px >= rect->x + rect->width)
		return;
	if (py < rect->y || py >= rect->y + rect->height)
		return;

	/* The tint and the ring. */
	kl_canvas_round(style->canvas, (float)rect->x + 2.0f, (float)rect->y + 2.0f, (float)rect->width - 4.0f, (float)rect->height - 4.0f, 8.0f, KL_RGBA(style->theme->accent, 24));
	kl_canvas_round_border(style->canvas, (float)rect->x + 2.0f, (float)rect->y + 2.0f, (float)rect->width - 4.0f, (float)rect->height - 4.0f, 8.0f, 2.0f, KL_RGBA(style->theme->accent, 160));
}

/*
 * Tells what of a cell is under the point of the input: an item's pill
 * (its index in the store in *index), "+N more", or neither (the pills
 * are laid out as view_cell draws them, a cell that is not sinking).
 */
static int
view_pill_at(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_rect *cell,
	const struct cal_date *date,
	struct view_entry *found)
{
	struct view_entry entries[CAL_DAY_EVENTS];
	size_t count;
	size_t fits;
	size_t i;
	double px;
	double py;
	int y;

	/* The items, as many pills as fit. */
	count = view_day(view, date, entries, CAL_DAY_EVENTS);
	fits = (size_t)((cell->height - 34) / (CAL_PILL + CAL_PILL_GAP));
	if (count > fits && fits > 0U)
		fits--;

	/* Beside the pills: none of them. */
	kl_ui_pointer(ui, &px, &py);
	if (px < (double)(cell->x + 5) || px >= (double)(cell->x + cell->width - 5))
		return VIEW_PILL_NONE;

	/* The pill under the point. */
	y = cell->y + 30;
	for (i = 0; i < count && i < fits; i++) {
		if (py >= (double)y && py < (double)(y + CAL_PILL)) {
			*found = entries[i];
			return VIEW_PILL_ITEM;
		}

		/* The next pill under it. */
		y += CAL_PILL + CAL_PILL_GAP;
	}

	/* "+N more" under the last pill, for the items that did not fit. */
	if (count > i &&
	    py >= (double)y &&
	    py < (double)(y + CAL_PILL))
		return VIEW_PILL_MORE;

	/* Neither: the cell's ground or its number. */
	return VIEW_PILL_NONE;
}

/* Tells whether a rectangle has a pixel within a canvas's clip (the part of the frame being drawn). */
static int
view_in_clip(
	const struct kl_canvas *canvas,
	const struct kl_rect *rect)
{
	const struct kl_rect *clip;

	/* Left or right of the clip. */
	clip = &canvas->clip;
	if (rect->x + rect->width <= clip->x || rect->x >= clip->x + clip->width)
		return 0;

	/* Above or below it. */
	if (rect->y + rect->height <= clip->y || rect->y >= clip->y + clip->height)
		return 0;

	/* Some of it is within. */
	return 1;
}

/*
 * Draws the panel to add an event: its title and what to do, a card for
 * each kind (dragged onto a date, it adds an event), Custom, and the desk
 * calendar in 3D with its words.
 */
static void
view_panel(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect day;
	struct kl_rect editor;
	int memo_height;
	int bottom;
	int top;

	/* An event being edited: the editor in place of the kinds. */
	if (view->editing) {
		editor.x = area->x + 14;
		editor.y = area->y + 14;
		editor.width = area->width - 28;
		editor.height = 92 + 2 * (CAL_KIND_HEIGHT + 8) + 52 - 14;
		view_editor(view, ui, style, &editor, now_us);
		bottom = editor.y + editor.height;
	}

	/* Otherwise the kinds of event to drag. */
	if (!view->editing)
		bottom = view_kind_cards(view, ui, style, area, now_us);

	/*
	 * The memo below, as tall as it may be while the day chosen keeps the
	 * room it needs under it (a short window makes the memo shorter, down
	 * to a few lines), then the day chosen while there is room.
	 */
	top = bottom + 14;
	memo_height = area->y + area->height - 14 - CAL_DAY_MIN - 12 - (top + CAL_MEMO_HEADER + 4);
	if (memo_height > CAL_MEMO_HEIGHT)
		memo_height = CAL_MEMO_HEIGHT;
	else if (memo_height < CAL_MEMO_LEAST)
		memo_height = CAL_MEMO_LEAST;
	top = view_memo(view, ui, style, area, top, memo_height, now_us);
	day.x = area->x + 14;
	day.y = top + 12;
	day.width = area->width - 28;
	day.height = area->y + area->height - 14 - day.y;
	if (day.height >= CAL_DAY_DESK_HEIGHT + 8) {
		view->day_card = day;
		view_chosen_day(view, ui, style, &day, now_us);
	}
}

/* Draws the title, the kinds of event to drag onto a date and Custom; returns the bottom of what it drew. */
static int
view_kind_cards(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect card;
	const char *line;
	kl_color ground;
	unsigned hit;
	size_t length;
	int card_width;
	int top;
	int i;

	/* The title and what to do. */
	(void)kl_text_draw(style->text, style->canvas, area->x + 18, area->y + 36, "Add Event", strlen("Add Event"), 18U, 1, style->theme->text);
	line = "Drag an icon to a date on the calendar to create a new event.";
	length = kl_text_break(style->text, line, 12U, 0, area->width - 36);
	(void)kl_text_draw(style->text, style->canvas, area->x + 18, area->y + 58, line, length, 12U, 0, style->theme->text_secondary);
	(void)kl_text_draw_fit(style->text, style->canvas, area->x + 18, area->y + 75, line + length, 12U, 0, area->width - 36, style->theme->text_secondary);

	/* The kinds' cards, two by two. */
	card_width = (area->width - 2 * 14 - 8) / 2;
	top = area->y + 92;
	for (i = 0; i < SC_ICONS; i++) {
		/* The card and its input: a press held and moved is a drag. */
		card.x = area->x + 14 + (i % 2) * (card_width + 8);
		card.y = top + (i / 2) * (CAL_KIND_HEIGHT + 8);
		card.width = card_width;
		card.height = CAL_KIND_HEIGHT;
		hit = view_drag_source(view, ui, CAL_ID_KIND, i, &card, now_us);

		/* Drawn: white (a lighter veil on glass), tinted under the pointer, its icon, its kind and what it holds. */
		ground = CAL_COLOR_SURFACE;
		if (view->glass)
			ground = CAL_COLOR_KIND_GLASS;
		kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, ground);
		if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
			kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, KL_RGBA(style->theme->accent, 16));
		kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, 1.0f, style->theme->panel_edge);
		kl_canvas_image(style->canvas, &view->icons[i], (float)(card.x + (card.width - CAL_ICON) / 2), (float)card.y + 6.0f, (float)CAL_ICON, (float)CAL_ICON, 0.0f, 1.0f);
		view_centred_fit(style, card.x + card.width / 2, card.y + 78, view_kinds[i], 13U, 1, card.width - 8, style->theme->text);
		view_centred_fit(style, card.x + card.width / 2, card.y + 96, view_kind_lines[i], 10U, 0, card.width - 8, style->theme->text_secondary);
	}

	/* Custom: not in the mock. */
	card.x = area->x + 14;
	card.y = top + 2 * (CAL_KIND_HEIGHT + 8);
	card.width = area->width - 28;
	card.height = 52;
	hit = kl_ui_hit(ui, CAL_ID_CUSTOM, 0U, &card);
	if ((hit & KL_HIT_CLICKED) != 0U)
		view_notice(view, "Custom kinds are not in this version yet.", now_us);
	ground = CAL_COLOR_SURFACE;
	if (view->glass)
		ground = CAL_COLOR_KIND_GLASS;
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, ground);
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, KL_RGBA(style->theme->accent, 16));
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, 1.0f, style->theme->panel_edge);
	kl_canvas_circle(style->canvas, (float)card.x + 28.0f, (float)card.y + 26.0f, 16.0f, KL_RGBA(style->theme->accent, 30));
	kl_icon_draw(style->canvas, KL_ICON_PLUS, (float)card.x + 19.0f, (float)card.y + 17.0f, 18.0f, style->theme->accent);
	(void)kl_text_draw(style->text, style->canvas, card.x + 54, card.y + 23, "Custom", strlen("Custom"), 13U, 1, style->theme->text);
	(void)kl_text_draw(style->text, style->canvas, card.x + 54, card.y + 40, "Create your own", strlen("Create your own"), 11U, 0, style->theme->text_secondary);

	/* Succeeded: the bottom of the Custom card. */
	return card.y + card.height;
}

/*
 * Draws the small desk calendar of the day chosen in 3D in an area: still,
 * its page turning over when the day changes, a soft shadow under.
 */
static void
view_desk(
	struct cal_view *view,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct r3_texture textures[SC_TEXTURES];
	struct r3_matrix turn;
	struct r3_matrix tilt;
	struct r3_matrix place;
	struct cal_date next;
	float flip;
	float opacity;
	float progress;
	const struct kl_rect *clip;
	int drew_page;
	int drew_next;
	int error;
	int still;
	int whole;
	int same;
	int i;

	/*
	 * A frame drawn only in a part away from the desk calendar (a lit
	 * widget, BUG-226) leaves it as it is: its 3D picture is not made
	 * again, which was most of a hover's frame (2026-10-12, the Pi 4).
	 * What was kept under it stays kept, as nothing was drawn there
	 * (ws210-p014), when it was kept for this area.
	 */
	view->desk_seen = 1;
	clip = &style->canvas->clip;
	same = 0;
	if (view->desk_area.x == area->x &&
	    view->desk_area.y == area->y &&
	    view->desk_area.width == area->width &&
	    view->desk_area.height == area->height)
		same = 1;
	if (!same)
		view->desk_valid = 0;
	if (area->x >= clip->x + clip->width || area->x + area->width <= clip->x)
		return;
	if (area->y >= clip->y + clip->height || area->y + area->height <= clip->y)
		return;

	/*
	 * Drawn again: what is under it is kept again below, but only when the
	 * frame draws all of its area; one drawn in a part that cuts it keeps
	 * nothing (the rest of the area still holds the last frame's desk
	 * calendar), and the next frame of the desk alone draws the whole view.
	 */
	view->desk_valid = 0;
	whole = 0;
	if (area->x >= clip->x &&
	    area->y >= clip->y &&
	    area->x + area->width <= clip->x + clip->width &&
	    area->y + area->height <= clip->y + clip->height)
		whole = 1;

	/* The target and the picture at the area's size (made again when it changes). */
	if (view->picture.width != area->width || view->picture.height != area->height) {
		kl_image_release(&view->picture);
		r3_target_release(&view->target);
		error = kl_image_create(&view->picture, area->width, area->height);
		if (error != 0)
			return;
		error = r3_target_init(&view->target, area->width * CAL_SUPERSAMPLE, area->height * CAL_SUPERSAMPLE);
		if (error != 0) {
			kl_image_release(&view->picture);
			return;
		}
		view->picture_still = 0;
	}

	/* The pages' pictures: the day shown, and under it the day it turns to. */
	next = view->shown;
	if (view->flipping)
		next = view->flip_to;
	drew_page = view_page(view, style, SC_TEXTURE_PAGE, &view->shown);
	drew_next = view_page(view, style, SC_TEXTURE_NEXT, &next);

	/*
	 * Still, with the pages the picture was made of: the picture as it is
	 * (ws210-p014, 2026-10-12: the desk calendar made again in 3D for each
	 * frame was a quarter of a whole frame's time on the Pi 4).  A page
	 * that starts to turn in this frame has not moved yet and hides the
	 * page under it, so the still picture is its first frame too (the
	 * frame of the click that chose the day).
	 */
	still = 0;
	if (view->picture_still && !drew_page) {
		if (!view->flipping && !drew_next)
			still = 1;
		else if (view->flipping && now_us <= view->flip_us)
			still = 1;
	}

	/* Otherwise the desk calendar made in 3D into the picture. */
	if (!still) {
		/* The pages as its textures. */
		for (i = 0; i < SC_TEXTURES; i++) {
			textures[i].pixels = view->pages[i].pixels;
			textures[i].width = view->pages[i].width;
			textures[i].height = view->pages[i].height;
			textures[i].stride = view->pages[i].stride;
		}

		/* The page turning: over the top, eased, fading out from a third of the way. */
		flip = 0.0f;
		opacity = 1.0f;
		if (view->flipping) {
			progress = (float)(now_us - view->flip_us) / (float)CAL_FLIP_US;
			flip = 0.85f * CAL_PI * view_ease(progress);
			if (progress > 0.3f)
				opacity = 1.0f - view_ease((progress - 0.3f) / 0.6f);
		}

		/* The camera: the desk calendar a little turned and tilted, before it. */
		view->target.focal = (float)view->target.height * 2.3f;
		view->target.cx = (float)view->target.width * 0.5f;
		view->target.cy = (float)view->target.height * 0.5f;
		r3_rotate_y(&turn, -0.3f);
		r3_rotate_x(&tilt, 0.18f);
		r3_translate(&place, 0.0f, 0.0f, CAL_DESK_DISTANCE);
		r3_combine(&tilt, &turn, &turn);
		r3_combine(&place, &turn, &turn);

		/* The desk calendar, into the picture; a still one is kept. */
		r3_target_clear(&view->target);
		sc_mesh_clear(view->mesh);
		sc_desk_calendar(view->mesh, flip, opacity);
		sc_draw(&view->target, view->mesh, &turn, textures);
		r3_resolve(&view->target, CAL_SUPERSAMPLE, &view->picture);
		view->picture_still = 0;
		if (!view->flipping)
			view->picture_still = 1;
	}

	/* What is under it, kept for the frames of the desk alone (when the frame draws all of it), and the shadow on the desk. */
	if (whole)
		view_keep_under(view, style, area);
	kl_canvas_shadow(style->canvas, (float)area->x + (float)area->width * 0.2f, (float)area->y + (float)area->height * 0.8f, (float)area->width * 0.6f, 5.0f, 3.0f, 6.0f, KL_RGBA(0x1f3a66, 40));

	/* The picture over it. */
	kl_canvas_image(style->canvas, &view->picture, (float)area->x, (float)area->y, (float)area->width, (float)area->height, 0.0f, 1.0f);
}

/*
 * Keeps what is on the canvas under the desk calendar's area, for the
 * frames of the desk alone; the area must lie within the canvas.
 */
static void
view_keep_under(
	struct cal_view *view,
	const struct kl_style *style,
	const struct kl_rect *area)
{
	const uint32_t *line;
	size_t row;
	int error;

	/* Desk-only shortcut uses pixel-exact copy at 100 % scale. */
	if (style->canvas->scale != 0U && style->canvas->scale != KL_SCALE_BASE) {
		view->desk_valid = 0;
		return;
	}

	/* Within the canvas, or not kept. */
	if (area->x < 0 ||
	    area->y < 0 ||
	    area->x + area->width > style->canvas->width ||
	    area->y + area->height > style->canvas->height)
		return;

	/* A picture of the area's size (made again when it changes). */
	if (view->under.width != area->width || view->under.height != area->height) {
		kl_image_release(&view->under);
		error = kl_image_create(&view->under, area->width, area->height);
		if (error != 0)
			return;
	}

	/* The canvas's rows under it. */
	for (row = 0; row < (size_t)area->height; row++) {
		line = style->canvas->pixels + ((size_t)area->y + row) * style->canvas->stride + (size_t)area->x;
		memcpy(view->under.pixels + row * view->under.stride, line, (size_t)area->width * sizeof(line[0]));
	}

	/* Kept: a frame of the desk alone may follow. */
	view->desk_area = *area;
	view->desk_valid = 1;
}

/*
 * Draws a page's picture for a day, unless it shows that day already: a
 * band with the month (red on a Sunday), the day's number large, and the
 * day of the week.  Returns 1 when it drew the page, 0 when not.
 */
static int
view_page(
	struct cal_view *view,
	const struct kl_style *style,
	int index,
	const struct cal_date *date)
{
	struct kl_style page_style;
	struct kl_canvas canvas;
	struct kl_image *image;
	struct kl_rect rect;
	char text[32];
	kl_color band;
	kl_color band_ink;
	kl_color ink;
	int weekday;
	int error;
	int same;
	size_t i;

	/* The picture, made once. */
	image = &view->pages[index];
	if (image->pixels == NULL) {
		error = kl_image_create(image, CAL_PAGE_WIDTH, CAL_PAGE_HEIGHT);
		if (error != 0)
			return 0;
		view->page_dates[index].year = 0;
	}

	/* Showing the day already, in the accent the user chose now (ws179-p002). */
	same = cal_same_day(&view->page_dates[index], date);
	if (same && view->page_accents[index] == style->theme->accent)
		return 0;

	/* A canvas on it. */
	error = kl_canvas_init(&canvas, image->pixels, image->stride, image->width, image->height);
	if (error != 0)
		return 0;

	/* The colors: the band in the accent the user chose with its ink (red with white on a Sunday), the number red on a Sunday and blue on a Saturday. */
	weekday = cal_weekday(date);
	band = style->theme->accent;
	band_ink = style->theme->accent_ink;
	ink = style->theme->text;
	if (weekday == 0) {
		band = KL_RGB(0xe5484d);
		band_ink = CAL_COLOR_WHITE;
		ink = CAL_COLOR_SUNDAY_TEXT;
	} else if (weekday == 6) {
		ink = CAL_COLOR_SATURDAY_TEXT;
	}

	/* The paper, and the band at its top. */
	rect.x = 0;
	rect.y = 0;
	rect.width = image->width;
	rect.height = image->height;
	kl_canvas_fill(&canvas, &rect, CAL_COLOR_WHITE);
	rect.height = 64;
	kl_canvas_fill(&canvas, &rect, band);

	/* The month in capitals and the year on the band. */
	(void)snprintf(text, sizeof(text), "%s %d", cal_month_name(date->month), date->year);
	for (i = 0; text[i] != '\0'; i++) {
		/* One letter in capitals. */
		if (text[i] >= 'a' && text[i] <= 'z')
			text[i] = (char)(text[i] - 'a' + 'A');
	}

	/* The words, centred, through a style on the page's canvas. */
	page_style = *style;
	page_style.canvas = &canvas;
	view_centred(&page_style, image->width / 2, 42, text, 20U, 1, band_ink);
	(void)snprintf(text, sizeof(text), "%d", date->day);
	view_centred(&page_style, image->width / 2, 196, text, 118U, 1, ink);
	view_centred(&page_style, image->width / 2, 240, cal_weekday_name(weekday), 22U, 0, style->theme->text_secondary);

	/* The page's lower edge, a faint line. */
	rect.y = image->height - 2;
	rect.height = 2;
	kl_canvas_fill(&canvas, &rect, KL_RGB(0xe3e8f0));

	/* Done: it shows the day. */
	kl_canvas_release(&canvas);
	view->page_dates[index] = *date;
	view->page_accents[index] = style->theme->accent;
	return 1;
}

/*
 * Carries out the end of a press on a kind's card at a point: a drag let
 * go on a day adds an event there, a press that did not move says what to
 * do, a drag let go elsewhere does nothing.
 */
static void
view_let_go(
	struct cal_view *view,
	int kind,
	double x,
	double y,
	uint64_t now_us)
{
	const struct cal_cell *cell;

	/* A click: what to do. */
	if (!view->drag_moved && kind == CAL_DRAG_MEMO) {
		view_notice(view, "Drag the memo onto a date to keep it there.", now_us);
		return;
	} else if (!view->drag_moved) {
		view_notice(view, "Drag the card onto a date to add an event.", now_us);
		return;
	}

	/* The day under the point, among the cells of the frame. */
	cell = view_target(view, x, y);
	if (cell == NULL)
		return;

	/* The memo kept there, or an event added. */
	if (kind == CAL_DRAG_MEMO)
		view_memo_drop(view, &cell->date, now_us);
	else
		view_drop(view, view_kind_lists[kind], &cell->date, now_us);
}

/*
 * Finds the cell of the frame drawn that holds a point, a grey day of the
 * months and a column of the week or the day too; NULL when none does.
 */
static const struct cal_cell *
view_target(
	const struct cal_view *view,
	double x,
	double y)
{
	const struct kl_rect *rect;
	size_t i;

	/* Each cell of the frame. */
	for (i = 0; i < view->cell_count; i++) {
		rect = &view->cells[i].rect;
		if (x >= rect->x &&
		    x < rect->x + rect->width &&
		    y >= rect->y &&
		    y < rect->y + rect->height)
			return &view->cells[i];
	}

	/* No cell there. */
	return NULL;
}

/*
 * Records a card that may be dragged onto a date (a kind of event, or the
 * memo) and follows its drag: a press held and moved is a drag, its end
 * is carried out where it is let go.  Returns what the input did to it
 * (KL_HIT_* bits).
 */
static unsigned
view_drag_source(
	struct cal_view *view,
	struct kl_ui *ui,
	uint32_t id,
	int kind,
	const struct kl_rect *rect,
	uint64_t now_us)
{
	double px;
	double py;
	double distance;
	unsigned hit;

	/* Remember this card's bounds for touch drag initiation. */
	if (view->drag_source_count < CAL_DRAG_SOURCES_MAX) {
		view->drag_sources[view->drag_source_count].rect = *rect;
		view->drag_sources[view->drag_source_count].kind = kind;
		view->drag_source_count++;
	}

	/* The card, and a press on it starting a drag (none other under way). */
	hit = kl_ui_hit(ui, id, (uint32_t)kind, rect);
	if (view->touch_drag)
		return hit;

	kl_ui_pointer(ui, &px, &py);
	if ((hit & KL_HIT_ACTIVE) != 0U && view->dragging < 0) {
		view->dragging = kind;
		view->drag_moved = 0;
		view->drag_from_x = px;
		view->drag_from_y = py;
	}

	/* Held and moved far enough from where it was pressed: a drag. */
	distance = fabs(px - view->drag_from_x) + fabs(py - view->drag_from_y);
	if (view->dragging == kind && (hit & KL_HIT_ACTIVE) != 0U && distance > CAL_DRAG_START)
		view->drag_moved = 1;

	/* Let go: carried out where it is. */
	if (view->dragging == kind && (hit & KL_HIT_ACTIVE) == 0U) {
		view_let_go(view, kind, px, py, now_us);
		view->dragging = -1;
	}

	/* What the input did to it. */
	return hit;
}

/*
 * Draws the application's memo from a top edge in the panel: its header
 * (a note, "Memo", and a grip to drag it by onto a date) and its words,
 * which take the keyboard when clicked, in a height.  Returns the edge
 * below it.
 */
static int
view_memo(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	int top,
	int height,
	uint64_t now_us)
{
	struct kl_rect header;
	struct kl_rect text;
	unsigned changes;
	unsigned hit;
	int error;
	int i;

	/* The header, which drags the memo: a note, the title, the grip and a word of what to do. */
	header.x = area->x + 14;
	header.y = top;
	header.width = area->width - 28;
	header.height = CAL_MEMO_HEADER;
	hit = view_drag_source(view, ui, CAL_ID_MEMO_GRIP, CAL_DRAG_MEMO, &header, now_us);
	if ((hit & (KL_HIT_HOT | KL_HIT_ACTIVE)) != 0U)
		kl_canvas_round(style->canvas, (float)header.x, (float)header.y, (float)header.width, (float)header.height, 8.0f, style->theme->hover);
	view_note_icon(style->canvas, (float)header.x + 6.0f, (float)header.y + 6.0f, 18.0f);
	(void)kl_text_draw(style->text, style->canvas, header.x + 32, header.y + 20, "Memo", strlen("Memo"), 15U, 1, style->theme->text);
	(void)kl_text_draw(style->text, style->canvas, header.x + header.width - 112, header.y + 19, "Drag to a date", strlen("Drag to a date"), 11U, 0, style->theme->text_secondary);
	for (i = 0; i < 6; i++)
		kl_canvas_circle(style->canvas, (float)(header.x + header.width - 14 + (i % 2) * 5), (float)(header.y + 10 + (i / 2) * 5), 1.4f, style->theme->text_faint);

	/* The words, in libkeiland's text area (an input method's text too, ws090-p022). */
	text.x = area->x + 14;
	text.y = top + CAL_MEMO_HEADER + 4;
	text.width = area->width - 28;
	text.height = height;
	changes = kl_text_area(ui, style, CAL_ID_MEMO_TEXT, &text, &view->memo, "Write a memo...");

	/* A change is kept at once (one small file). */
	if ((changes & KL_FIELD_CHANGED) != 0U) {
		error = cal_store_set_memo(view->memo.text);
		if (error != 0)
			cal_log("MEMO save-failed error=%d", error);
	}

	/* The edge below it. */
	return text.y + text.height;
}

/*
 * Draws the day chosen on a card: its small desk calendar in 3D (its page
 * turning when the day changes), its date, and its events and memos (a
 * memo's words in full).
 */
static void
view_chosen_day(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *card,
	uint64_t now_us)
{
	struct view_entry entries[CAL_DAY_EVENTS];
	struct kl_rect desk;
	struct kl_rect row;
	unsigned hit;
	int top;
	const char *plural;
	char line[160];
	size_t count;
	size_t i;
	int weekday;
	int y;

	/* The card, a faint veil. */
	kl_canvas_round(style->canvas, (float)card->x, (float)card->y, (float)card->width, (float)card->height, 14.0f, KL_RGBA(style->theme->accent, 14));

	/* The small desk calendar at the left of its header. */
	desk.x = card->x + 6;
	desk.y = card->y + 4;
	desk.width = CAL_DAY_DESK_WIDTH;
	desk.height = CAL_DAY_DESK_HEIGHT;
	view_desk(view, style, &desk, now_us);

	/* The day's date and how many things it holds. */
	weekday = cal_weekday(&view->selected);
	count = view_day(view, &view->selected, entries, CAL_DAY_EVENTS);
	(void)kl_text_draw_fit(style->text, style->canvas, card->x + 90, card->y + 34, cal_weekday_name(weekday), 15U, 1, card->width - 100, style->theme->text);
	(void)snprintf(line, sizeof(line), "%s %d, %d", cal_month_name(view->selected.month), view->selected.day, view->selected.year);
	(void)kl_text_draw_fit(style->text, style->canvas, card->x + 90, card->y + 54, line, 12U, 0, card->width - 100, style->theme->text_secondary);
	plural = "s";
	if (count == 1U)
		plural = "";
	(void)snprintf(line, sizeof(line), "%zu item%s", count, plural);
	(void)kl_text_draw_fit(style->text, style->canvas, card->x + 90, card->y + 72, line, 11U, 0, card->width - 100, style->theme->text_faint);

	/* Its items under the header, as far as the card goes. */
	kl_canvas_clip_push(style->canvas, card);
	y = card->y + CAL_DAY_DESK_HEIGHT + 14;
	for (i = 0; i < count && y < card->y + card->height; i++) {
		/* A memo: its note and its words in full. */
		top = y;
		if (entries[i].memo != NULL) {
			view_note_icon(style->canvas, (float)card->x + 12.0f, (float)y - 12.0f, 14.0f);
			y += view_words(style, entries[i].memo, card->x + 32, y - 15, card->width - 44, 12U, style->theme->text, 1) + 4;
		} else {
			/* An event: its calendar's dot, its time and its title. */
			kl_canvas_circle(style->canvas, (float)card->x + 18.0f, (float)y - 4.0f, 4.0f, cal_list_color(entries[i].list));
			if (entries[i].time[0] != '\0')
				(void)snprintf(line, sizeof(line), "%s  %s", entries[i].time, entries[i].title);
			else if (entries[i].all_day && !entries[i].continued)
				(void)snprintf(line, sizeof(line), "All day  %s", entries[i].title);
			else
				(void)snprintf(line, sizeof(line), "%s", entries[i].title);
			(void)kl_text_draw_fit(style->text, style->canvas, card->x + 32, y, line, 12U, 0, card->width - 44, style->theme->text);
			y += 20;
		}

		/* The row opens the item in the editor. */
		row.x = card->x + 6;
		row.y = top - 16;
		row.width = card->width - 12;
		row.height = y - top;
		hit = kl_ui_hit(ui, CAL_ID_DAY_ITEM, (uint32_t)i, &row);
		if ((hit & KL_HIT_CLICKED) != 0U)
			view_edit(view, entries[i].index, &entries[i], now_us);
	}

	/* The clip goes; a day with nothing says so. */
	kl_canvas_clip_pop(style->canvas);
	if (count == 0U)
		(void)kl_text_draw(style->text, style->canvas, card->x + 14, card->y + CAL_DAY_DESK_HEIGHT + 14, "Nothing on this day.", strlen("Nothing on this day."), 12U, 0, style->theme->text_faint);
}

/*
 * Keeps the application's memo on a day (while the program runs): its
 * first line its title; the cell sinks a moment and the day is chosen.
 */
static void
view_memo_drop(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	char message[128];
	int error;

	/* An empty memo keeps nothing. */
	if (view->memo.length == 0U) {
		view_notice(view, "Write something in the memo first.", now_us);
		return;
	}

	/* A copy of the memo kept on the day (its first line its title). */
	error = cal_store_add_memo(date, view->memo.text);
	if (error != 0) {
		view_notice(view, "The memo could not be kept.", now_us);
		return;
	}

	/* The log the tests read. */
	cal_log("MEMO date=%04d-%02d-%02d length=%zu", date->year, date->month, date->day, view->memo.length);

	/* The cell sinks (not with the motion reduced). */
	if (!view->reduce_motion) {
		view->sinking = 1;
		view->sink_us = now_us;
		view->sink_date = *date;
	}

	/* The day chosen, and a word of what was kept. */
	view_select(view, date, now_us);
	(void)snprintf(message, sizeof(message), "Kept the memo on %s %d.", cal_month_name(date->month), date->day);
	view_notice(view, message, now_us);
}

/*
 * Draws a note in a square box of a size at (x, y): an amber sheet with
 * its corner folded and two lines.
 */
static void
view_note_icon(
	struct kl_canvas *canvas,
	float x,
	float y,
	float size)
{
	float fold[6];

	/* The sheet, its folded corner and its lines. */
	kl_canvas_round(canvas, x, y, size, size, size * 0.18f, CAL_COLOR_MEMO);
	fold[0] = x + size * 0.62f;
	fold[1] = y + size;
	fold[2] = x + size;
	fold[3] = y + size * 0.62f;
	fold[4] = x + size * 0.62f;
	fold[5] = y + size * 0.62f;
	kl_canvas_polygon(canvas, fold, 3, KL_RGB(0xfcd34d));
	kl_canvas_line(canvas, x + size * 0.22f, y + size * 0.32f, x + size * 0.78f, y + size * 0.32f, size * 0.09f, KL_RGBA(0xffffff, 230));
	kl_canvas_line(canvas, x + size * 0.22f, y + size * 0.52f, x + size * 0.52f, y + size * 0.52f, size * 0.09f, KL_RGBA(0xffffff, 230));
}

/*
 * Lays out (and draws, when asked) words in a width: each line of the
 * text broken into pieces that fit.  Returns the height they take, or
 * with draw -1 the width of their last piece (where a caret goes).
 */
static int
view_words(
	const struct kl_style *style,
	const char *text,
	int x,
	int y,
	int width,
	unsigned pixels,
	kl_color color,
	int draw)
{
	struct kl_text_line metrics;
	size_t length;
	size_t end;
	size_t shown;
	size_t at;
	int line_height;
	int height;
	int last;

	/* The line's height. */
	kl_text_metrics(style->text, pixels, &metrics);
	line_height = metrics.height + 4;
	height = 0;
	last = 0;
	at = 0;
	length = strlen(text);

	/* Each line of the text (a line break ends one; an empty one is a gap). */
	while (at <= length && height < 4000) {
		/* Where the text's line ends. */
		end = at;
		while (end < length && text[end] != '\n')
			end++;

		/* Its pieces that fit the width (an empty line is one empty piece). */
		do {
			/* One piece: what fits the width, of what is left of the line. */
			shown = end - at;
			if (shown > 0U)
				shown = kl_text_break(style->text, text + at, pixels, 0, width);

			/* No further than the line's end, and a byte at least while some is left. */
			if (shown > end - at)
				shown = end - at;
			else if (shown == 0U && end > at)
				shown = 1;

			/* Drawn on its line. */
			if (draw == 1)
				(void)kl_text_draw(style->text, style->canvas, x, y + height + metrics.ascent, text + at, shown, pixels, 0, color);
			last = kl_text_width(style->text, text + at, shown, pixels, 0);
			height += line_height;
			at += shown;
		} while (at < end);

		/* Past the line break. */
		at = end + 1U;
	}

	/* The width of the last piece, for a caret. */
	if (draw == -1)
		return last;

	/* The height. */
	return height;
}

/*
 * Draws the kind being dragged at the pointer: its icon and name on a
 * small card, a little see-through.
 */
static void
view_ghost(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style)
{
	double px;
	double py;
	float x;
	float y;

	/* Only a drag that has moved. */
	if (view->dragging < 0 || !view->drag_moved)
		return;

	/* The card under the pointer's or touch's corner. */
	if (view->touch_drag) {
		px = view->drag_x;
		py = view->drag_y;
	} else {
		kl_ui_pointer(ui, &px, &py);
	}
	x = (float)px - 20.0f;
	y = (float)py - 20.0f;
	kl_canvas_shadow(style->canvas, x, y + 3.0f, 132.0f, 44.0f, 12.0f, 10.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, x, y, 132.0f, 44.0f, 12.0f, kl_theme_choose(KL_RGBA(0xffffff, 230), KL_RGBA(0x2a2f38, 230)));

	/* The memo: its note and "Memo". */
	if (view->dragging == CAL_DRAG_MEMO) {
		view_note_icon(style->canvas, x + 10.0f, y + 10.0f, 24.0f);
		(void)kl_text_draw(style->text, style->canvas, (int)x + 46, (int)y + 27, "Memo", strlen("Memo"), 13U, 1, style->theme->text);
		return;
	}

	/* A kind: its icon and its name. */
	kl_canvas_image(style->canvas, &view->icons[view->dragging], x + 4.0f, y + 4.0f, 36.0f, 36.0f, 0.0f, 1.0f);
	(void)kl_text_draw(style->text, style->canvas, (int)x + 46, (int)y + 27, view_kinds[view->dragging], strlen(view_kinds[view->dragging]), 13U, 1, style->theme->text);
}

/*
 * Lists the items of a day, the events of hidden calendars left out: the
 * events all day first, then by their start, then the memos kept there.
 * Returns how many.
 */
static size_t
view_day(
	const struct cal_view *view,
	const struct cal_date *date,
	struct view_entry *entries,
	size_t size)
{
	struct cal_turn turns[CAL_DAY_EVENTS];
	const struct cal_picture *picture;
	struct view_entry *entry;
	size_t count;
	size_t i;

	/* The newest picture of what is shown, holding this day. */
	view_model_show(view);
	cal_model_range(date, date);
	picture = cal_model_take();
	if (size > CAL_DAY_EVENTS)
		size = CAL_DAY_EVENTS;
	count = cal_picture_day(picture, date, turns, size, NULL);

	/* Each turn as an entry; a turn's time is shown on its first day alone. */
	for (i = 0; i < count; i++) {
		entry = &entries[i];
		memset(entry, 0, sizeof(*entry));
		entry->title = turns[i].title;
		entry->list = (enum cal_list)turns[i].calendar;
		entry->index = turns[i].item;
		entry->memo = turns[i].memo;
		entry->all_day = turns[i].all_day;
		entry->start = turns[i].start;
		entry->end = turns[i].end;
		entry->marks = turns[i].marks;
		entry->first = turns[i].first;
		entry->last = turns[i].last;
		entry->continued = !cal_same_day(&turns[i].first, date);
		if (entry->memo == NULL && !entry->all_day && !entry->continued)
			(void)snprintf(entry->time, sizeof(entry->time), "%02d:%02d", entry->start / 60, entry->start % 60);
	}

	/* The number found. */
	return count;
}

/*
 * Tells the model which calendars the sidebar shows.
 */
static void
view_model_show(
	const struct cal_view *view)
{
	char key[96];
	int list;

	for (list = 0; list < CAL_LISTS; list++) {
		(void)snprintf(key, sizeof(key), "local/%s", cal_list_name((enum cal_list)list));
		cal_model_show(key, (view->hidden & (1U << list)) == 0U);
	}
}

/*
 * Chooses a day: the desk calendar turns to it.
 */
static void
view_select(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	/* The day, and the page. */
	view->selected = *date;
	cal_log("SELECT date=%04d-%02d-%02d", date->year, date->month, date->day);
	view_show(view, date, now_us);
}

/*
 * Lists the parts a click that chose another day changed, to be drawn
 * again in the same frame: the cell of the day chosen before (its ring),
 * when the frame drew it, and the card of the day chosen (its date, its
 * items and the desk calendar), when the frame drew it.
 */
static void
view_redraw_day(
	struct cal_view *view,
	const struct cal_date *before)
{
	size_t index;
	int same;

	/* The cell of the day chosen before. */
	view->redraw_count = 0;
	for (index = 0; index < view->cell_count; index++) {
		if (!view->cells[index].inside)
			continue;
		same = cal_same_day(&view->cells[index].date, before);
		if (same) {
			view->redraw[view->redraw_count] = view->cells[index].rect;
			view->redraw_count++;
			break;
		}
	}

	/* The card of the day chosen. */
	if (view->day_card.width > 0 && view->day_card.height > 0) {
		view->redraw[view->redraw_count] = view->day_card;
		view->redraw_count++;
	}
}

/*
 * Turns the desk calendar's page to a day: at once when the motion is
 * reduced, else over the top (a page still turning ends first).
 */
static void
view_show(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	int same;

	/* A page still turning ends where it was going. */
	if (view->flipping) {
		view->flipping = 0;
		view->shown = view->flip_to;
	}

	/* The day shown already. */
	same = cal_same_day(&view->shown, date);
	if (same)
		return;

	/* With the motion reduced, at once. */
	cal_log("FLIP from=%04d-%02d-%02d to=%04d-%02d-%02d reduced=%d",
		view->shown.year,
		view->shown.month,
		view->shown.day,
		date->year,
		date->month,
		date->day,
		view->reduce_motion);
	if (view->reduce_motion) {
		view->shown = *date;
		return;
	}

	/* The page turns from now. */
	view->flipping = 1;
	view->flip_us = now_us;
	view->flip_to = *date;
}

/*
 * Keeps a kind of event dropped on a day: an event of the whole day of its
 * calendar, with the title of a new one (and the hour from 9 for when the
 * whole day is turned off), opened in the editor; a drag by the mouse
 * gives the title the keyboard.  A grey day of another month whose own
 * cell is not in view brings that month into view.
 */
static void
view_drop(
	struct cal_view *view,
	enum cal_list list,
	const struct cal_date *date,
	uint64_t now_us)
{
	struct cal_item item;
	size_t i;
	long kept;
	int seen;
	int same;
	int error;

	/* The log the tests read. */
	cal_log("DROP list=%s date=%04d-%02d-%02d", cal_list_name(list), date->year, date->month, date->day);

	/* The new event: all day, its title by its calendar. */
	memset(&item, 0, sizeof(item));
	item.list = list;
	item.date = *date;
	item.all_day = 1;
	item.start = CAL_NEW_START;
	item.end = CAL_NEW_END;
	(void)snprintf(item.title, sizeof(item.title), "%s", view_new_titles[list]);

	/* Whether a cell of the day itself is drawn (a grey day's own month may not be). */
	seen = 0;
	for (i = 0; i < view->cell_count; i++) {
		same = cal_same_day(&view->cells[i].date, &item.date);
		if (same && view->cells[i].inside)
			seen = 1;
	}

	/* Its month brought into view when it is not. */
	if (!seen)
		view_reveal(view, &item.date);

	/* Kept and opened; a failure opens it unsaved. */
	error = view_add(view, &item, now_us, &kept);
	if (error != 0)
		return;

	/* Typed over at once after a drag of the mouse; a finger keeps the keyboard down. */
	if (!view->touch_drag)
		view->edit_focus = CAL_ID_EDIT_TITLE;
}

/*
 * Keeps a new event made by a drop and shows it: its calendar brought back
 * if hidden, its day's cell sinking a moment, its day chosen and the event
 * opened in the editor, with a notice.  Returns 0 with its index in *kept,
 * or an errno value with the editor open on it unsaved.
 */
static int
view_add(
	struct cal_view *view,
	const struct cal_item *item,
	uint64_t now_us,
	long *kept)
{
	char message[128];
	int error;

	/* Kept at once. */
	error = cal_store_save_event(-1L, item, kept);
	cal_log("EVENT added index=%ld list=%s date=%04d-%02d-%02d all_day=%d start=%d end=%d error=%d", *kept, cal_list_name(item->list), item->date.year, item->date.month, item->date.day, item->all_day, item->start, item->end, error);
	if (error != 0) {
		view_select(view, &item->date, now_us);
		view_unsaved(view, item);
		cal_log("EDIT new list=%s", cal_list_name(item->list));
		view_notice(view, "The event could not be kept.", now_us);
		return error;
	}

	/* A hidden calendar is shown again: what was made must be seen. */
	if ((view->hidden & (1U << item->list)) != 0U) {
		view->hidden &= ~(1U << item->list);
		cal_log("LIST %s shown=1", cal_list_name(item->list));
	}

	/* The cell sinks (not with the motion reduced). */
	if (!view->reduce_motion) {
		view->sinking = 1;
		view->sink_us = now_us;
		view->sink_date = item->date;
	}

	/* The day chosen, the event in the editor, and a word of it. */
	view_select(view, &item->date, now_us);
	view_edit(view, *kept, NULL, now_us);
	(void)snprintf(message, sizeof(message), "Added to %s %d.", cal_month_name(item->date.month), item->date.day);
	view_notice(view, message, now_us);

	/* Succeeded: the event is kept and open. */
	return 0;
}

/*
 * Opens the editor on an event that is not kept yet, with what it holds:
 * its title, day, whether all day, times and calendar.
 */
static void
view_unsaved(
	struct cal_view *view,
	const struct cal_item *item)
{
	char text[16];

	/* The new event's fields; unsaved, it counts as changed, so that no text dropped later throws it away. */
	view->edit = *item;
	view->edit.memo = 0;
	view->edit.text = NULL;
	view->edit_index = -1;
	view->editing = 1;
	view_edit_details(view, &item->date, item->text);
	view->edit_changed = 1;
	kl_field_set(&view->edit_title, item->title);
	(void)snprintf(text, sizeof(text), "%02d:%02d", item->start / 60, item->start % 60);
	kl_field_set(&view->edit_start, text);
	(void)snprintf(text, sizeof(text), "%02d:%02d", item->end / 60, item->end % 60);
	kl_field_set(&view->edit_end, text);
}

/*
 * Brings the month of a day into view: a glide within the months shown;
 * beyond them the months are moved around it, without a glide.  The week
 * and the day keep it for when the months are drawn next.
 */
static void
view_reveal(
	struct cal_view *view,
	const struct cal_date *date)
{
	int index;

	/* Among the months of the scroll. */
	index = cal_month_index(&view->first_month, date);
	if (index >= 0 && index < CAL_MONTHS) {
		view->scroll_to = index + 1;
		view->scroll_glide = 1;
		return;
	}

	/* The months moved around it. */
	view->first_month = *date;
	view->first_month.day = 1;
	cal_add_months(&view->first_month, -(CAL_MONTHS / 2));
	view->scroll_to = CAL_MONTHS / 2 + 1;
	view->scroll_glide = 0;
}

/*
 * Starts a new event on a day clicked or tapped where it has no item (the
 * months, the week or the day): the day is chosen, and the editor opens on
 * the new event, not kept yet, of the first calendar shown (Work when all
 * are hidden).
 */
static void
view_blank(
	struct cal_view *view,
	const struct cal_date *date,
	uint64_t now_us)
{
	enum cal_list list;

	/* The log the tests read. */
	cal_log("BLANK date=%04d-%02d-%02d mode=%s", date->year, date->month, date->day, view_segments[view->mode]);

	/* The first calendar shown. */
	list = view_first_list(view);

	/* The day chosen (the same week or day stays in view). */
	view_select(view, date, now_us);

	/* The new event in the editor. */
	view_new(view, list, date);
}

/*
 * Opens the editor on a new event of a calendar on a day, with its title
 * and the hour from 9.
 */
static void
view_new(
	struct cal_view *view,
	enum cal_list list,
	const struct cal_date *date)
{
	/* The new event's fields. */
	memset(&view->edit, 0, sizeof(view->edit));
	view->edit.list = list;
	view->edit.date = *date;
	view->edit.start = CAL_NEW_START;
	view->edit.end = CAL_NEW_END;
	view->edit_index = -1;
	view->editing = 1;
	view_edit_details(view, date, NULL);
	kl_field_set(&view->edit_title, view_new_titles[list]);
	kl_field_set(&view->edit_start, "09:00");
	kl_field_set(&view->edit_end, "10:00");
	cal_log("EDIT new list=%s", cal_list_name(list));
}

/*
 * Opens a kept item in the editor: an event's title, times and calendar;
 * a memo kept on a day can only be deleted.
 */
static void
view_edit(
	struct cal_view *view,
	long index,
	const struct view_entry *turn,
	uint64_t now_us)
{
	const struct cal_item *items;
	const struct ce_group *group;
	const struct ce_event *master;
	struct cal_date day;
	int repeats;
	int spans;
	char text[16];
	size_t count;
	int start;
	int end;

	/* An item that is there. */
	items = cal_items(&count);
	if (index < 0 || (size_t)index >= count)
		return;

	/* Its fields. */
	view->edit = items[index];
	view->edit.text = NULL;
	view->edit_index = index;
	view->editing = 1;
	kl_field_set(&view->edit_title, items[index].title);

	/*
	 * A repeating event, one over more days and one whose end this program
	 * cannot write keep their days and times: they are shown, not changed.
	 */
	group = cal_store_group(index);
	day = items[index].date;
	repeats = 0;
	spans = 0;
	master = NULL;
	if (group != NULL && !items[index].memo) {
		master = group->master;
		repeats = group->rule_count != 0 || group->date_count != 0 || group->turn_count != 0 || group->change_count != 0 || master->original[0] != '\0';
		if (turn != NULL) {
			spans = !cal_same_day(&turn->first, &turn->last);
			if (repeats)
				day = turn->first;
		}
	}

	/* Its day and its details; a long text's start alone. */
	view_edit_details(view, &day, items[index].text);
	if (view->edit_text_rest != 0U && !items[index].memo)
		view_notice(view, "Only the start of the details is shown.", now_us);

	/* What a save or delete checks the files have not changed. */
	view->edit_number = cal_store_number(index);
	if (group != NULL)
		(void)ce_group_copy(group, &view->edit_group);
	view->edit_repeats = repeats;
	view->edit_fixed = repeats || spans || (master != NULL && (master->marks & (CE_END_UNREAD | CE_LENGTH_DURATION)) != 0U);
	if (repeats && turn != NULL && (turn->marks & CAL_TURN_PARTLY) != 0U)
		view_notice(view, "Only some of its repeats are shown.", now_us);
	else if (repeats)
		view_notice(view, "This event repeats. Changes apply to all of it.", now_us);

	/* An event of the whole day shows the hour from 9 for when it is turned off. */
	start = items[index].start;
	end = items[index].end;
	view->edit_first = items[index].start;
	view->edit_last = items[index].end;
	if (repeats && turn != NULL && !items[index].all_day) {
		start = turn->start;
		end = turn->end;
		view->edit_first = start;
		view->edit_last = end;
	}
	if (items[index].all_day) {
		start = CAL_NEW_START;
		end = CAL_NEW_END;
	}

	/* The times in their fields. */
	(void)snprintf(text, sizeof(text), "%02d:%02d", start / 60, start % 60);
	kl_field_set(&view->edit_start, text);
	(void)snprintf(text, sizeof(text), "%02d:%02d", end / 60, end % 60);
	kl_field_set(&view->edit_end, text);
	cal_log("EDIT open index=%ld memo=%d", index, items[index].memo);
}

/*
 * Draws the editor: its title, the event's title, its date and whether all
 * day, its start and end, its details, its calendar, and Save, Delete and
 * Cancel (a memo kept on a day: its words, Delete and Cancel).  The
 * calendars and the buttons stand at the editor's bottom; the details take
 * what room is left above them.
 */
static void
view_editor(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct kl_rect field;
	struct kl_rect button;
	struct cal_date date;
	const char *heading;
	char line[96];
	unsigned changes;
	unsigned hit;
	int clicked;
	int error;
	int lists;
	int on;
	int x;
	int y;
	int i;

	/* The field asked to take the keyboard, its text all selected (typing replaces it). */
	if (view->edit_focus == CAL_ID_EDIT_TITLE) {
		view->edit_title.anchor = 0U;
		view->edit_title.caret = view->edit_title.length;
		kl_ui_set_focus(ui, view->edit_focus, 0U);
		view->edit_focus = 0U;
	} else if (view->edit_focus == CAL_ID_EDIT_DATE) {
		view->edit_date.anchor = 0U;
		view->edit_date.caret = view->edit_date.length;
		kl_ui_set_focus(ui, view->edit_focus, 0U);
		view->edit_focus = 0U;
	}

	/* The title of the editor and the day. */
	x = area->x + 4;
	y = area->y + 22;
	heading = "Edit Event";
	if (view->edit.memo)
		heading = "Memo";
	else if (view->edit_index < 0)
		heading = "New Event";
	(void)kl_text_draw(style->text, style->canvas, x, y, heading, strlen(heading), 18U, 1, style->theme->text);

	/* The day under it: the date field's while it reads, nothing while it does not. */
	date = view->edit.date;
	error = 0;
	if (!view->edit.memo)
		error = view_field_date(view, &date);
	line[0] = '\0';
	if (error == 0)
		(void)snprintf(line, sizeof(line), "%s %d %s %d", cal_weekday_name(cal_weekday(&date)), date.day, cal_month_name(date.month), date.year);
	(void)kl_text_draw_fit(style->text, style->canvas, x, y + 20, line, 12U, 0, area->width - 8, style->theme->text_secondary);
	y += 36;

	/* A memo: its title only. */
	if (view->edit.memo) {
		(void)kl_text_draw_fit(style->text, style->canvas, x, y + 20, view->edit.title, 13U, 0, area->width - 8, style->theme->text);
		y += 40;
	} else {
		/* The title. */
		field.x = x;
		field.y = y;
		field.width = area->width - 8;
		field.height = 32;
		changes = kl_field(ui, style, CAL_ID_EDIT_TITLE, &field, &view->edit_title, "Title");
		if ((changes & KL_FIELD_CHANGED) != 0U)
			view->edit_changed = 1;
		y += 42;

		/* Days and times that cannot be changed here are shown as words. */
		if (view->edit_fixed)
			y = view_fixed_when(view, style, x, y);

		/* The date, and whether all day, on one row. */
		field.y = y;
		field.width = CAL_DATE_WIDTH;
		changes = 0U;
		if (!view->edit_fixed)
			changes = kl_field(ui, style, CAL_ID_EDIT_DATE, &field, &view->edit_date, "2026-12-31");
		if ((changes & KL_FIELD_CHANGED) != 0U) {
			/* The day under the title is drawn again. */
			view->edit_changed = 1;
			view->again = 1;
		}
		if (!view->edit_fixed) {
			(void)kl_text_draw(style->text, style->canvas, x + CAL_DATE_WIDTH + 12, y + 18, "All day", strlen("All day"), 13U, 0, style->theme->text);
			on = view->edit.all_day;
			clicked = kl_switch(ui, style, CAL_ID_EDIT_ALL_DAY, x + area->width - 60, y, &on, 0U);
			if (clicked) {
				view->edit.all_day = on;
				view->edit_changed = 1;
			}
			y += 42;
		}

		/* The start and the end, while not all day. */
		if (!view->edit.all_day && !view->edit_fixed) {
			(void)kl_text_draw(style->text, style->canvas, x, y + 21, "From", strlen("From"), 13U, 0, style->theme->text_secondary);
			field.x = x + 44;
			field.y = y;
			field.width = (area->width - 8 - 44 - 36) / 2;
			field.height = 32;
			changes = kl_field(ui, style, CAL_ID_EDIT_START, &field, &view->edit_start, "09:00");
			if ((changes & KL_FIELD_CHANGED) != 0U)
				view->edit_changed = 1;
			(void)kl_text_draw(style->text, style->canvas, field.x + field.width + 10, y + 21, "to", strlen("to"), 13U, 0, style->theme->text_secondary);
			field.x += field.width + 36;
			changes = kl_field(ui, style, CAL_ID_EDIT_END, &field, &view->edit_end, "10:00");
			if ((changes & KL_FIELD_CHANGED) != 0U)
				view->edit_changed = 1;
			y += 42;
		}

		/* The details, in the room left above the calendars. */
		lists = area->y + area->height - CAL_EDIT_LISTS;
		field.x = x;
		field.y = y;
		field.width = area->width - 8;
		field.height = lists - 10 - y;
		changes = kl_text_area(ui, style, CAL_ID_EDIT_TEXT, &field, &view->edit_text, "Details");
		if ((changes & KL_FIELD_CHANGED) != 0U) {
			view->edit_text_changed = 1;
			view->edit_changed = 1;
		}

		/* Asking before every turn of a repeating event is deleted: the words in place of the calendars. */
		if (view->edit_confirm)
			(void)kl_text_draw_fit(style->text, style->canvas, x, lists + 24, "All of its events will be deleted.", 13U, 0, area->width - 8, style->theme->text);

		/* The calendar: a dot and name for each, the one chosen ringed. */
		for (i = 0; i < CAL_LISTS && !view->edit_confirm; i++) {
			button.x = x + (i % 2) * ((area->width - 8) / 2);
			button.y = lists + (i / 2) * 30;
			button.width = (area->width - 8) / 2 - 4;
			button.height = 26;
			hit = kl_ui_hit(ui, CAL_ID_EDIT_LIST, (uint32_t)i, &button);
			if ((hit & KL_HIT_CLICKED) != 0U && view->edit.list != (enum cal_list)i) {
				view->edit.list = (enum cal_list)i;
				view->edit_changed = 1;
			}
			if ((enum cal_list)i == view->edit.list)
				kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->selection);
			else if ((hit & KL_HIT_HOT) != 0U)
				kl_canvas_round(style->canvas, (float)button.x, (float)button.y, (float)button.width, (float)button.height, 8.0f, style->theme->hover);
			kl_canvas_circle(style->canvas, (float)button.x + 14.0f, (float)button.y + 13.0f, 5.0f, cal_list_color((enum cal_list)i));
			(void)kl_text_draw(style->text, style->canvas, button.x + 26, button.y + 18, cal_list_name((enum cal_list)i), strlen(cal_list_name((enum cal_list)i)), 12U, 0, style->theme->text);
		}

		/* The buttons at the bottom. */
		y = area->y + area->height - CAL_EDIT_BUTTONS;
	}

	/* Save (an event), Delete (one kept), Cancel. */
	button.width = 72;
	button.height = 32;
	button.y = y;
	button.x = area->x + area->width - 4 - button.width;
	if (view->edit_confirm) {
		view_delete_confirm(view, ui, style, &button, now_us);
		return;
	}
	if (!view->edit.memo) {
		clicked = kl_button(ui, style, CAL_ID_EDIT_SAVE, &button, "Save", KL_BUTTON_PRIMARY);
		if (clicked)
			view_edit_save(view, now_us);
		button.x -= button.width + 6;
	}

	/* Cancel closes the editor. */
	clicked = kl_button(ui, style, CAL_ID_EDIT_CANCEL, &button, "Cancel", 0U);
	if (clicked) {
		view->editing = 0;
		cal_log("EDIT cancel");
	}

	/* Delete, for one kept; a repeating event's asks first. */
	if (view->edit_index >= 0) {
		button.x -= button.width + 6;
		clicked = kl_button(ui, style, CAL_ID_EDIT_DELETE, &button, "Delete", 0U);
		if (clicked && view->edit_repeats) {
			view->edit_confirm = 1;
			view->again = 1;
		} else if (clicked) {
			view_edit_delete(view, now_us);
		}
	}
}

/*
 * Draws the days and times of an event whose days and times are not changed
 * here, as words.  Returns where the next row begins.
 */
static int
view_fixed_when(
	const struct cal_view *view,
	const struct kl_style *style,
	int x,
	int y)
{
	char line[96];
	struct cal_date date;
	int error;

	error = view_field_date(view, &date);
	if (error != 0)
		date = view->edit.date;
	if (view->edit.all_day)
		(void)snprintf(line, sizeof(line), "%04d-%02d-%02d  All day", date.year, date.month, date.day);
	else
		(void)snprintf(line, sizeof(line), "%04d-%02d-%02d  %02d:%02d to %02d:%02d", date.year, date.month, date.day,
			view->edit_first / 60, view->edit_first % 60, view->edit_last / 60, view->edit_last % 60);
	(void)kl_text_draw(style->text, style->canvas, x, y + 18, line, strlen(line), 13U, 0, style->theme->text_secondary);

	return y + 34;
}

/* Draws the buttons that delete every turn of a repeating event or keep it. */
static void
view_delete_confirm(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	struct kl_rect *button,
	uint64_t now_us)
{
	int clicked;

	button->width = 96;
	button->x -= 24;
	clicked = kl_button(ui, style, CAL_ID_EDIT_DELETE_ALL, button, "Delete All", KL_BUTTON_PRIMARY);
	if (clicked)
		view_edit_delete(view, now_us);
	button->x -= button->width + 6;
	clicked = kl_button(ui, style, CAL_ID_EDIT_KEEP, button, "Cancel", 0U);
	if (clicked) {
		view->edit_confirm = 0;
		view->again = 1;
	}
}

/*
 * Finds the item the editor opened, as the files are now: -1 with a notice
 * when it is gone or was changed elsewhere.
 */
static long
view_edit_resolve(
	struct cal_view *view,
	uint64_t now_us)
{
	const struct ce_group *group;
	long index;
	int same;

	index = cal_store_index(view->edit_number);
	group = cal_store_group(index);
	same = 0;
	if (group != NULL && view->edit_group != NULL)
		same = ce_group_same(group, view->edit_group);
	if (!same) {
		view_notice(view, "This event was changed elsewhere. Open it again.", now_us);
		cal_log("EVENT changed elsewhere index=%ld", index);
		return -1L;
	}

	return index;
}

/*
 * Draws the editor as a card over the months' card (a window too narrow
 * for the panel), at its right under its bar; under the card, the months
 * take no click while it is open.
 */
static void
view_editor_over(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *main,
	uint64_t now_us)
{
	struct kl_rect card;
	struct kl_rect editor;
	const struct pn_look *look;

	/* The months' card takes the clicks the editor's card does not. */
	(void)kl_ui_hit(ui, CAL_ID_EDIT_VEIL, 0U, main);

	/* The card: fixed overlay width and inset at the right, even on glass. */
	look = view_look(view);
	card.width = CAL_OVER_WIDTH;
	if (card.width > main->width - 2 * CAL_OVER_INSET)
		card.width = main->width - 2 * CAL_OVER_INSET;
	card.x = main->x + main->width - CAL_OVER_INSET - card.width;
	card.y = main->y + CAL_TOPBAR;
	card.height = 92 + 2 * (CAL_KIND_HEIGHT + 8) + 52 + 14;
	view->edit_card = card;

	/* Opaque over the months even on glass: the shadow, the card and its edge. */
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y + 2.0f, (float)card.width, (float)card.height, look->radius, 10.0f, style->theme->shadow);
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, look->radius, CAL_COLOR_SURFACE);
	kl_canvas_round_border(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, look->radius, 1.0f, style->theme->panel_edge);

	/* The editor within it, inset as in the panel. */
	editor.x = card.x + 14;
	editor.y = card.y + 14;
	editor.width = card.width - 28;
	editor.height = card.height - 28;
	view_editor(view, ui, style, &editor, now_us);
}

/* Keeps the event of the editor (its date and times read from their fields) and closes the editor. */
static void
view_edit_save(
	struct cal_view *view,
	uint64_t now_us)
{
	const struct cal_item *items;
	struct cal_item item;
	char *kept_words;
	char *joined;
	size_t count;
	size_t shown;
	size_t rest;
	long index;
	long kept;
	int start;
	int end;
	int same;
	int error;

	/* The item the editor opened, unless it was changed elsewhere. */
	if (view->edit_index >= 0) {
		index = view_edit_resolve(view, now_us);
		if (index < 0)
			return;
		view->edit_index = index;
	}

	/* Its title and day; a fixed day and times stay the item's. */
	item = view->edit;
	view_copy_title(item.title, sizeof(item.title), view->edit_title.text);
	if (item.title[0] == '\0')
		(void)snprintf(item.title, sizeof(item.title), "%s", view_new_titles[item.list]);
	error = 0;
	if (!view->edit_fixed)
		error = view_field_date(view, &item.date);
	if (error != 0) {
		view_notice(view, "Write the date as 2026-12-31.", now_us);
		view->edit_focus = CAL_ID_EDIT_DATE;
		view->again = 1;
		return;
	}

	/* Its times. */
	if (!item.all_day && !view->edit_fixed) {
		error = view_parse_minute(view->edit_start.text, &start);
		if (error == 0)
			error = view_parse_minute(view->edit_end.text, &end);
		if (error != 0) {
			view_notice(view, "Write the times as 09:30.", now_us);
			return;
		}

		/* An end before the start is the start. */
		if (end < start)
			end = start;
		item.start = start;
		item.end = end;
	}

	/*
	 * Its details: the kept words when the area was not typed in; else the
	 * area's, with the kept words that did not fit after them.
	 */
	items = cal_items(&count);
	kept_words = NULL;
	if (view->edit_index >= 0 && (size_t)view->edit_index < count)
		kept_words = items[view->edit_index].text;
	joined = NULL;
	if (view->edit_index >= 0 && !view->edit_text_changed) {
		item.text = kept_words;
	} else if (view->edit_text_rest == 0U || kept_words == NULL) {
		item.text = view->edit_text.text;
	} else {
		shown = view->edit_text.length;
		rest = strlen(kept_words + view->edit_text_rest);
		joined = malloc(shown + rest + 1U);
		if (joined == NULL) {
			view_notice(view, "The event could not be kept.", now_us);
			return;
		}
		memcpy(joined, view->edit_text.text, shown);
		memcpy(joined + shown, kept_words + view->edit_text_rest, rest + 1U);
		item.text = joined;
	}

	/* Kept. */
	error = cal_store_save_event(view->edit_index, &item, &kept);
	free(joined);
	cal_log("EVENT saved index=%ld list=%s date=%04d-%02d-%02d all_day=%d start=%d end=%d error=%d", kept, cal_list_name(item.list), item.date.year, item.date.month, item.date.day, item.all_day, item.start, item.end, error);
	if (error == ESTALE) {
		cal_model_rescan();
		view_notice(view, "This event was changed elsewhere. Open it again.", now_us);
		return;
	}
	if (error != 0) {
		view_notice(view, "The event could not be kept.", now_us);
		return;
	}

	/* A new day is chosen and brought into view. */
	same = cal_same_day(&item.date, &view->edit.date);
	if (!same) {
		view_select(view, &item.date, now_us);
		view_reveal(view, &item.date);
	}

	/* The editor closes. */
	view->editing = 0;
	view_notice(view, "Event saved.", now_us);
}

/* Deletes the item of the editor and closes the editor. */
static void
view_edit_delete(
	struct cal_view *view,
	uint64_t now_us)
{
	long index;
	int error;

	/* The item the editor opened, unless it was changed elsewhere. */
	index = view_edit_resolve(view, now_us);
	if (index < 0)
		return;
	view->edit_index = index;

	/* Removed. */
	error = cal_store_delete(view->edit_index);
	cal_log("EVENT deleted index=%ld error=%d", view->edit_index, error);
	if (error == ESTALE) {
		cal_model_rescan();
		view_notice(view, "This event was changed elsewhere. Open it again.", now_us);
		return;
	}
	if (error != 0) {
		view_notice(view, "It could not be deleted.", now_us);
		return;
	}

	/* The editor closes. */
	view->editing = 0;
	view->edit_index = -1;
	view_notice(view, "Deleted.", now_us);
}

/* Copies a title into a room, cut before a whole UTF-8 character that does not fit. */
static void
view_copy_title(
	char *to,
	size_t size,
	const char *from)
{
	size_t length;

	/* As much as fits with the NUL, not into the middle of a character. */
	length = strlen(from);
	if (length >= size) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)from[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* The bytes and the NUL. */
	memcpy(to, from, length);
	to[length] = '\0';
}

/* Reads a date "YYYY-MM-DD" of a day there is, in the years the editor takes; EINVAL for anything else. */
static int
view_parse_date(
	const char *text,
	struct cal_date *date)
{
	int year;
	int month;
	int day;
	int days;
	int i;

	/* Ten characters: digits with a '-' after the year and after the month. */
	for (i = 0; i < 10; i++) {
		if (i == 4 || i == 7) {
			if (text[i] != '-')
				return EINVAL;
		} else if (text[i] < '0' || text[i] > '9') {
			return EINVAL;
		}
	}
	if (text[10] != '\0')
		return EINVAL;

	/* Their values. */
	year = (text[0] - '0') * 1000 + (text[1] - '0') * 100 + (text[2] - '0') * 10 + (text[3] - '0');
	month = (text[5] - '0') * 10 + (text[6] - '0');
	day = (text[8] - '0') * 10 + (text[9] - '0');
	if (year < CAL_EDIT_YEAR_FIRST || year > CAL_EDIT_YEAR_LAST || month < 1 || month > 12)
		return EINVAL;
	days = cal_days_in_month(year, month);
	if (day < 1 || day > days)
		return EINVAL;

	/* Succeeded: the day. */
	date->year = year;
	date->month = month;
	date->day = day;
	return 0;
}

/*
 * Reads the day of the editor's date field: the event's own while the field
 * is as it was filled (another program's may be outside the years the editor
 * takes), else the day written, within those years; EINVAL for anything else.
 */
static int
view_field_date(
	const struct cal_view *view,
	struct cal_date *date)
{
	char filled[32];
	int same;
	int error;

	/* Left as it was filled. */
	(void)snprintf(filled, sizeof(filled), "%04d-%02d-%02d", view->edit.date.year, view->edit.date.month, view->edit.date.day);
	same = strcmp(view->edit_date.text, filled);
	if (same == 0) {
		*date = view->edit.date;
		return 0;
	}

	/* A day written over it. */
	error = view_parse_date(view->edit_date.text, date);
	if (error != 0)
		return error;

	/* Succeeded: the day written. */
	return 0;
}

/*
 * Fills the editor's date and details from an event's day and words and
 * forgets any change.  Words longer than the area holds show their start,
 * cut before a character (a CR LF stays whole), with where the rest begins
 * kept for saving.
 */
static void
view_edit_details(
	struct cal_view *view,
	const struct cal_date *date,
	const char *text)
{
	char clean[CAL_TEXT_MAX];
	char line[32];
	size_t length;
	size_t back;
	int cut;

	/* The day. */
	(void)snprintf(line, sizeof(line), "%04d-%02d-%02d", date->year, date->month, date->day);
	kl_field_set(&view->edit_date, line);

	/* The words, and where the part not shown begins. */
	if (text == NULL)
		text = "";
	length = strlen(text);
	view->edit_text_rest = 0U;
	if (length > CAL_TEXT_MAX - 1U) {
		length = CAL_TEXT_MAX - 1U;
		for (back = 0U; back < 3U && ((unsigned char)text[length] & 0xc0U) == 0x80U; back++)
			length--;
		if (text[length - 1U] == '\r' && text[length] == '\n')
			length--;
		view->edit_text_rest = length;
	}

	/* The part shown, as the area keeps it. */
	(void)cal_text_clean(clean, sizeof(clean), text, length, &cut);
	kl_text_area_set(&view->edit_text, clean);
	view->edit_text_changed = 0;
	view->edit_changed = 0;

	/* A new editor: nothing of the event before. */
	ce_group_free(view->edit_group);
	view->edit_group = NULL;
	view->edit_number = 0;
	view->edit_repeats = 0;
	view->edit_fixed = 0;
	view->edit_confirm = 0;
}

/* Reports the calendar a new event takes: the first shown (Work when all are hidden). */
static enum cal_list
view_first_list(
	const struct cal_view *view)
{
	int i;

	/* The first calendar shown. */
	for (i = 0; i < CAL_LISTS; i++) {
		if ((view->hidden & (1U << i)) == 0U)
			return (enum cal_list)i;
	}

	/* All hidden. */
	return CAL_WORK;
}

/* Reports whether a point is on the editor's card over the months. */
static int
view_under_card(
	const struct cal_view *view,
	double x,
	double y)
{
	const struct kl_rect *card;

	/* No card. */
	card = &view->edit_card;
	if (card->width <= 0)
		return 0;

	/* Outside it. */
	if (x < card->x || x >= card->x + card->width)
		return 0;
	if (y < card->y || y >= card->y + card->height)
		return 0;

	/* On it. */
	return 1;
}

/* Finds the cell a text dropped at a point goes to; NULL for none, or one under the editor's card. */
static const struct cal_cell *
view_text_target(
	const struct cal_view *view,
	double x,
	double y)
{
	int under;

	/* The card hides what is under it. */
	under = view_under_card(view, x, y);
	if (under)
		return NULL;

	/* The cell there. */
	return view_target(view, x, y);
}

/* Reads a time "H:MM" or "HH:MM" as minutes of the day; EINVAL for anything else. */
static int
view_parse_minute(
	const char *text,
	int *minute)
{
	int hour;
	int minutes;
	int read;

	/* The hour and the minutes. */
	read = sscanf(text, "%d:%d", &hour, &minutes);
	if (read != 2)
		return EINVAL;
	if (hour < 0 || hour > 23 || minutes < 0 || minutes > 59)
		return EINVAL;

	/* Succeeded: the minutes of the day. */
	*minute = hour * 60 + minutes;
	return 0;
}

/*
 * Draws the week of the day chosen (seven columns, the items of each day
 * under its name) or the day chosen (its items with their times), in the
 * months' place; an item opens in the editor.
 */
static void
view_list(
	struct cal_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	struct view_entry entries[CAL_DAY_EVENTS];
	struct cal_date day;
	struct kl_rect column;
	struct kl_rect blank;
	struct kl_rect row;
	char line[192];
	kl_color ink;
	unsigned hit;
	size_t count;
	size_t i;
	int today;
	int days;
	int weekday;
	int width;
	int d;
	int y;

	/* The days shown: the week of the day chosen from its Sunday, or the day. */
	day = view->selected;
	days = 1;
	if (view->mode == CAL_MODE_WEEK) {
		weekday = cal_weekday(&day);
		cal_add_days(&day, -weekday);
		days = 7;
	}

	/* A column for each. */
	width = area->width / days;

	/* Each day's column. */
	for (d = 0; d < days; d++) {
		column.x = area->x + d * width;
		column.y = area->y;
		column.width = width;
		column.height = area->height;

		/* Its name and date, today in the accent. */
		(void)snprintf(line, sizeof(line), "%s %d", cal_weekday_name(cal_weekday(&day)), day.day);
		if (days == 1)
			(void)snprintf(line, sizeof(line), "%s, %s %d", cal_weekday_name(cal_weekday(&day)), cal_month_name(day.month), day.day);
		ink = style->theme->text;
		today = cal_same_day(&day, &view->today);
		if (today)
			ink = style->theme->accent;
		(void)kl_text_draw_fit(style->text, style->canvas, column.x + 10, column.y + 24, line, 13U, 1, column.width - 16, ink);
		if (d > 0) {
			row.x = column.x;
			row.y = column.y + 8;
			row.width = 1;
			row.height = column.height - 16;
			kl_canvas_fill(style->canvas, &row, style->theme->row_separator);
		}

		/*
		 * Under its name, where it has no item, a click or tap starts a new
		 * event of the day (the items' rows, recorded after, take theirs);
		 * the list has no hours, so the new event is from 9.
		 */
		blank = column;
		blank.y = column.y + 34;
		blank.height = column.height - 34;
		hit = kl_ui_hit(ui, CAL_ID_DAY_BLANK, (uint32_t)(day.year * 10000 + day.month * 100 + day.day), &blank);
		if ((hit & KL_HIT_CLICKED) != 0U && (hit & KL_HIT_DOUBLE) == 0U)
			view_blank(view, &day, now_us);

		/* Its items: the calendar's color, the time, the title (a memo's note). */
		count = view_day(view, &day, entries, CAL_DAY_EVENTS);
		y = column.y + 40;
		for (i = 0; i < count && y + 30 < column.y + column.height; i++) {
			row.x = column.x + 6;
			row.y = y;
			row.width = column.width - 12;
			row.height = 30;
			hit = kl_ui_hit(ui, CAL_ID_LIST_ITEM, (uint32_t)(d * CAL_DAY_EVENTS + i), &row);
			if ((hit & KL_HIT_CLICKED) != 0U)
				view_edit(view, entries[i].index, &entries[i], now_us);
			if (entries[i].memo != NULL) {
				kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 8.0f, CAL_COLOR_SURFACE);
				view_note_icon(style->canvas, (float)row.x + 4.0f, (float)row.y + 7.0f, 16.0f);
				(void)snprintf(line, sizeof(line), "%s", entries[i].title);
			} else {
				kl_canvas_round(style->canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 8.0f, KL_RGBA(cal_list_color(entries[i].list), 48));
				kl_canvas_circle(style->canvas, (float)row.x + 12.0f, (float)row.y + 15.0f, 4.0f, cal_list_color(entries[i].list));
				if (entries[i].time[0] != '\0')
					(void)snprintf(line, sizeof(line), "%s %s", entries[i].time, entries[i].title);
				else
					(void)snprintf(line, sizeof(line), "%s", entries[i].title);
			}

			/* Its line, and the next row under it. */
			(void)kl_text_draw_fit(style->text, style->canvas, row.x + 24, row.y + 20, line, 12U, 0, row.width - 30, style->theme->text);
			y += 34;
		}

		/* A day without items. */
		if (count == 0U && days == 1)
			(void)kl_text_draw(style->text, style->canvas, column.x + 10, column.y + 60, "Nothing on this day.", strlen("Nothing on this day."), 12U, 0, style->theme->text_faint);

		/* The whole column takes a drop (the list has no hours). */
		if (view->cell_count < CAL_CELLS_MAX) {
			view->cells[view->cell_count].rect = column;
			view->cells[view->cell_count].date = day;
			view->cells[view->cell_count].inside = 1;
			view->cell_count++;
		}

		/* A drag's target over it, then the next day. */
		view_target_mark(view, ui, style, &column);
		cal_add_days(&day, 1);
	}
}

/*
 * Shows a notice for a while.
 */
static void
view_notice(
	struct cal_view *view,
	const char *message,
	uint64_t now_us)
{
	/* The words and until when. */
	(void)snprintf(view->notice, sizeof(view->notice), "%s", message);
	view->notice_until = now_us + CAL_NOTICE_US;
}

/*
 * Reports where a month's block starts in the months' content (the end of
 * the last one for CAL_MONTHS).
 */
static int
view_month_top(
	const struct cal_view *view,
	int index,
	int cell_height)
{
	struct cal_date first;
	int top;
	int i;

	/* The blocks before it. */
	top = 0;
	for (i = 0; i < index && i < CAL_MONTHS; i++)
		top += CAL_HEADING + view_month_rows(view, i, &first) * cell_height;

	/* Its top. */
	return top;
}

/*
 * Reports how many weeks a month of the scroll spans, and its first day.
 */
static int
view_month_rows(
	const struct cal_view *view,
	int index,
	struct cal_date *first)
{
	int lead;
	int length;

	/* The month's 1st, the days before it in its first week, and its length. */
	*first = view->first_month;
	cal_add_months(first, index);
	lead = cal_weekday(first);
	length = cal_days_in_month(first->year, first->month);

	/* The weeks. */
	return (lead + length + 6) / 7;
}

/*
 * Reports a cell's height: six weeks and a heading fill the months' band,
 * not under CAL_CELL_MIN.
 */
static int
view_cell_height(
	const struct kl_rect *grid)
{
	int height;

	/* A sixth of the band below a heading. */
	height = (grid->height - CAL_HEADING) / 6;
	if (height < CAL_CELL_MIN)
		height = CAL_CELL_MIN;

	/* The height. */
	return height;
}

/*
 * Draws a line of text centred on a point across.
 */
static void
view_centred(
	const struct kl_style *style,
	int cx,
	int baseline,
	const char *text,
	unsigned pixels,
	int bold,
	kl_color color)
{
	int width;

	/* Half its width to the left. */
	width = kl_text_width(style->text, text, strlen(text), pixels, bold);
	(void)kl_text_draw(style->text, style->canvas, cx - width / 2, baseline, text, strlen(text), pixels, bold, color);
}

/* Draws a line of text centred within a maximum width, clipping with ellipsis when wider. */
static void
view_centred_fit(
	const struct kl_style *style,
	int cx,
	int baseline,
	const char *text,
	unsigned pixels,
	int bold,
	int max_width,
	kl_color color)
{
	int width;

	/* Leaves a line that fits centred at its exact width. */
	width = kl_text_width(style->text, text, strlen(text), pixels, bold);
	if (width <= max_width) {
		(void)kl_text_draw(style->text, style->canvas, cx - width / 2, baseline, text, strlen(text), pixels, bold, color);
		return;
	}

	/* Clips wider text with an ellipsis so it stays within the card. */
	if (max_width > 0)
		(void)kl_text_draw_fit(style->text, style->canvas, cx - max_width / 2, baseline, text, pixels, bold, max_width, color);
}

/*
 * Reports an ease in and out (a smooth step) of a time from 0 to 1.
 */
static float
view_ease(
	float t)
{
	/* Within 0 and 1. */
	if (t <= 0.0f)
		return 0.0f;
	if (t >= 1.0f)
		return 1.0f;

	/* The cubic's value. */
	return t * t * (3.0f - 2.0f * t);
}

/*
 * Starts a touch drag if (x, y) is over a drag-source card (event kind or
 * memo). Returns 1 if captured, 0 otherwise.
 */
int
cal_view_drag_begin(
	struct cal_view *view,
	double x,
	double y)
{
	const struct kl_rect *rect;
	size_t i;

	if (view->dragging >= 0)
		return 0;

	for (i = 0; i < view->drag_source_count; i++) {
		rect = &view->drag_sources[i].rect;
		if (x >= rect->x &&
		    x < rect->x + rect->width &&
		    y >= rect->y &&
		    y < rect->y + rect->height) {
			view->dragging = view->drag_sources[i].kind;
			view->drag_moved = 0;
			view->touch_drag = 1;
			view->drag_from_x = x;
			view->drag_from_y = y;
			view->drag_x = x;
			view->drag_y = y;
			return 1;
		}
	}

	return 0;
}

/*
 * Updates an active touch drag position. Returns 1 if the view needs redraw.
 */
int
cal_view_drag_move(
	struct cal_view *view,
	double x,
	double y)
{
	double distance;

	if (!view->touch_drag || view->dragging < 0)
		return 0;

	view->drag_x = x;
	view->drag_y = y;
	distance = fabs(x - view->drag_from_x) + fabs(y - view->drag_from_y);
	if (distance > CAL_DRAG_START)
		view->drag_moved = 1;

	return view->drag_moved;
}

/*
 * Ends an active touch drag (or cancels it when cancel != 0).
 */
int
cal_view_drag_end(
	struct cal_view *view,
	double x,
	double y,
	uint64_t now_us,
	int cancel)
{
	int kind;

	if (!view->touch_drag || view->dragging < 0)
		return 0;

	kind = view->dragging;
	if (!cancel)
		view_let_go(view, kind, x, y, now_us);

	view->dragging = -1;
	view->drag_moved = 0;
	view->touch_drag = 0;
	return 1;
}

/*
 * Follows a text dragged over the window to a point: the window takes it
 * (CAL_TEXT_TAKEN) unless the editor holds changes, and CAL_TEXT_REDRAW
 * when what the frame shows of the drag changed.
 */
unsigned
cal_view_text_over(
	struct cal_view *view,
	double x,
	double y)
{
	const struct cal_cell *before;
	const struct cal_cell *now;
	int was;

	/* An editor with changes keeps the window: nothing is taken. */
	was = view->text_over;
	if (view->editing && view->edit_changed) {
		view->text_over = 0;
		if (was)
			return CAL_TEXT_REDRAW;

		/* Nothing shows of it. */
		return 0U;
	}

	/* The day under it, before and now. */
	before = NULL;
	if (was)
		before = view_text_target(view, view->text_x, view->text_y);
	view->text_over = 1;
	view->text_x = x;
	view->text_y = y;
	now = view_text_target(view, x, y);

	/* Another mark or words than the last frame's. */
	if (!was || before != now)
		return CAL_TEXT_TAKEN | CAL_TEXT_REDRAW;

	/* Taken, as before. */
	return CAL_TEXT_TAKEN;
}

/* Forgets a text dragged over the window: it left, or is not taken. */
void
cal_view_text_leave(
	struct cal_view *view)
{
	/* No mark and no words of it. */
	view->text_over = 0;
}

/*
 * Makes an event of a text dropped where it was last followed: on a day of
 * the frame, that day's, else the day the text names, with the time it
 * names.  The event is kept at once and opened in the editor; with no day
 * to be found it opens on today, unsaved.  Returns 1 when the text is taken
 * (kept, or open in the editor), 0 when not.
 */
int
cal_view_text_drop(
	struct cal_view *view,
	const char *text,
	size_t length,
	const struct cal_date *today,
	int day_first,
	uint64_t now_us)
{
	const struct cal_cell *cell;
	struct cal_text_when when;
	struct cal_item item;
	struct cal_date date;
	char clean[CAL_TEXT_MAX];
	char room[TYPED_LOG_ROOM];
	long kept;
	size_t i;
	int over;
	int dated;
	int seen;
	int same;
	int cut;
	int error;

	/* Where it was dropped; the mark and the words of the drag go (no leave follows a drop). */
	over = view->text_over;
	cell = NULL;
	if (over)
		cell = view_text_target(view, view->text_x, view->text_y);
	view->text_over = 0;

	/* Nothing to drop it on, or an editor with changes. */
	if (!over || (view->editing && view->edit_changed))
		return 0;

	/* The text to keep, its title, and the day and times it names. */
	(void)cal_text_clean(clean, sizeof(clean), text, length, &cut);
	memset(&item, 0, sizeof(item));
	cal_text_title(item.title, sizeof(item.title), clean);
	if (item.title[0] == '\0') {
		view_notice(view, "There is no text to add.", now_us);
		return 0;
	}
	error = cal_text_when(clean, today, day_first, &when);
	if (error != 0) {
		view_notice(view, "The text could not be read.", now_us);
		return 0;
	}

	/* The day: the one dropped on, else the text's. */
	dated = 1;
	date = *today;
	if (cell != NULL)
		date = cell->date;
	else if (when.has_date)
		date = when.date;
	else
		dated = 0;
	cal_log("DND drop%s cell=%d date=%d time=%d cut=%d", typed_log_bytes(room, length), cell != NULL, when.has_date, when.has_time, cut);

	/* The event: the times named, else the whole day (with the hour from 9 for when that is turned off). */
	item.list = view_first_list(view);
	item.date = date;
	item.all_day = 1;
	item.start = CAL_NEW_START;
	item.end = CAL_NEW_END;
	if (when.has_time) {
		item.all_day = 0;
		item.start = when.start;
		item.end = when.end;
	}
	item.text = clean;

	/* With no day to be found: on today, unsaved, with the date to write. */
	if (!dated) {
		/* A calendar all hidden is shown: what is saved later must be seen. */
		if ((view->hidden & (1U << item.list)) != 0U) {
			view->hidden &= ~(1U << item.list);
			cal_log("LIST %s shown=1", cal_list_name(item.list));
		}
		view_select(view, &item.date, now_us);
		view_unsaved(view, &item);
		view->edit_focus = CAL_ID_EDIT_DATE;
		cal_log("EDIT text list=%s", cal_list_name(item.list));
		view_notice(view, "No date was found in the text. Set the date and save.", now_us);
		return 1;
	}

	/* Its month brought into view: always for a day the text named, and for one whose own cell is not drawn. */
	seen = 0;
	for (i = 0; i < view->cell_count; i++) {
		same = cal_same_day(&view->cells[i].date, &item.date);
		if (same && view->cells[i].inside)
			seen = 1;
	}
	if (cell == NULL || !seen)
		view_reveal(view, &item.date);

	/* Kept and opened; a failure opens it unsaved. */
	error = view_add(view, &item, now_us, &kept);
	if (error == 0 && cut)
		view_notice(view, "The text was too long; its start was kept.", now_us);

	/* Succeeded: the text is in the event. */
	return 1;
}

/* Tells that a text dropped on the window could not be read. */
void
cal_view_text_failed(
	struct cal_view *view,
	uint64_t now_us)
{
	/* The drag is over, and why nothing came of it. */
	view->text_over = 0;
	view_notice(view, "The text could not be read.", now_us);
}
