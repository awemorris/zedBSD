/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interface of files: the frame of the window (the sidebar,
 * the content panel, the preview) and what the pointer does on it.  The
 * navigation (back, forward, home, the path, the search field, the view
 * and the preview buttons) is in the window's titlebar, which the compositor
 * draws (ui-titlebar.c, titlebar.c).
 *
 * Each frame is drawn from the app's state, and while it is drawn every
 * clickable part records where it is (fm_ui_hit).  The pointer's input is
 * matched against the regions of the last frame, so a click lands on what
 * the user saw under the pointer.  The content panel is drawn by the view
 * of the place shown (ui-grid.c).
 */

#include "files.h"
#include "work.h"

#include "userland/desktop/typed-log.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <math.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The sidebar's places' ID among libkeiland's widgets (ui-widgets.c). */
#define UI_WIDGET_PLACE		1001U

/* The log's prefix, and the longest line written (a longer message is cut, the newline kept). */
#define UI_LOG_PREFIX		"ZFILES "
#define UI_LOG_LINE		1024U

/* The frame's measurements, in units: the tasks' place from the corner. */
#define UI_MARGIN		12

/* The margin round a region drawn again alone (its edge and shadow). */
#define UI_DAMAGE_MARGIN	6

/*
 * Sidebar width bounds and default, preview width, and minimum main content
 * width in logical window units.
 */
#define UI_SIDEBAR_MIN		180
#define UI_SIDEBAR_WIDTH	212
#define UI_SIDEBAR_MAX		360
#define UI_MAIN_LEAST		360
#define UI_PREVIEW_WIDTH	264
#define UI_SIDEBAR_ROW		30
#define UI_SIDEBAR_HEADER	30

/* The text sizes of the frame. */
#define UI_TEXT_SIDEBAR		14U
#define UI_TEXT_HEADER		11U

/* A second click this soon after the first on the same region is a double click, in milliseconds. */
#define UI_DOUBLE_CLICK_MS	400U

/* How long opening a folder waits for its listing before it goes on without it, in milliseconds. */
#define UI_READ_WAIT_MS		100U

/* The most items of the folder shown whose status one check reads, so that a check of a long folder stays short. */
#define UI_CHECK_ITEMS		128U

/* How long the loop sleeps at most while an operation's job is at work, in milliseconds, so that its progress is drawn. */
#define UI_TASK_WAIT_MS		150

/*
 * The gap between panels and their corner radius for the opaque look (index 0)
 * and the glass look (index 1).  Panels reach the window's outer edges so they
 * line up with the titlebar.
 */
static const struct pn_look ui_looks[2] = {
	{ 10, 16.0f },
	{ 8, 16.0f }
};

/*
 * The resizable sidebar pane: its settings key, side, and width bounds in
 * logical window units.
 */
static const struct pn_spec ui_pane_specs[1] = {
	{ "files.pane.places", PN_LEFT, UI_SIDEBAR_MIN, UI_SIDEBAR_MAX }
};

/*
 * What a listing that is being replaced keeps for the one after it: the
 * names of the selected items and of the cursor's (owned until the new
 * listing is put up).
 */
struct ui_kept {
	char **names;
	size_t count;
	char *cursor;
};



static void ui_layout(struct fm_app *app);
static void ui_draw_frame(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *part);
static int ui_damage_near(const struct kl_rect *first, const struct kl_rect *second);
static void ui_rect_union(struct kl_rect *into, const struct kl_rect *rect);
static void ui_draw_sidebar(struct fm_app *app, struct kl_canvas *canvas);
static int ui_place_current(struct fm_app *app, const struct fm_place *place);
static const char *ui_location_kind_name(unsigned kind);
static void ui_read(struct fm_app *app, struct fm_tab *tab, unsigned wait);
static int ui_read_take(struct fm_app *app, struct fm_tab *tab);
static void ui_read_part(struct fm_app *app, struct fm_tab *tab);
static void ui_put_up_names(struct fm_app *app, struct fm_tab *tab);
static void ui_keep(struct fm_tab *tab, struct ui_kept *kept);
static void ui_put_up(struct fm_app *app, struct fm_tab *tab, struct ui_kept *kept, int last);
static void ui_leave(struct fm_tab *tab);
static void ui_mark_cut(struct fm_tab *tab);
static int ui_start_take(struct fm_app *app, struct fm_tab *tab);
static void ui_select_paths(struct fm_app *app, struct fm_tab *tab);
static void ui_check_start(struct fm_app *app, struct fm_tab *tab);
static void ui_check_take(struct fm_app *app);
static int ui_waiting_stage(struct fm_app *app);
static uint64_t ui_listing_digest(const struct fm_tab *tab);
static uint64_t ui_digest_bytes(uint64_t digest, const void *bytes, size_t length);
static void ui_message_show(struct fm_app *app, const char *message);

/*
 * Sets up the file manager: the home folder, the sidebar, one tab showing
 * a start folder (the home dashboard when start is NULL).
 *
 * Returns 0, or ENOMEM.
 */
int
fm_app_init(
	struct fm_app *app,
	struct kl_text *text,
	const char *start)
{
	struct fm_location location;
	struct passwd *account;
	const char *home;
	char *comma;

	/* The defaults: icons by name, sidebar shown, preview hidden, hidden files hidden. */
	memset(app, 0, sizeof(*app));
	(void)pn_init(&app->panes, ui_pane_specs, 1U, UI_MAIN_LEAST, 0U);
	app->drag_wait_ms = -1;
	app->text = text;
	app->width = FM_WIDTH;
	app->height = FM_HEIGHT;
	app->view = FM_VIEW_ICONS;
	app->sort = FM_SORT_NAME;
	app->show_sidebar = 1;
	app->columns = FM_COLUMNS_DEFAULT;
	app->column_drag = -1;
	app->wall = time(NULL);
	app->hours = fm_home_hours(app->wall);
	app->focused = 1;
	app->dirty = 1;
	app->hover_index = -1;
	app->drawn_hover_index = -1;
	app->press_index = -1;
	app->drag_hit_index = -1;
	app->drag_place = -1;
	app->drop_part = -1;
	snprintf(app->wallpaper, sizeof(app->wallpaper), "%s", FM_WALLPAPER);
	app->click_index = -1;

	/* The list's column widths and the sidebar's chosen width kept from earlier runs. */
	fm_list_widths_load(app);
	pn_keep_load(&app->panes, "files");

	/* The user's account, for the name and the home folder. */
	account = getpwuid(getuid());
	if (account != NULL && account->pw_name != NULL)
		snprintf(app->user, sizeof(app->user), "%s", account->pw_name);

	/*
	 * The name the Home page greets: a person's display name, the first
	 * part of the GECOS field, as the login screen shows it.
	 * root's GECOS names its role ("System Administrator"), so root keeps
	 * its account name.
	 */
	if (account != NULL &&
	    account->pw_uid != 0 &&
	    account->pw_gecos != NULL &&
	    account->pw_gecos[0] != '\0' &&
	    account->pw_gecos[0] != ',') {
		snprintf(app->user, sizeof(app->user), "%s", account->pw_gecos);
		comma = strchr(app->user, ',');
		if (comma != NULL)
			*comma = '\0';
	}

	/* The home folder: HOME, else the account's, else the root. */
	home = getenv("HOME");
	if ((home == NULL || home[0] == '\0') && account != NULL)
		home = account->pw_dir;
	if (home == NULL || home[0] == '\0' || fm_path_copy(app->home, sizeof(app->home), home) != 0)
		(void)fm_path_copy(app->home, sizeof(app->home), "/");

	/* The threads that read folders, so that a folder slow to answer does not stop the window. */
	app->work = fm_work_open();
	if (app->work == NULL)
		return ENOMEM;

	/* The thread of the operations, apart from the readings, so that a long copy takes none of theirs. */
	app->operations = fm_work_open();
	if (app->operations == NULL)
		return ENOMEM;

	/* The cloud sync daemon watcher (non-blocking if absent). */
	(void)fm_cloud_begin(app);

	/* The sidebar. */
	fm_places_init(&app->places, app->home);

	/* The first tab. */
	app->tabs[0] = calloc(1, sizeof(*app->tabs[0]));
	if (app->tabs[0] == NULL)
		return ENOMEM;
	app->tabs[0]->cursor = -1;
	app->tabs[0]->anchor = -1;
	app->tab_count = 1;
	app->tab_index = 0;

	/* It shows the start folder, or Today (the dashboard Files starts on). */
	memset(&location, 0, sizeof(location));
	location.kind = FM_LOCATION_TODAY;
	(void)fm_path_copy(location.path, sizeof(location.path), app->home);
	if (start != NULL) {
		if (fm_path_copy(location.path, sizeof(location.path), start) != 0) {
			fm_ui_message(app, "Path is too long");
			(void)fm_path_copy(location.path, sizeof(location.path), app->home);
		} else {
			location.kind = FM_LOCATION_FOLDER;

			/*
			 * It may be a file, whose folder is meant then.  Its reading tells
			 * (ui_start_take), so that the window asks nothing of it here.
			 */
			if (location.path[0] == '/')
				app->starting = 1;
		}
	}

	/* The tab goes there. */
	fm_ui_go(app, &location);

	/* Succeeded: the app can draw its first frame. */
	return 0;
}

/*
 * Frees the tabs and their listings.
 */
void
fm_app_release(
	struct fm_app *app)
{
	int index;

	/*
	 * The operations, stopped, waited for and let go while the cloud drives
	 * are still known, then the widgets' input, the hero's pictures, the
	 * thumbnails and what the preview read.
	 */
	fm_actions_release(app);
	fm_work_close(app->operations);
	app->operations = NULL;
	fm_cloud_end(app);
	fm_extract_close(app);
	fm_widgets_release(app);
	if (app->hero_pending != 0)
		fm_picture_cancel(FM_PICTURE_HERO);
	app->hero_pending = 0;
	kl_image_release(&app->hero_source);
	kl_image_release(&app->hero);
	fm_thumb_release(app);
	fm_peek_release(&app->peek);
	fm_info_release(&app->info);

	/* The folders still to be counted, and the search for suggestions. */
	fm_count_forget(app);
	fm_location_unsuggest(app);

	/* Each tab's readings and listing, then the tab. */
	for (index = 0; index < app->tab_count; index++) {
		fm_ui_unread(app->tabs[index]);
		free(app->tabs[index]);
		app->tabs[index] = NULL;
	}

	/* No tab is left. */
	app->tab_count = 0;

	/* The threads end on their own; no job is left to wait for. */
	fm_work_close(app->work);
	app->work = NULL;
}

/*
 * Handles one input of the window.
 */
void
fm_ui_event(
	struct fm_app *app,
	const struct fm_event *event)
{
	/* The time of the input, which double clicks are measured by. */
	app->now = event->time;
	app->modifiers = event->modifiers;

	/* Each kind of input. */
	switch (event->type) {
	case FM_EVENT_MOTION:
		fm_widgets_input(app, event);
		fm_input_motion(app, event);
		break;
	case FM_EVENT_BUTTON:
		/* libkeiland's widgets see the press too (the field of the name being changed places its caret; elsewhere the change ends). */
		fm_widgets_input(app, event);
		fm_input_motion(app, event);
		fm_input_button(app, event);
		break;
	case FM_EVENT_AXIS:
		fm_input_scroll(app, event->scroll);
		break;
	case FM_EVENT_LEAVE:
		fm_widgets_input(app, event);
		fm_input_leave(app);
		fm_scrollbar_leave(app);
		break;
	case FM_EVENT_KEY:
		fm_input_key(app, event);
		break;
	case FM_EVENT_FOCUS:
		app->focused = event->focused;
		app->dirty = 1;

		/* Back in front, the menu's ways to open are read again (Settings may have changed them). */
		if (event->focused)
			app->menu_openers_path[0] = '\0';
		break;
	case FM_EVENT_ACTION:
		fm_ui_action(app, event->action);
		break;
	case FM_EVENT_DROP_ENTER:
	case FM_EVENT_DROP_MOTION:
	case FM_EVENT_DROP_LEAVE:
	case FM_EVENT_DROP:
	case FM_EVENT_DROP_PART:
	case FM_EVENT_DROP_ACTION:
	case FM_EVENT_DRAG_DONE:
		/* A drag and drop from the compositor (ui-drag.c). */
		fm_drop_event(app, event);
		break;
	case FM_EVENT_TEXT:
	case FM_EVENT_TEXT_DELETE:
	case FM_EVENT_PREEDIT:
		/* An input method's text, for the name being changed (rename.c). */
		(void)fm_rename_input(app, event);
		break;
	default:
		break;
	}
}

/*
 * Lets time pass: takes the readings and checks of folders that finished,
 * and checks every two seconds that the folder shown has not changed on
 * disk.
 */
void
fm_ui_tick(
	struct fm_app *app,
	uint64_t now)
{
	struct fm_tab *tab;
	struct fm_visit *visit;
	long hours;
	int made;
	int stale;
	int stage;
	int index;

	/* The time now, which the lists' dates and the messages are measured by. */
	app->now = now;
	app->wall = time(NULL);

	/* The tasks and the search move on. */
	fm_cloud_tick(app);
	(void)fm_actions_tick(app);
	(void)fm_extract_tick(app);
	fm_search_tick(app);

	/* The path's field suggests folders once its typing rests. */
	fm_location_tick(app);

	/* The thumbnails asked for are made, and shown in a new frame. */
	made = fm_thumb_tick(app);
	if (made != 0)
		app->dirty = 1;

	/* Quick Look's picture and the hero's, made without waiting, are shown when they are done. */
	made = fm_peek_tick(&app->peek);
	if (made != 0)
		app->dirty = 1;
	made = fm_home_tick(app);
	if (made != 0)
		app->dirty = 1;

	/* The information's checksum moves on. */
	fm_info_tick(app);

	/* A drag springs a folder open or scrolls at an edge. */
	(void)fm_drag_tick(app, now);

	/* A message that has run its time goes. */
	if (app->message[0] != '\0' && now >= app->message_until) {
		app->message[0] = '\0';
		app->dirty = 1;
	}

	/* The readings that finished, of every tab. */
	for (index = 0; index < app->tab_count; index++)
		(void)ui_read_take(app, app->tabs[index]);

	/* A reading begun before the first tick is timed from now. */
	for (index = 0; index < app->tab_count; index++) {
		if (app->tabs[index]->reading != NULL && app->tabs[index]->reading_since == 0U)
			app->tabs[index]->reading_since = now;
	}

	/* The check of the shown tab that finished. */
	ui_check_take(app);

	/* The item counts of its folders, asked by the drawing, move on. */
	made = fm_count_tick(app);
	if (made != 0)
		app->dirty = 1;

	/* The words about a folder slow to be listed appear at their times. */
	stage = ui_waiting_stage(app);
	if (stage != app->waited_stage) {
		app->waited_stage = stage;
		app->dirty = 1;
	}

	/* The desktop changes its folder as soon as it may (desktop-folder.c). */
	if (app->desktop)
		fm_desktop_folder_tick(app, 0);

	/* The tab shown, checked no more often than every two seconds. */
	tab = fm_ui_tab(app);
	if (now < tab->checked_at + 2000U)
		return;
	tab->checked_at = now;

	/* The user's directories' file is looked at as often; nothing is checked of a desktop folder waited for. */
	fm_desktop_folder_tick(app, 1);
	if (app->desktop && app->desk.waiting)
		return;

	/* Another day: the files' dates of today and yesterday are drawn from it. */
	hours = fm_home_hours(app->wall);
	if (hours != app->hours) {
		app->hours = hours;
		app->dirty = 1;
	}

	/* The Today page is gathered again when a folder of it changed, or its part of the day has passed. */
	visit = &tab->history[tab->history_index];
	if (visit->location.kind == FM_LOCATION_TODAY) {
		stale = fm_home_stale(app);
		if (stale != 0) {
			fm_home_gather(app);
			app->dirty = 1;
		}

		/* It has no items of its own. */
		return;
	}

	/* Otherwise only a folder is watched, away from the window's thread. */
	if (visit->location.kind == FM_LOCATION_FOLDER)
		ui_check_start(app, tab);
}

/*
 * Draws the window's frame onto a canvas of the window's size.
 */
void
fm_ui_draw(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	struct kl_rect parts[FM_DAMAGE_PARTS];
	struct kl_rect whole;
	struct kl_rect units;
	int part_count;
	int index;

	/*
	 * Only the damage is drawn when nothing else changed: every call
	 * draws, clipped to each part in turn, and the rest of the frame
	 * keeps the pixels of the last one.
	 */
	part_count = 0;
	if (app->dirty == 0)
		part_count = app->damage_pending;
	for (index = 0; index < part_count; index++)
		parts[index] = app->damage[index];
	app->damage_pending = 0;

	/* What the frame changes, for its showing: the box round the parts, or all of it. */
	app->frame_partial = 0;
	memset(&app->frame_part, 0, sizeof(app->frame_part));
	if (part_count > 0)
		app->frame_partial = 1;
	for (index = 0; index < part_count; index++)
		fm_ui_frame_part(app, &parts[index], 0);

	/* The parts themselves, which the frame is shown by. */
	app->frame_part_count = (unsigned)part_count;
	for (index = 0; index < part_count; index++)
		app->frame_parts[index] = parts[index];

	/* The frame is drawn with the region under the pointer now lit (fm_input_hover_settle). */
	app->drawn_hover_kind = app->hover_kind;
	app->drawn_hover_index = app->hover_index;
	app->hover_moved = 0;

	/* The panels' places at this size, in the canvas's units. */
	whole.x = 0;
	whole.y = 0;
	whole.width = canvas->width;
	whole.height = canvas->height;
	kl_canvas_logical(canvas, &whole, &units);
	app->width = units.width;
	app->height = units.height;
	ui_layout(app);

	/* The whole frame, or each part of it clipped to that part. */
	if (part_count == 0) {
		ui_draw_frame(app, canvas, NULL);
	} else {
		for (index = 0; index < part_count; index++)
			ui_draw_frame(app, canvas, &parts[index]);
	}

	/* The frame is up to date. */
	app->dirty = 0;
}

/*
 * Adds a region of the window, with UI_DAMAGE_MARGIN round it (an edge or
 * a shadow), to the part the next frame draws alone, and asks for that
 * frame.
 */
void
fm_ui_damage(
	struct fm_app *app,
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
	if (app->damage_pending == 0) {
		app->damage[0] = grown;
		app->damage_pending = 1;
		return;
	}

	/* Whether the region is near the first part. */
	near = ui_damage_near(&app->damage[0], &grown);

	/* A region near the first part widens it; one far from it is a part of its own, or widens the last part without room. */
	if (near != 0) {
		ui_rect_union(&app->damage[0], &grown);
	} else if (app->damage_pending < FM_DAMAGE_PARTS) {
		app->damage[app->damage_pending] = grown;
		app->damage_pending++;
	} else {
		ui_rect_union(&app->damage[FM_DAMAGE_PARTS - 1], &grown);
	}

	/* A single part is all there is. */
	if (app->damage_pending < 2)
		return;

	/* Two parts that have grown near each other become one. */
	near = ui_damage_near(&app->damage[0], &app->damage[1]);
	if (near != 0) {
		ui_rect_union(&app->damage[0], &app->damage[1]);
		app->damage_pending = 1;
	}
}

/*
 * Adds a rectangle, with a margin round it, to what a frame drawn by parts
 * changed: the box around them all.
 */
void
fm_ui_frame_part(
	struct fm_app *app,
	const struct kl_rect *rect,
	int margin)
{
	struct kl_rect grown;
	int right;
	int bottom;

	/* The rectangle and its margin; an empty one adds nothing. */
	if (rect->width <= 0 || rect->height <= 0)
		return;
	grown.x = rect->x - margin;
	grown.y = rect->y - margin;
	grown.width = rect->width + 2 * margin;
	grown.height = rect->height + 2 * margin;

	/* The first one is the part. */
	if (app->frame_part.width <= 0 || app->frame_part.height <= 0) {
		app->frame_part = grown;
		return;
	}

	/* Another widens it to hold both. */
	right = app->frame_part.x + app->frame_part.width;
	if (grown.x + grown.width > right)
		right = grown.x + grown.width;
	bottom = app->frame_part.y + app->frame_part.height;
	if (grown.y + grown.height > bottom)
		bottom = grown.y + grown.height;
	if (grown.x < app->frame_part.x)
		app->frame_part.x = grown.x;
	if (grown.y < app->frame_part.y)
		app->frame_part.y = grown.y;
	app->frame_part.width = right - app->frame_part.x;
	app->frame_part.height = bottom - app->frame_part.y;
}

/*
 * Turns a length or a place in a canvas's units into its pixels, at the
 * nearest pixel (where the canvas puts an edge), for a picture made at
 * the canvas's scale.
 */
int
fm_ui_pixels(
	const struct kl_canvas *canvas,
	int units)
{
	double pixels;

	/* At 100 % the units are the pixels. */
	if (canvas->scale == 0U || canvas->scale == KL_SCALE_BASE)
		return units;

	/* Reports the units times the scale, rounded to the nearest pixel. */
	pixels = (double)units * (double)canvas->scale / (double)KL_SCALE_BASE;
	return (int)floor(pixels + 0.5);
}

/*
 * Finds the rectangle of a region of the last frame by its kind and
 * index; returns 1 when it is there.
 */
int
fm_ui_hit_rect(
	const struct fm_app *app,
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
 * Lists the parts of the last frame that stand on the compositor's glass: the
 * sidebar, the content's card (with its tabs) and the preview, into up to
 * capacity panels.  Returns how many there are.
 */
size_t
fm_ui_panels(
	struct fm_app *app,
	struct fm_panel *panels,
	size_t capacity)
{
	const struct pn_look *look;
	const struct kl_rect *cards[3];
	size_t count;
	unsigned index;

	/* Selects the corner radius from the active look table. */
	look = &ui_looks[0];
	if (app->glass != 0)
		look = &ui_looks[1];

	/* The three cards of the layout, in the order they are drawn. */
	cards[0] = &app->layout.sidebar;
	cards[1] = &app->layout.card;
	cards[2] = &app->layout.preview;
	count = 0;

	/* Each card that is shown (a hidden one has no size). */
	for (index = 0; index < 3U; index++) {
		if (cards[index]->width <= 0 || cards[index]->height <= 0)
			continue;
		if (count == capacity)
			break;
		panels[count].rect = *cards[index];
		panels[count].radius = (int)look->radius;
		panels[count].kind = FM_PANEL_CARD;
		count++;
	}

	/* The cards. */
	return count;
}

/*
 * Records a clickable region of the frame being drawn.
 */
void
fm_ui_hit(
	struct fm_app *app,
	const struct kl_rect *rect,
	unsigned kind,
	int index)
{
	/* Regions past the table's size are not clickable (they do not happen in practice). */
	if (app->hit_count == FM_HITS)
		return;

	/* The region, after those drawn before it (the later wins where they overlap). */
	app->hits[app->hit_count].rect = *rect;
	app->hits[app->hit_count].kind = kind;
	app->hits[app->hit_count].index = index;
	app->hit_count++;
}

/*
 * Returns the tab shown.
 */
struct fm_tab *
fm_ui_tab(
	struct fm_app *app)
{
	/* The current tab. */
	return app->tabs[app->tab_index];
}

/*
 * Goes to a place in the tab shown: the history keeps where the tab was,
 * and anything forward of it is dropped (as a browser does).
 */
void
fm_ui_go(
	struct fm_app *app,
	const struct fm_location *location)
{
	struct fm_tab *tab;
	struct fm_visit *visit;
	int home_folder;
	int root_folder;
	int start_place;
	int index;
	int leaving;

	/* Paths waiting to be selected belong to a place being left. */
	tab = fm_ui_tab(app);
	leaving = 0;
	if (tab->history_count > 0 || app->tab_count > 1)
		leaving = 1;

	/* The first tab leaving the place it started on gives up taking it for a file. */
	if (tab->history_count > 0 && tab == app->tabs[0])
		app->starting = 0;

	/* The place a window starts on is kept among the recent folders once it is read, when it is a folder. */
	start_place = 0;
	if (app->starting != 0 && leaving == 0)
		start_place = 1;

	/* The place being left keeps its scroll and its cursor. */
	if (tab->history_count > 0)
		ui_leave(tab);

	/* A full history drops its oldest step. */
	index = tab->history_index + 1;
	if (tab->history_count == 0)
		index = 0;
	if (index == FM_HISTORY) {
		memmove(&tab->history[0], &tab->history[1], sizeof(tab->history[0]) * (FM_HISTORY - 1));
		index = FM_HISTORY - 1;
	}

	/* The new step, and nothing forward of it. */
	visit = &tab->history[index];
	memset(visit, 0, sizeof(*visit));
	visit->location = *location;
	tab->history_index = index;
	tab->history_count = index + 1;

	/* The folders being looked for to suggest belong to what was typed before. */
	fm_location_unsuggest(app);

	/* A folder opened is kept among the recent folders (the home folder and the root are not worth it). */
	home_folder = strcmp(location->path, app->home);
	root_folder = strcmp(location->path, "/");
	if (location->kind == FM_LOCATION_FOLDER && home_folder != 0 && root_folder != 0 && start_place == 0 && app->desktop == 0)
		fm_home_folder_opened(location->path);

	/* The place's items, from the top, with nothing selected. */
	tab->scroll = 0;
	fm_ui_unread(tab);
	if (leaving != 0)
		fm_ui_select_drop(app);
	fm_ui_reload(app, tab);
	fm_home_key_clear(app);
	app->focus = FM_FOCUS_CONTENT;
	app->band = 0;
	app->dirty = 1;
}

/*
 * Shows a short message in the status pill for a few seconds.
 */
void
fm_ui_message(
	struct fm_app *app,
	const char *message)
{
	/* The message on the status pill, and the log line the tests read. */
	ui_message_show(app, message);
	fm_log("MESSAGE %s", message);
}

/*
 * Shows a short message that quotes what the user typed at the {1} of a
 * pattern in the display language.  The pill shows the whole message; the log line says the
 * typed part only by its length unless it was asked for.
 */
void
fm_ui_message_typed(
	struct fm_app *app,
	const char *pattern,
	const char *typed)
{
	char message[FM_PATH_MAX + 64];
	char room[TYPED_LOG_ROOM];
	const char *said;

	/* The message on the status pill. */
	(void)kl_tr_format(message, sizeof(message), pattern, typed, (const char *)NULL);
	ui_message_show(app, message);

	/* The log line the tests read. */
	said = typed_log_text(room, typed);
	(void)kl_tr_format(message, sizeof(message), pattern, said, (const char *)NULL);
	fm_log("MESSAGE %s", message);
}

/*
 * Reports how long the main loop may sleep before the file manager has
 * work again: 0 while a thumbnail a free maker can take, an operation
 * without a job or a search is waiting to move on, a short while when a
 * search is about to start, a child makes a picture or an operation's job is
 * at work, and -1 when nothing waits (only input wakes it).
 */
int
fm_ui_wait(
	struct fm_app *app)
{
	const struct fm_tab *tab;
	struct fm_work *running;
	int busy;
	int free_maker;
	int done;
	int index;

	/*
	 * A finished reading, of any tab, or a finished check of the shown one
	 * waits to be taken: no sleep.  A check of a tab not shown is let go
	 * when the tab is left, so none is waited on here.
	 */
	for (index = 0; index < app->tab_count; index++) {
		if (app->tabs[index]->reading == NULL)
			continue;
		done = fm_work_wait(app->tabs[index]->reading, 0U);
		if (done != 0)
			return 0;
	}
	tab = app->tabs[app->tab_index];
	if (tab->check != NULL) {
		done = fm_work_wait(tab->check, 0U);
		if (done != 0)
			return 0;
	}

	/* The folders found for the path's field wait to be shown: no sleep. */
	if (app->suggesting != NULL) {
		done = fm_work_wait(app->suggesting, 0U);
		if (done != 0)
			return 0;
	}

	/* Item counts that finished wait to be taken, and folders asked about to be counted: no sleep. */
	if (tab->counting != NULL) {
		done = fm_work_wait(tab->counting, 0U);
		if (done != 0)
			return 0;
	} else if (app->count_wanted_count != 0U) {
		return 0;
	}

	/*
	 * A thumbnail asked for that a free maker can take: no sleep.  With
	 * every maker at work, a job looking at a file wakes the loop when it
	 * ends, and the children are looked at below, every little while, until
	 * one ends and takes the next.
	 */
	free_maker = fm_thumb_maker_free();
	if (app->thumb_wanted[0][0] != '\0' && free_maker != 0)
		return 0;

	/* A thumbnail's child running, or a picture's: looked at again soon. */
	busy = fm_thumb_busy();
	if (busy != 0)
		return 20;
	busy = fm_picture_busy();
	if (busy != 0)
		return 20;

	/* A look at names that ended waits to be taken, unless another question is open (then its answer comes first). */
	if (app->collision_look != NULL && app->dialog == FM_DIALOG_NONE) {
		done = fm_work_wait(app->collision_look, 0U);
		if (done != 0)
			return 0;
	}

	/* The first task looked at; one still waiting is looked at as soon as no task is held. */
	for (index = 0; index < app->task_count; index++) {
		if (app->tasks[index]->unlooked == 0)
			break;
		if (app->collision_task == NULL)
			return 0;
	}

	/*
	 * A task without a job goes on at once, and so does the end of one with a
	 * job; a job still at work wakes the loop, which is looked at again a
	 * little later at the latest (below).
	 */
	running = NULL;
	if (index < app->task_count) {
		running = app->tasks[index]->work;
		if (running == NULL)
			return 0;
		done = fm_work_wait(running, 0U);
		if (done != 0)
			return 0;
	}

	/* The program extracting an archive: looked at again soon. */
	if (app->extract.process != NULL)
		return 20;
	if (app->search.active != 0)
		return 0;
	if (app->info_open != 0 && app->info.checksum_state == FM_CHECKSUM_RUNNING)
		return 0;
	if (app->info_open != 0 && app->info.size_state == FM_SIZE_RUNNING)
		return 0;

	/* A search typed a moment ago starts soon. */
	if (app->search_typed_at != 0U)
		return 20;

	/* The path's field typed in a moment ago suggests folders soon. */
	if (app->location_typed_at != 0U)
		return 50;

	/* A drag waits for a folder to spring open, or scrolls at an edge. */
	if (app->drag_wait_ms >= 0 && (app->drag != 0 || app->drop_active != 0)) {
		if (running != NULL && app->drag_wait_ms > UI_TASK_WAIT_MS)
			return UI_TASK_WAIT_MS;
		return app->drag_wait_ms;
	}

	/* A new removable device blinks: frames soon. */
	busy = fm_devices_blinking(app);
	if (busy != 0) {
		app->dirty = 1;
		return 33;
	}

	/* The overlay scroll bar waits to fade, or fades: a frame soon. */
	busy = fm_scrollbar_busy(app);
	if (busy != 0) {
		app->dirty = 1;
		return 16;
	}

	/* A task's job is at work: its progress is drawn now and then. */
	if (running != NULL)
		return UI_TASK_WAIT_MS;

	/* Nothing waits. */
	return -1;
}

/*
 * Reports how long the main loop may sleep before fm_ui_tick has timed
 * work, in milliseconds: the message shown runs out, the words about a
 * folder slow to be listed are due, or the folder shown
 * (or the folders on the Today page) is checked for changes, every two
 * seconds.  Returns -1 when neither is due (only input and the file
 * manager's work wake the loop).
 */
int
fm_ui_due(
	struct fm_app *app,
	uint64_t now)
{
	const struct fm_visit *visit;
	struct fm_tab *tab;
	uint64_t earliest;
	uint64_t check;
	int cloud_wait;

	/* Nothing timed yet. */
	earliest = UINT64_MAX;

	/* The message shown, until it runs out. */
	if (app->message[0] != '\0')
		earliest = app->message_until;

	/* Cloud marks retry and FRONT keepalive timers. */
	cloud_wait = fm_cloud_due(app, now);
	if (cloud_wait >= 0) {
		check = now + (uint64_t)cloud_wait;
		if (check < earliest)
			earliest = check;
	}

	/* The desktop's folder waited for: its words, its card and the turns of its mark. */
	check = fm_desktop_folder_due(app);
	if (check < earliest)
		earliest = check;

	/* The words of a folder not listed yet, at their two times, until the frame for them was asked for. */
	tab = fm_ui_tab(app);
	if (tab->reading != NULL && tab->listed == 0 && tab->named == 0 && tab->reading_since != 0U) {
		check = tab->reading_since + FM_LOADING_MS;
		if (app->waited_stage < 1 && check < earliest)
			earliest = check;
		check = tab->reading_since + FM_WAITING_MS;
		if (app->waited_stage < 2 && check < earliest)
			earliest = check;
	}

	/* The folder shown, or Today's folders, checked two seconds after the last check. */
	visit = &tab->history[tab->history_index];
	if (visit->location.kind == FM_LOCATION_FOLDER ||
	    visit->location.kind == FM_LOCATION_TODAY) {
		check = tab->checked_at + 2000U;
		if (check < earliest)
			earliest = check;
	}

	/* Nothing timed. */
	if (earliest == UINT64_MAX)
		return -1;

	/* Due already. */
	if (earliest <= now)
		return 0;

	/* Reports the wait, at most a minute (the loop works it out again when it wakes). */
	if (earliest - now > 60000U)
		return 60000;
	return (int)(earliest - now);
}

/*
 * Writes one line of the file manager's log on standard error: "ZFILES "
 * and the message.  The tests wait for these lines.
 *
 * The line is made whole and written with one write: standard error is
 * unbuffered, and the desktop's Files and a Files window share the
 * session's log, so a line written in three pieces was cut by the other
 * program's line if written in separate calls.
 */
void
fm_log(
	const char *format,
	...)
{
	char line[UI_LOG_LINE];
	va_list arguments;
	size_t prefix;
	size_t used;
	ssize_t written;
	int length;

	/* The prefix. */
	prefix = sizeof(UI_LOG_PREFIX) - 1U;
	memcpy(line, UI_LOG_PREFIX, prefix);

	/* The message after it, with room kept for the newline. */
	va_start(arguments, format);
	length = vsnprintf(line + prefix, sizeof(line) - prefix - 1U, format, arguments);
	va_end(arguments);

	/* A message that could not be formatted is left out; a long one is cut. */
	used = prefix;
	if (length > 0) {
		used += (size_t)length;
		if (used > sizeof(line) - 2U)
			used = sizeof(line) - 2U;
	}

	/* The end of the line. */
	line[used] = '\n';
	used++;

	/* One write, so that another program's line cannot cut it. */
	fflush(stderr);
	written = write(STDERR_FILENO, line, used);
	(void)written;
}

/*
 * Fills the parts of the path shown in the titlebar and returns how many there are.
 */
int
fm_ui_crumbs(
	struct fm_app *app,
	struct fm_crumb *crumbs,
	int capacity)
{
	struct fm_tab *tab;
	const struct fm_location *location;
	const char *path;
	const char *part;
	const char *end;
	const char *usual;
	size_t home_length;
	size_t length;
	size_t done;
	int prefix;
	int count;
	int inside;

	/* A place that is not a folder is a single part. */
	tab = fm_ui_tab(app);
	location = &tab->history[tab->history_index].location;
	if (location->kind != FM_LOCATION_FOLDER) {
		snprintf(crumbs[0].label, sizeof(crumbs[0].label), "%s", kl_tr(fm_location_name(location, app->home)));
		crumbs[0].location = *location;
		return 1;
	}

	/* A folder under the home folder starts from Home, any other from Computer. */
	path = location->path;
	home_length = strlen(app->home);
	inside = 0;
	prefix = strncmp(path, app->home, home_length);
	if (prefix == 0 &&
	    home_length > 1U &&
	    (path[home_length] == '/' ||
	     path[home_length] == '\0'))
		inside = 1;
	count = 1;
	crumbs[0].location.kind = FM_LOCATION_FOLDER;
	if (inside != 0) {
		snprintf(crumbs[0].label, sizeof(crumbs[0].label), "%s", kl_tr("Home"));
		snprintf(crumbs[0].location.path, sizeof(crumbs[0].location.path), "%s", app->home);
		done = home_length;
	} else {
		snprintf(crumbs[0].label, sizeof(crumbs[0].label), "%s", kl_tr("Computer"));
		snprintf(crumbs[0].location.path, sizeof(crumbs[0].location.path), "/");
		done = 0;
	}

	/* Each further part of the path, leading to the path up to it. */
	part = path + done;
	while (*part != '\0' && count < capacity) {
		/* Slashes between parts. */
		while (*part == '/')
			part++;
		if (*part == '\0')
			break;

		/* The part runs to the next slash. */
		end = strchr(part, '/');
		if (end == NULL)
			end = part + strlen(part);
		length = (size_t)(end - part);

		/* Its label and the path up to it. */
		if (length >= sizeof(crumbs[count].label))
			length = sizeof(crumbs[count].label) - 1U;
		memcpy(crumbs[count].label, part, length);
		crumbs[count].label[length] = '\0';
		crumbs[count].location.kind = FM_LOCATION_FOLDER;
		length = (size_t)(end - path);
		if (length >= sizeof(crumbs[count].location.path))
			length = sizeof(crumbs[count].location.path) - 1U;
		memcpy(crumbs[count].location.path, path, length);
		crumbs[count].location.path[length] = '\0';

		/* A usual folder of the home folder has the name the sidebar gives it. */
		usual = fm_places_usual(crumbs[count].location.path, app->home);
		if (usual != NULL)
			snprintf(crumbs[count].label, sizeof(crumbs[count].label), "%s", kl_tr(usual));
		count++;
		part = end;
	}

	/* Reports how many parts there are. */
	return count;
}

/*
 * Reads the items of the place a tab shows, sorted, and logs the place.
 *
 * The items selected before (and the cursor) stay selected when they are
 * still there, so a folder read again after a change keeps its selection;
 * a place come back to by the history gets its cursor back.
 */
void
fm_ui_reload(
	struct fm_app *app,
	struct fm_tab *tab)
{
	const struct fm_location *location;
	struct ui_kept kept;
	unsigned wait;

	/* The place shown; a search under way ends when another place is read. */
	location = &tab->history[tab->history_index].location;
	if (location->kind != FM_LOCATION_SEARCH)
		fm_search_stop(&app->search);
	tab->checked_at = app->now;

	/*
	 * A folder is read away from the window's thread: its old items stay
	 * until the new ones are there, the cut ones marked already.  One found
	 * slow before is not waited for again.
	 */
	if (location->kind == FM_LOCATION_FOLDER) {
		ui_mark_cut(tab);
		wait = UI_READ_WAIT_MS;
		if (tab->slow != 0)
			wait = 0U;
		ui_read(app, tab, wait);
		return;
	}

	/* The names of the selected items and of the cursor's, taken from the old listing. */
	ui_keep(tab, &kept);

	/* The trash's items, or the items of a place that is not one folder. */
	fm_dir_free(&tab->listing);
	if (location->kind == FM_LOCATION_TRASH) {
		(void)fm_dir_read_trash(&tab->listing);
	} else if (location->kind == FM_LOCATION_TODAY) {
		fm_home_gather(app);
	} else {
		fm_search_load(app, tab);
	}

	/* The new listing shown. */
	ui_put_up(app, tab, &kept, 1);
}

/*
 * Gives up what a tab reads and empties its listing, before the tab goes
 * elsewhere or closes.
 */
void
fm_ui_unread(
	struct fm_tab *tab)
{
	/* The jobs are let go without waiting; a result that comes later has nowhere to go. */
	fm_work_drop(tab->reading);
	tab->reading = NULL;
	fm_work_drop(tab->check);
	tab->check = NULL;
	fm_work_drop(tab->counting);
	tab->counting = NULL;

	/* Nothing is read, listed or waiting to open, and no item has the cursor. */
	tab->reading_again = 0;
	tab->slow = 0;
	tab->listed = 0;
	tab->named = 0;
	tab->open_listed = 0;
	tab->reading_since = 0U;
	tab->cursor = -1;
	tab->anchor = -1;

	/* The items go. */
	fm_dir_free(&tab->listing);
}

/*
 * Drops the paths to select once a folder is read.
 */
void
fm_ui_select_drop(
	struct fm_app *app)
{
	/* The paths and the table of them. */
	fm_paths_free(app->select_paths, app->select_count);
	app->select_paths = NULL;
	app->select_count = 0;
}

/*
 * Tells how long the shown place has kept the user waiting for its first
 * listing, in milliseconds; 0 when it does not.
 */
uint64_t
fm_ui_waited(
	struct fm_app *app)
{
	const struct fm_tab *tab;

	/* Only a place showing none of its items yet, with a reading timed. */
	tab = fm_ui_tab(app);
	if (tab->reading == NULL || tab->listed != 0 || tab->named != 0 || tab->reading_since == 0U)
		return 0U;

	/* A clock behind the reading's beginning has waited for nothing. */
	if (app->now < tab->reading_since)
		return 0U;

	/* Reports the wait. */
	return app->now - tab->reading_since;
}

/*
 * Goes one step back in the tab's history.
 */
void
fm_ui_back(
	struct fm_app *app)
{
	struct fm_tab *tab;

	/* The first step has nothing behind it. */
	tab = fm_ui_tab(app);
	if (tab->history_index == 0)
		return;

	/* The step before, at the scroll it was left with, without Today's ring. */
	fm_location_unsuggest(app);
	fm_home_key_clear(app);
	ui_leave(tab);
	tab->history_index--;
	fm_ui_unread(tab);
	fm_ui_select_drop(app);
	fm_ui_reload(app, tab);
	app->dirty = 1;
}

/*
 * Goes one step forward in the tab's history.
 */
void
fm_ui_forward(
	struct fm_app *app)
{
	struct fm_tab *tab;

	/* The last step has nothing after it. */
	tab = fm_ui_tab(app);
	if (tab->history_index + 1 >= tab->history_count)
		return;

	/* The step after, at the scroll it was left with, without Today's ring. */
	fm_location_unsuggest(app);
	fm_home_key_clear(app);
	ui_leave(tab);
	tab->history_index++;
	fm_ui_unread(tab);
	fm_ui_select_drop(app);
	fm_ui_reload(app, tab);
	app->dirty = 1;
}

/*
 * Opens an item of the listing: a folder in the tab, a file with its
 * default application.
 */
void
fm_ui_open(
	struct fm_app *app,
	int index)
{
	struct fm_location location;
	struct fm_tab *tab;
	struct fm_entry *entry;

	/* The item. */
	tab = fm_ui_tab(app);
	if (index < 0 || (size_t)index >= tab->listing.count)
		return;
	entry = &tab->listing.entries[index];

	/* A folder opens in this tab. */
	if (entry->folder != 0) {
		memset(&location, 0, sizeof(location));
		location.kind = FM_LOCATION_FOLDER;
		if (fm_path_copy(location.path, sizeof(location.path), entry->path) != 0) {
			fm_ui_message(app, "Path is too long");
			return;
		}
		fm_ui_go(app, &location);
		return;
	}

	/* A file still being asked about opens once it is listed: what opens it depends on its kind. */
	if (entry->known == 0 && tab->reading != NULL) {
		fm_select_only(tab, index);
		tab->open_listed = 1;
		app->dirty = 1;
		return;
	}

	/* A file opens with its default way. */
	fm_open_entry(app, index, -1);
}

/* Places the sidebar, the content and the preview for the window's size. */
static void
ui_layout(
	struct fm_app *app)
{
	const struct pn_look *look;
	struct fm_layout *layout;
	int normal[1];
	unsigned shown;
	int pane_room;
	int sidebar_width;
	int margin;
	int gap;
	int top;
	int left;
	int right;
	int row;

	/* Selects the gap between panels from the active look (opaque or glass). */
	look = &ui_looks[0];
	if (app->glass != 0)
		look = &ui_looks[1];
	margin = 0;
	gap = look->gap;

	/* Computes the sidebar's width within the room left after any preview pane. */
	pane_room = app->width;
	if (app->show_preview != 0)
		pane_room -= UI_PREVIEW_WIDTH + gap;
	normal[0] = UI_SIDEBAR_WIDTH;
	shown = 0U;
	if (app->show_sidebar != 0)
		shown = 1U;
	pn_layout(&app->panes, pane_room, gap, normal, shown);

	/* The panels start at the top margin (the titlebar is the compositor's, above the window). */
	layout = &app->layout;
	top = margin;
	left = margin;
	right = app->width - margin;

	/* The sidebar on the left, when shown. */
	memset(&layout->sidebar, 0, sizeof(layout->sidebar));
	if (app->show_sidebar != 0) {
		sidebar_width = pn_width(&app->panes, 0U);
		layout->sidebar.x = left;
		layout->sidebar.y = top;
		layout->sidebar.width = sidebar_width;
		layout->sidebar.height = app->height - top - margin;
		left += sidebar_width + gap;
	}

	/* The preview on the right, when shown. */
	memset(&layout->preview, 0, sizeof(layout->preview));
	if (app->show_preview != 0) {
		layout->preview.width = UI_PREVIEW_WIDTH;
		layout->preview.x = right - UI_PREVIEW_WIDTH;
		layout->preview.y = top;
		layout->preview.height = app->height - top - margin;
		right -= UI_PREVIEW_WIDTH + gap;
	}

	/* The content's card between the sidebar and the preview. */
	layout->card.x = left;
	layout->card.y = top;
	layout->card.width = right - left;
	layout->card.height = app->height - top - margin;

	/* The content in the card, under the row of tabs while the window has two tabs or more (ui-tabs.c). */
	layout->content = layout->card;
	row = fm_tabs_layout(app, top, left, right);
	layout->content.y += row;
	layout->content.height -= row;
}

/* Draws the sidebar: Favorites, Devices, Cloud, Servers and Locations, the place shown lit. */
static void
ui_draw_sidebar(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	static const char *const titles[] = { "Favorites", "Locations", "Devices", "Cloud", "Servers" };
	const struct fm_device *device;
	const char *title;
	struct kl_style style;
	struct kl_rect eject;
	float bright;
	const struct kl_rect *panel;
	const struct fm_place *place;
	struct kl_rect row;
	struct kl_rect remove;
	enum kl_icon place_icon;
	kl_color cloud_ink;
	const char *place_label;
	unsigned section;
	unsigned flags;
	int current;
	int removable;
	int hovered;
	int mounted_server;
	int badge_x;
	int index;
	int y;

	/* The panel: libkeiland's sidebar panel (a light veil on glass, else with a bright edge). */
	fm_style(app, canvas, &style);
	panel = &app->layout.sidebar;
	kl_panel(&style, panel, 1);

	/* The rows stay inside the panel. */
	kl_canvas_clip_push(canvas, panel);

	/* Each place under its section's title, the list scrolled when it is taller than the panel. */
	section = FM_PLACES;
	y = panel->y + 8 - app->sidebar_scroll;
	for (index = 0; index < app->places.count; index++) {
		place = &app->places.items[index];

		/* A new section starts with its title. */
		if (place->section != section) {
			section = place->section;
			if (index > 0)
				y += 8;
			title = kl_tr(titles[section]);
			(void)kl_sidebar_section(&style, panel->x + 8, y, panel->width - 16, title);
			row.x = panel->x + 8;
			row.y = y;
			row.width = panel->width - 16;
			row.height = UI_SIDEBAR_HEADER;
			fm_ui_hit(app, &row, FM_HIT_SECTION, (int)section);
			y += UI_SIDEBAR_HEADER;
		}

		/* The row's place, the place shown, and its device. */
		row.x = panel->x + 8;
		row.y = y;
		row.width = panel->width - 16;
		row.height = UI_SIDEBAR_ROW;
		current = ui_place_current(app, place);
		device = NULL;
		if (place->device > 0 && place->device <= app->places.device_count)
			device = &app->places.devices[place->device - 1];

		/* A new removable device blinks: its row lit and dimmed three times. */
		bright = 1.0f;
		if (device != NULL)
			bright = fm_devices_blink(app, device);
		if (bright < 1.0f)
			kl_canvas_round(canvas, (float)row.x, (float)row.y, (float)row.width, (float)row.height, 9.0f, KL_RGBA(FM_COLOR_ACCENT, (uint32_t)((1.0f - bright) * 110.0f)));

		/* libkeiland's place: faint when it is not there, quiet for a device not mounted until a double click mounts it, a cloud folder offline or a server not mounted. */
		flags = 0U;
		if (device != NULL && !device->mounted)
			flags = KL_PLACE_QUIET;
		if (place->quiet != 0)
			flags = KL_PLACE_QUIET;
		if (place->missing != 0 && place->server == 0)
			flags = KL_PLACE_FAINT;
		place_icon = (enum kl_icon)place->icon;
		place_label = kl_tr(place->label);
		if (place->cloud != 0) {
			place_icon = (enum kl_icon)1000;
			place_label = place->label;
		}

		/* A server is called by the name the user gave it. */
		if (place->server != 0)
			place_label = place->label;

		/* The row itself. */
		(void)kl_sidebar_place(app->ui, &style, UI_WIDGET_PLACE, (uint32_t)index, &row, place_icon, place_label, current, flags);
		if (place->cloud != 0) {
			cloud_ink = style.theme->text;
			if (current != 0)
				cloud_ink = style.theme->accent_text;
			fm_cloud_draw_icon(canvas, (float)row.x + 8.0f, (float)row.y + ((float)row.height - 18.0f) * 0.5f, 18.0f, cloud_ink);
		}

		/* A mounted server has an eject button where a device has it. */
		mounted_server = 0;
		if (place->server != 0 && place->missing == 0)
			mounted_server = 1;

		/* The state of a cloud folder or a server, at the right, left of a server's button. */
		badge_x = row.x + row.width - 24;
		if (mounted_server != 0)
			badge_x -= 24;
		if (place->mark != FM_CLOUD_NONE)
			fm_cloud_draw_badge(canvas, (float)badge_x, (float)row.y + ((float)row.height - 16.0f) * 0.5f, 16.0f, place->mark);

		/* A press on the row goes to its place. */
		fm_ui_hit(app, &row, FM_HIT_PLACE, index);

		/* A favorite folder under the pointer offers a small button that takes it off the sidebar. */
		removable = 0;
		removable = fm_place_is_favorite_folder(place);
		hovered = 0;
		if (app->hover_kind == FM_HIT_PLACE && app->hover_index == index)
			hovered = 1;
		if (app->hover_kind == FM_HIT_BUTTON && app->hover_index == FM_BUTTON_REMOVE_PLACE + index)
			hovered = 1;
		if (removable != 0 && hovered != 0) {
			remove.x = row.x + row.width - 26;
			remove.y = row.y + 5;
			remove.width = 20;
			remove.height = 20;
			fm_icon_button(app, canvas, FM_WIDGET_ICON, FM_BUTTON_REMOVE_PLACE + index, &remove, KL_ICON_CLOSE, 14, KL_BUTTON_ROUND | KL_BUTTON_QUIET);
			fm_ui_hit(app, &remove, FM_HIT_BUTTON, FM_BUTTON_REMOVE_PLACE + index);
		}

		/* A device's row is logged once after the list changed (the tests click it). */
		if (device != NULL && !app->device_rows_logged)
			fm_log("DEVICE row id=%s x=%d y=%d width=%d height=%d", device->id, row.x, row.y, row.width, row.height);

		/* A mounted device or server has an eject button at its right. */
		if ((device != NULL && device->mounted) || mounted_server != 0) {
			eject.x = row.x + row.width - 26;
			eject.y = row.y + 5;
			eject.width = 20;
			eject.height = 20;
			fm_icon_button(app, canvas, FM_WIDGET_ICON, FM_BUTTON_EJECT_PLACE + index, &eject, KL_ICON_EJECT, 20, KL_BUTTON_ROUND | KL_BUTTON_QUIET);
			fm_ui_hit(app, &eject, FM_HIT_BUTTON, FM_BUTTON_EJECT_PLACE + index);
		}

		/* The next row. */
		y += UI_SIDEBAR_ROW;
	}

	/* The devices' rows are logged. */
	app->device_rows_logged = 1;

	/* How tall the list is, which the scrolling is kept within. */
	app->layout.sidebar_height = y + app->sidebar_scroll - panel->y + 8;

	/* The panel's clip ends. */
	kl_canvas_clip_pop(canvas);
}

/* Tells whether a sidebar place is the place shown. */
static int
ui_place_current(
	struct fm_app *app,
	const struct fm_place *place)
{
	const struct fm_location *location;
	struct fm_tab *tab;
	int match;

	/* The place shown. */
	tab = fm_ui_tab(app);
	location = &tab->history[tab->history_index].location;

	/* Places of other kinds differ. */
	if (location->kind != place->location.kind)
		return 0;

	/* Today and the recent files are one place each. */
	if (location->kind == FM_LOCATION_TODAY || location->kind == FM_LOCATION_RECENTS || location->kind == FM_LOCATION_TRASH)
		return 1;

	/* Others are the same place when their paths are. */
	match = strcmp(location->path, place->location.path);
	if (match != 0)
		return 0;

	/* The same place. */
	return 1;
}

/* Names a kind of place for the log. */
static const char *
ui_location_kind_name(
	unsigned kind)
{
	/* Each kind's word. */
	switch (kind) {
	case FM_LOCATION_TODAY:
		return "today";
	case FM_LOCATION_FOLDER:
		return "folder";
	case FM_LOCATION_RECENTS:
		return "recents";
	case FM_LOCATION_TRASH:
		return "trash";
	case FM_LOCATION_SEARCH:
		return "search";
	default:
		break;
	}

	/* A kind this program does not know. */
	return "unknown";
}

/*
 * Starts reading the folder a tab shows, or has it read once more after the
 * reading under way, and waits at most wait milliseconds for it: a folder
 * that answers soon is shown at once, as though it were read here.
 */
static void
ui_read(
	struct fm_app *app,
	struct fm_tab *tab,
	unsigned wait)
{
	const struct fm_location *location;
	struct ui_kept kept;
	int opened;
	int done;

	/* The folder of the tab's place. */
	location = &tab->history[tab->history_index].location;

	/* A reading under way is followed by one more; otherwise one begins, and a check under way is of no use any more. */
	if (tab->reading != NULL) {
		tab->reading_again = 1;
	} else {
		fm_work_drop(tab->check);
		tab->check = NULL;
		tab->reading_since = app->now;
		tab->reading = fm_read_start(app->work, location->path, app->show_hidden);
	}

	/* A reading that could not be started says so, where there is no listing to keep. */
	if (tab->reading == NULL) {
		if (tab->listed == 0) {
			ui_keep(tab, &kept);
			fm_dir_free(&tab->listing);
			tab->listing.error = ENOMEM;
			ui_put_up(app, tab, &kept, 1);
		}
		return;
	}

	/* Waits for it a little; one that takes longer is a slow folder. */
	while (wait != 0U && tab->reading != NULL) {
		done = fm_work_wait(tab->reading, wait);
		if (done == 0) {
			tab->slow = 1;
			fm_log("READING path=%s", location->path);
			ui_read_part(app, tab);
			break;
		}

		/* The tab may have gone elsewhere with the listing, and then nothing more is waited for. */
		opened = ui_read_take(app, tab);
		if (opened != 0)
			break;
	}
}

/*
 * Takes a tab's reading if it finished, and shows its listing.  Returns 1
 * when the item with the cursor was then opened, which may have taken the
 * tab elsewhere; 0 otherwise.
 */
static int
ui_read_take(
	struct fm_app *app,
	struct fm_tab *tab)
{
	struct ui_kept kept;
	uint64_t before;
	uint64_t after;
	size_t index;
	int again;
	int start;
	int first;
	int last;
	int file;
	int done;

	/* Only a reading that finished is taken whole; one under way may have names and figures to show. */
	if (tab->reading == NULL)
		return 0;
	done = fm_work_wait(tab->reading, 0U);
	if (done == 0) {
		ui_read_part(app, tab);
		return 0;
	}

	/* Whether it is to be read once more, and whether this is the first listing of the place. */
	again = tab->reading_again;
	tab->reading_again = 0;
	first = 0;
	if (tab->listed == 0)
		first = 1;
	before = ui_listing_digest(tab);

	/* Whether this is the first reading of the place a window was started on. */
	start = 0;
	if (app->starting != 0 && tab == app->tabs[0] && tab->history_count == 1) {
		start = 1;
		app->starting = 0;
	}

	/* A folder that answered soon is waited for again next time; an event's reading may begin after the loop's time. */
	if (app->now < tab->reading_since || app->now - tab->reading_since <= UI_READ_WAIT_MS)
		tab->slow = 0;

	/* The selection of the listing shown now is kept over to the new one. */
	ui_keep(tab, &kept);
	fm_dir_free(&tab->listing);
	fm_read_take(tab->reading, &tab->listing);
	fm_work_drop(tab->reading);
	tab->reading = NULL;
	fm_work_drop(tab->check);
	tab->check = NULL;

	/* A window started on a file shows the file's folder instead, which is read now. */
	if (start != 0) {
		file = ui_start_take(app, tab);
		if (file != 0) {
			/* Nothing was listed, so no names kept are needed. */
			for (index = 0; index < kept.count; index++)
				free(kept.names[index]);
			free(kept.names);
			free(kept.cursor);
			return 0;
		}
	}

	/* The paths to select wait for the last reading of the tab shown. */
	last = 0;
	if (again == 0 && tab == fm_ui_tab(app))
		last = 1;
	ui_put_up(app, tab, &kept, last);

	/* A new frame only when what the list shows differs, or the place shows its items for the first time. */
	after = ui_listing_digest(tab);
	if (first != 0 || after != before)
		app->dirty = 1;

	/* Another reading was asked for meanwhile. */
	if (again != 0) {
		ui_read(app, tab, 0U);
		return 0;
	}

	/* The item with the cursor opens now that it is listed, in the tab shown, unless the user gave the selection up. */
	if (tab->open_listed == 0)
		return 0;
	tab->open_listed = 0;
	if (tab != fm_ui_tab(app) || tab->cursor < 0)
		return 0;
	if (tab->listing.entries[tab->cursor].selected == 0)
		return 0;
	fm_ui_open(app, tab->cursor);

	/* Succeeded: the item was opened. */
	return 1;
}

/*
 * Shows what a reading under way has so far, in a window not listed yet: the
 * names once, then the figures of the items as they come.  The desktop waits
 * for the whole listing, which its places are worked out from.
 */
static void
ui_read_part(
	struct fm_app *app,
	struct fm_tab *tab)
{
	struct fm_listing names;
	size_t changed;
	int taken;

	/* The desktop shows nothing part way. */
	if (app->desktop != 0)
		return;

	/* The names, once, in a tab that shows none of the place yet. */
	if (tab->listed == 0 && tab->named == 0) {
		memset(&names, 0, sizeof(names));
		taken = fm_read_names(tab->reading, &names);
		if (taken != 0) {
			fm_dir_free(&tab->listing);
			tab->listing = names;
			ui_put_up_names(app, tab);
		}
	}

	/* The figures that came since. */
	if (tab->named != 0) {
		changed = fm_read_figures(tab->reading, &tab->listing);
		if (changed != 0U)
			app->dirty = 1;
	}
}

/* Shows the names of a reading under way, in the names' order, with the scroll and cursor the place was left with. */
static void
ui_put_up_names(
	struct fm_app *app,
	struct fm_tab *tab)
{
	struct fm_visit *visit;
	int found;

	/* The names' order, which stays until every figure is there. */
	visit = &tab->history[tab->history_index];
	fm_dir_sort(&tab->listing, FM_SORT_NAME, 0);
	ui_mark_cut(tab);

	/* Where the place was left. */
	tab->scroll = visit->scroll;
	tab->cursor = -1;
	tab->anchor = -1;
	if (visit->cursor[0] != '\0') {
		found = fm_select_find(tab, visit->cursor);
		fm_select_only(tab, found);
	}

	/* The names are on the screen from the next frame. */
	tab->named = 1;
	app->dirty = 1;
}

/* Takes the names of the selected items and of the cursor's out of a tab's listing, which is about to be replaced. */
static void
ui_keep(
	struct fm_tab *tab,
	struct ui_kept *kept)
{
	size_t index;

	/* Nothing kept yet, and room for as many names as there are items. */
	memset(kept, 0, sizeof(*kept));

	/* The cursor's name, copied first: the item may be selected too, and its name taken below. */
	if (tab->cursor >= 0 &&
	    (size_t)tab->cursor < tab->listing.count &&
	    tab->listing.entries[tab->cursor].name != NULL)
		kept->cursor = strdup(tab->listing.entries[tab->cursor].name);

	if (tab->listing.count != 0U)
		kept->names = calloc(tab->listing.count, sizeof(kept->names[0]));

	/* The selected items' names, which the listing no longer owns. */
	for (index = 0; kept->names != NULL && index < tab->listing.count; index++) {
		if (tab->listing.entries[index].selected == 0)
			continue;
		kept->names[kept->count] = tab->listing.entries[index].name;
		tab->listing.entries[index].name = NULL;
		kept->count++;
	}
}

/*
 * Shows a tab's listing just read: sorted, with the selection and cursor the
 * names kept give, and said in the log.
 */
static void
ui_put_up(
	struct fm_app *app,
	struct fm_tab *tab,
	struct ui_kept *kept,
	int last)
{
	const struct fm_location *location;
	struct fm_visit *visit;
	size_t index;
	int found;
	char room[TYPED_LOG_ROOM];
	const char *said;

	/* The place the items are of. */
	visit = &tab->history[tab->history_index];
	location = &visit->location;

	/* The items in the window's order (the recent files stay newest first), the cut ones marked. */
	if (location->kind != FM_LOCATION_RECENTS)
		fm_dir_sort(&tab->listing, app->sort, app->sort_reverse);
	ui_mark_cut(tab);

	/* Nothing has the cursor yet, and the folder was just checked. */
	tab->cursor = -1;
	tab->anchor = -1;
	tab->checked_at = app->now;

	/* The kept names selected again where they are still there. */
	for (index = 0; index < kept->count; index++) {
		found = fm_select_find(tab, kept->names[index]);
		if (found >= 0)
			tab->listing.entries[found].selected = 1;
		free(kept->names[index]);
	}

	/* The names are not needed any more. */
	free(kept->names);

	/* The cursor on its item again. */
	if (kept->cursor != NULL) {
		found = fm_select_find(tab, kept->cursor);
		tab->cursor = found;
		tab->anchor = found;
		free(kept->cursor);
	}

	/* A place come back to gets the cursor it was left with. */
	if (kept->count == 0U && tab->cursor < 0 && visit->cursor[0] != '\0') {
		found = fm_select_find(tab, visit->cursor);
		fm_select_only(tab, found);
	}

	/* What a finished operation made is selected instead, the first one with the cursor. */
	if (last != 0)
		ui_select_paths(app, tab);

	/* A place shown for the first time gets the scroll it was left with, unless its names showed it already. */
	if (tab->listed == 0) {
		if (tab->named == 0)
			tab->scroll = visit->scroll;
		tab->listed = 1;
	}
	tab->named = 0;

	/* A search's path is the typed query: said only when asked for. */
	said = location->path;
	if (location->kind == FM_LOCATION_SEARCH)
		said = typed_log_text(room, location->path);

	/* The log line the tests wait for. */
	fm_log("LOCATION kind=%s path=%s items=%lu error=%d", ui_location_kind_name(location->kind), said, (unsigned long)tab->listing.count, tab->listing.error);
}

/* Keeps, in the tab's current step, its scroll and the name of the item with the cursor. */
static void
ui_leave(
	struct fm_tab *tab)
{
	struct fm_visit *visit;

	/* A place never shown has nothing to keep, and what it was left with before stays. */
	if (tab->listed == 0 && tab->named == 0)
		return;

	/* The scroll. */
	visit = &tab->history[tab->history_index];
	visit->scroll = tab->scroll;

	/* The cursor's item by name (the items may be listed in another order when the tab comes back). */
	visit->cursor[0] = '\0';
	if (tab->cursor >= 0 && (size_t)tab->cursor < tab->listing.count)
		snprintf(visit->cursor, sizeof(visit->cursor), "%s", tab->listing.entries[tab->cursor].name);
}

/* Marks the items that are cut on the clipboard (they are drawn faded until the paste). */
static void
ui_mark_cut(
	struct fm_tab *tab)
{
	char **paths;
	unsigned mode;
	size_t count;
	size_t index;
	size_t cut;
	int error;
	int match;

	/* A listing kept from an earlier cut starts unmarked. */
	for (index = 0; index < tab->listing.count; index++)
		tab->listing.entries[index].cut = 0;

	/* The clipboard; only a cut marks anything. */
	error = fm_clip_get(&mode, &paths, &count);
	if (error != 0 || mode != FM_CLIP_CUT) {
		fm_paths_free(paths, count);
		return;
	}

	/* Each item whose path is on it. */
	for (index = 0; index < tab->listing.count; index++) {
		for (cut = 0; cut < count; cut++) {
			match = strcmp(tab->listing.entries[index].path, paths[cut]);
			if (match == 0)
				tab->listing.entries[index].cut = 1;
		}
	}

	/* The clipboard's paths are not needed any more. */
	fm_paths_free(paths, count);
}

/*
 * Takes the first reading of the place a window was started on: a folder
 * that opened is kept among the recent folders; a file turns the place into
 * its folder, with the file to be selected there, and that folder is read.
 * Returns 1 when it was a file, 0 otherwise.
 */
static int
ui_start_take(
	struct fm_app *app,
	struct fm_tab *tab)
{
	struct fm_location *location;
	char parent[FM_PATH_MAX];
	int home_folder;
	int root_folder;
	int error;

	/* A folder opened is kept among the recent folders (the home folder and the root are not worth it). */
	location = &tab->history[tab->history_index].location;
	if (tab->listing.error == 0) {
		home_folder = strcmp(location->path, app->home);
		root_folder = strcmp(location->path, "/");
		if (home_folder != 0 && root_folder != 0)
			fm_home_folder_opened(location->path);
		return 0;
	}

	/* Only a file is taken for its folder; another failure is the place's own. */
	if (tab->listing.error != ENOTDIR)
		return 0;
	error = fm_path_parent(location->path, parent, sizeof(parent));
	if (error != 0)
		return 0;

	/* The file is selected once the folder is read; without memory for that, only the folder opens. */
	fm_ui_select_drop(app);
	app->select_paths = calloc(1U, sizeof(app->select_paths[0]));
	if (app->select_paths != NULL)
		app->select_paths[0] = strdup(location->path);
	if (app->select_paths != NULL && app->select_paths[0] != NULL)
		app->select_count = 1U;

	/* The folder in the file's place, read at once. */
	(void)fm_path_copy(location->path, sizeof(location->path), parent);
	fm_dir_free(&tab->listing);
	ui_read(app, tab, 0U);

	/* Succeeded: it was a file. */
	return 1;
}

/* Selects the items of the paths a finished operation left (and drops them). */
static void
ui_select_paths(
	struct fm_app *app,
	struct fm_tab *tab)
{
	size_t index;
	size_t wanted;
	int first;
	int match;

	/* Nothing waits to be selected. */
	if (app->select_count == 0U)
		return;

	/* The items of those paths, and nothing else. */
	first = -1;
	fm_select_none(tab);
	for (index = 0; index < tab->listing.count; index++) {
		for (wanted = 0; wanted < app->select_count; wanted++) {
			match = strcmp(tab->listing.entries[index].path, app->select_paths[wanted]);
			if (match != 0)
				continue;
			tab->listing.entries[index].selected = 1;
			if (first < 0)
				first = (int)index;
		}
	}

	/* The first has the cursor, and the next frame brings it into sight. */
	tab->cursor = first;
	tab->anchor = first;
	if (first >= 0)
		app->show_cursor = 1;

	/* The paths were used. */
	fm_paths_free(app->select_paths, app->select_count);
	app->select_paths = NULL;
	app->select_count = 0;
}

/*
 * Draws the window's frame, all of it (part NULL) or clipped to one part
 * of the window, the rest keeping the last frame's pixels.
 */
static void
ui_draw_frame(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *part)
{
	struct kl_rect whole;

	/* The clickable regions are recorded again by this drawing. */
	app->hit_count = 0;

	/*
	 * The window's ground: clear on glass (the desktop shows between the
	 * panels; a part clears the clip it was pushed as), else a quiet light
	 * gradient.
	 */
	whole.x = 0;
	whole.y = 0;
	whole.width = app->width;
	whole.height = app->height;
	if (part != NULL)
		kl_canvas_clip_push(canvas, part);
	if (app->glass != 0) {
		kl_canvas_clear(canvas);
	} else {
		kl_canvas_gradient(canvas, &whole, FM_COLOR_BACKGROUND_TOP, FM_COLOR_BACKGROUND_BOTTOM);
	}

	/* libkeiland's widgets' frame (ui-widgets.c), then the sidebar, when shown. */
	(void)fm_widgets_begin(app);
	if (app->show_sidebar != 0)
		ui_draw_sidebar(app, canvas);

	/* The content's card, drawn by the view of the place, the row of tabs at its top, and the preview beside it when shown. */
	fm_grid_draw(app, canvas, &app->layout.content);
	fm_scrollbar_draw(app, canvas);
	fm_tabs_draw(app, canvas);
	if (app->show_preview != 0)
		fm_preview_draw(app, canvas, &app->layout.preview);

	/* Draws the resizable gap's hover or drag indicator when the sidebar is shown. */
	if (app->show_sidebar != 0)
		fm_panes_draw(app, canvas);

	/* The tasks' list at the top right when open (the titlebar's progress control opens it). */
	if (app->show_tasks != 0 && (app->task_count > 0 || app->extract.process != NULL))
		fm_tasks_draw(app, canvas, app->width - UI_MARGIN - 8, UI_MARGIN + 6);

	/* Quick Look, the information or Help over all of it, and a question over that. */
	fm_look_draw(app, canvas);
	fm_info_draw(app, canvas);
	fm_help_draw(app, canvas);
	fm_overlay_draw(app, canvas);

	/* Items being dragged, over everything; the widgets' frame ends. */
	fm_drag_draw(app, canvas);
	fm_widgets_end(app);
	if (part != NULL)
		kl_canvas_clip_pop(canvas);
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
 * Begins looking whether the shown folder, and the next of its items,
 * changed.  A long folder is gone through over several checks.  Nothing
 * begins while a reading or a check is under way.
 */
static void
ui_check_start(
	struct fm_app *app,
	struct fm_tab *tab)
{
	const struct fm_location *location;

	/* One at a time. */
	if (tab->reading != NULL || tab->check != NULL)
		return;

	/* The items from where the last check stopped; from the first one again after the last. */
	location = &tab->history[tab->history_index].location;
	if (tab->check_next >= tab->listing.count)
		tab->check_next = 0;
	tab->check = fm_check_start(app->work, location->path, &tab->listing, tab->check_next, UI_CHECK_ITEMS);
	if (tab->check != NULL)
		tab->check_next += UI_CHECK_ITEMS;
}

/*
 * Takes the shown tab's check if it finished: the items that changed are
 * put in, and a folder that moved is read again.  A folder that did not
 * answer changes nothing.
 */
static void
ui_check_take(
	struct fm_app *app)
{
	struct fm_tab *tab;
	size_t changed;
	int again;
	int done;

	/* Only a check that finished. */
	tab = fm_ui_tab(app);
	if (tab->check == NULL)
		return;
	done = fm_work_wait(tab->check, 0U);
	if (done == 0)
		return;

	/* What it found, and two seconds from now the next one. */
	again = fm_check_take(tab->check, &tab->listing, &changed);
	fm_work_drop(tab->check);
	tab->check = NULL;
	tab->checked_at = app->now;

	/* The new sizes and times are shown. */
	if (changed != 0U)
		app->dirty = 1;

	/* A folder that moved is read again, and drawn again only when the list shows something else. */
	if (again != 0)
		ui_read(app, tab, 0U);
}

/* Tells which words about the shown folder's wait are due: 0 none, 1 loading, 2 still waiting. */
static int
ui_waiting_stage(
	struct fm_app *app)
{
	uint64_t waited;

	/* How long the folder has been waited for. */
	waited = fm_ui_waited(app);
	if (waited >= FM_WAITING_MS)
		return 2;
	if (waited >= FM_LOADING_MS)
		return 1;

	/* Nothing to say. */
	return 0;
}

/*
 * Works out a digest of what a tab's list shows: each item's name, kind,
 * size and times, whether it is selected or cut, and the cursor.  Two
 * readings of a folder with the same digest draw the same.
 */
static uint64_t
ui_listing_digest(
	const struct fm_tab *tab)
{
	const struct fm_entry *entry;
	uint64_t digest;
	size_t index;

	/* FNV-1a's starting value, then the reading's outcome and the cursor. */
	digest = ((uint64_t)0xcbf29ce4U << 32) | 0x84222325U;
	digest = ui_digest_bytes(digest, &tab->listing.count, sizeof(tab->listing.count));
	digest = ui_digest_bytes(digest, &tab->listing.error, sizeof(tab->listing.error));
	digest = ui_digest_bytes(digest, &tab->cursor, sizeof(tab->cursor));

	/* Each item as the list draws it. */
	for (index = 0; index < tab->listing.count; index++) {
		entry = &tab->listing.entries[index];
		if (entry->name != NULL)
			digest = ui_digest_bytes(digest, entry->name, strlen(entry->name) + 1U);
		digest = ui_digest_bytes(digest, &entry->size, sizeof(entry->size));
		digest = ui_digest_bytes(digest, &entry->blocks, sizeof(entry->blocks));
		digest = ui_digest_bytes(digest, &entry->mode, sizeof(entry->mode));
		digest = ui_digest_bytes(digest, &entry->modified, sizeof(entry->modified));
		digest = ui_digest_bytes(digest, &entry->changed, sizeof(entry->changed));
		digest = ui_digest_bytes(digest, &entry->extra_time, sizeof(entry->extra_time));
		digest = ui_digest_bytes(digest, &entry->folder, sizeof(entry->folder));
		digest = ui_digest_bytes(digest, &entry->link, sizeof(entry->link));
		digest = ui_digest_bytes(digest, &entry->known, sizeof(entry->known));
		digest = ui_digest_bytes(digest, &entry->child_count, sizeof(entry->child_count));
		digest = ui_digest_bytes(digest, &entry->selected, sizeof(entry->selected));
		digest = ui_digest_bytes(digest, &entry->cut, sizeof(entry->cut));
	}

	/* Reports the digest. */
	return digest;
}

/* Folds bytes into an FNV-1a digest. */
static uint64_t
ui_digest_bytes(
	uint64_t digest,
	const void *bytes,
	size_t length)
{
	const unsigned char *byte;
	size_t index;

	/* Each byte, then the FNV prime's multiplication. */
	byte = bytes;
	for (index = 0; index < length; index++) {
		digest ^= (uint64_t)byte[index];
		digest *= ((uint64_t)0x100U << 32) | 0x1b3U;
	}

	/* Reports the digest. */
	return digest;
}

/* Puts a message on the status pill, until three seconds from now. */
static void
ui_message_show(
	struct fm_app *app,
	const char *message)
{
	/* The message and its end. */
	snprintf(app->message, sizeof(app->message), "%s", message);
	app->message_until = app->now + 3000U;
	app->dirty = 1;
}
