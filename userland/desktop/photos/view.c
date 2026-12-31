/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Photos' view (app.h): at the left the lists -- Timeline
 * (every photo), Favorites, and each album with its first photo -- and at
 * the right the photos of the list chosen, a grid of square thumbnails
 * under a heading for each month, the newest first.  A click chooses a
 * photo; a double click, a tap or Enter shows it over the whole window,
 * where Left and Right go to the photos beside it in the list, Escape goes
 * back, and buttons mark it a favourite, turn it, or play the list as a
 * slideshow.
 *
 * The photo shown whole is zoomed (zoom.c) with the keys + and -, the wheel
 * and the menu, up to 8 times its fitted size, and a double click or tap
 * zooms twice about its place; 0 or a second double click fits it again,
 * and so does another photo or a turn.  Zoomed, it takes the window's
 * width and a drag moves it (fitted, a drag takes the photo out of the
 * window).  Two fingers pinch it, and one drags it while zoomed (main.c),
 * a flick letting it glide on (pan.c).
 *
 * Several photos are selected (pick.c) with Ctrl+click, Shift+click,
 * Shift+arrows and Ctrl+A; a click in the empty part of the grid takes the
 * selection away.  A finger's long press selects a photo and starts
 * picking, where a tap adds or takes away until nothing is selected or Done
 * is pressed.
 *
 * The view asks the window for the pictures it has not got (the photos in
 * sight without a thumbnail, the photo shown whole) by listing them; the
 * window gives the pictures the thread made (ph_view_result).  At most
 * PH_THUMBS_KEPT thumbnails are kept: the ones drawn longest ago go.
 *
 * The albums are the database's (an album links photos by
 * their ids); Photo > Add to Album... shows a card over the view with the
 * albums and a field for a new one.  The Album menu makes an empty album,
 * renames or deletes the one shown (a right click on an album in the lists
 * shows it and offers both) and takes the photos selected out of it; a
 * deletion or a removal keeps the photos in the library.  An import (the
 * grid's Import button, File > Import...) is asked of the window, which
 * shows the file chooser.
 */

#include "app.h"

#include "userland/desktop/typed-log.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The lists' column: its default share and limits, resizable bounds, the title's band, the rows. */
#define VIEW_SIDEBAR_SHARE	0.24
#define VIEW_SIDEBAR_MIN	200
#define VIEW_SIDEBAR_MAX	260
#define VIEW_PANE_MIN		180
#define VIEW_PANE_MAX		400
#define VIEW_MAIN_MIN		360
#define VIEW_TITLE		64
#define VIEW_ROW		44
#define VIEW_ALBUM_ROW		52
#define VIEW_ALBUM_LABEL	36

/* The grid: its heading, a month's heading, the cells' size and gap, the margin. */
#define VIEW_HEADER		72
#define VIEW_MONTH		40
#define VIEW_CELL		150
#define VIEW_CELL_GAP		6
#define VIEW_MARGIN		20

/* A photo shown whole: the bar at the top, the line at the bottom, the buttons beside it. */
#define VIEW_TOP		56
#define VIEW_BOTTOM		36
#define VIEW_SIDE_BUTTON	22

/* The text sizes: the title, a heading, a name, a detail. */
#define VIEW_TEXT_TITLE		22U
#define VIEW_TEXT_HEADING	16U
#define VIEW_TEXT_NAME		14U

/* The height of a line of the words shown where there are no photos. */
#define VIEW_EMPTY_LINE		20
#define VIEW_TEXT_SMALL		12U

/* How long a notice shows. */
#define VIEW_NOTICE_US		3000000U

/* The keys taken without a modifier: F (favourite), R (turn; Shift+R the other way), A (Add to Album), F5 (read again). */
#define VIEW_KEY_A		30U
#define VIEW_KEY_F		33U
#define VIEW_KEY_R		19U
#define VIEW_KEY_F5		63U

/* The keys of the zoom (with or without Ctrl): 0 fits, - and = (the + key) zoom out and in; each step's factor. */
#define VIEW_KEY_0		11U
#define VIEW_KEY_MINUS		12U
#define VIEW_KEY_PLUS		13U
#define VIEW_ZOOM_STEP		1.25
#define VIEW_DOUBLE_ZOOM	2.0

/* The widgets' ids. */
#define VIEW_ID_LISTS		1U
#define VIEW_ID_LIST		2U
#define VIEW_ID_GRID		3U
#define VIEW_ID_CELL		4U
#define VIEW_ID_SLIDESHOW	5U
#define VIEW_ID_BACK		6U
#define VIEW_ID_FAVORITE	7U
#define VIEW_ID_LEFT		8U
#define VIEW_ID_RIGHT		9U
#define VIEW_ID_PLAY		10U
#define VIEW_ID_PREVIOUS	11U
#define VIEW_ID_NEXT		12U
#define VIEW_ID_IMPORT		13U
#define VIEW_ID_PICTURE		14U
#define VIEW_ID_PICTURES	18U
#define VIEW_ID_GROUND		19U
#define VIEW_ID_DONE		20U
#define VIEW_ID_CARD_ALBUM	1000U
#define VIEW_ID_CARD_NAME	15U
#define VIEW_ID_CARD_NEW	16U
#define VIEW_ID_CARD_CANCEL	17U
#define VIEW_ID_PANES		0xfd00U

/* How far a press held on a photo moves before the photo is dragged out of the window (pixels). */
#define VIEW_DRAG_DISTANCE	8

/* The card of Add to Album: its width, a row's height, and the most albums it lists. */
#define VIEW_CARD_WIDTH		360
#define VIEW_CARD_ROW		36
#define VIEW_CARD_ALBUMS	8U

/* The ground of an opaque window, of the lists, of a photo shown whole, and of a cell waiting for its picture. */
#define VIEW_COLOR_SURFACE	(kl_theme_default()->panel)
#define VIEW_COLOR_SIDEBAR	kl_theme_follow(KL_RGB(0xf4f6f9), KL_RGB(0x1f232a))
#define VIEW_COLOR_DARK		KL_RGB(0x101114)
#define VIEW_COLOR_WAITING	kl_theme_follow(KL_RGB(0xe6e9ee), KL_RGB(0x31363f))
#define VIEW_COLOR_WHITE	KL_RGB(0xffffff)
#define VIEW_COLOR_PALE		KL_RGB(0xb4b9c2)
#define VIEW_COLOR_HEART	KL_RGB(0xff4d6d)

/* The dark chip of a video's play mark (the media picker's). */
#define VIEW_COLOR_VIDEO	KL_RGBA(0x000000, 150)

/* The mark of a photo picked: the circle's radius and its inset from the cell's corner. */
#define VIEW_PICK_RADIUS	10.0f
#define VIEW_PICK_INSET		16.0f

/* The most photos a list shows. */
#define VIEW_LIST_MAX		PH_PHOTOS_MAX

/* Where the two parts go. */
struct view_layout {
	struct kl_rect sidebar;
	struct kl_rect content;
};

/* The months' names. */
static const char *const view_months[12] = {
	"January", "February", "March", "April", "May", "June",
	"July", "August", "September", "October", "November", "December"
};

/* The photos of the list shown (the room is large; one view, one frame at a time). */
static size_t view_shown_indices[VIEW_LIST_MAX];

/* The photos an action is on. */
static size_t view_target_indices[VIEW_LIST_MAX];

/*
 * The gap between cards and the cards' corner radius for the opaque (0) and
 * glass (1) looks, read by both layout and glass panel reporting.
 */
static const struct pn_look view_looks[2] = {
	{ 0, 16.0f },
	{ 8, 16.0f }
};

/*
 * The resizable lists column specification kept for the lifetime of the view.
 */
static const struct pn_spec view_pane_specs[1] = {
	{ "photos.pane.lists", PN_LEFT, VIEW_PANE_MIN, VIEW_PANE_MAX }
};

static const struct pn_look *view_look(const struct ph_view *view);
static int view_sidebar_default(int width);
static void view_layout(const struct ph_view *view, int width, int height, struct view_layout *layout);
static size_t view_shown(const struct ph_view *view, size_t **indices);
static long view_target(const struct ph_view *view);
static void view_ask_delete(struct ph_view *view, uint64_t now_us);
static void view_zoom_step(struct ph_view *view, double factor);
static void view_log_zoom(struct ph_view *view);
static size_t view_targets(const struct ph_view *view, size_t *indices, size_t capacity);
static void view_favorite(struct ph_view *view, uint64_t now_us);
static void view_turn(struct ph_view *view, int step, uint64_t now_us);
static void view_turn_image(struct kl_image *image, int step);
static void view_step(struct ph_view *view, int step, int wrap, int extend, uint64_t now_us);
static void view_click(struct ph_view *view, const size_t *indices, size_t count, size_t photo, unsigned hit, uint64_t now_us);
static void view_long_take(struct ph_view *view, size_t photo, const struct kl_rect *rect, const struct kl_rect *list);
static void view_slideshow(struct ph_view *view, uint64_t now_us);
static void view_back(struct ph_view *view);
static void view_choose(struct ph_view *view, int list, size_t album, uint64_t now_us);
static void view_sidebar(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static void view_list_row(struct ph_view *view, const struct kl_style *style, size_t row, const struct kl_rect *rect, unsigned hit);
static void view_grid(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *area, uint64_t now_us);
static int view_grid_columns(int width, int *cell);
static void view_grid_first(const size_t *indices, size_t count, int columns, int cell, double scroll_y, size_t *place_out, double *fraction_out, double *above_out);
static int view_grid_place(const size_t *indices, size_t count, int columns, int cell, size_t place, int *y);
static int view_month(ph_time when);
static void view_cell(struct ph_view *view, const struct kl_style *style, size_t photo, const struct kl_rect *rect, unsigned hit);
static void view_thumb(struct ph_view *view, const struct kl_style *style, size_t photo, int x, int y, int side, float radius);
static void view_video_mark(const struct kl_style *style, int x, int y, int side);
static void view_whole(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);
static int view_side_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, int cx, int cy, enum kl_icon icon);
static void view_heart(struct kl_canvas *canvas, float cx, float cy, float size, kl_color color);
static void view_date(ph_time when, char *text, size_t size);
static void view_month_heading(int month, int year, char *text, size_t size);
static void view_want(struct ph_view *view, size_t photo);
static void view_keep(struct ph_view *view);
static void view_drop_thumbs(struct ph_view *view);
static void view_card(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);
static void view_add_to(struct ph_view *view, size_t album, uint64_t now_us);
static void view_show_list(struct ph_view *view, int list, size_t album, uint64_t now_us);
static void view_card_open(struct ph_view *view, int kind);
static void view_card_close(struct ph_view *view, struct kl_ui *ui);
static void view_card_name(struct ph_view *view, struct kl_ui *ui, uint64_t now_us);
static void view_remove_from_album(struct ph_view *view, size_t album, uint64_t now_us);
static int view_shown_album(struct ph_view *view, size_t *album, uint64_t now_us);
static int view_album_of(const char *id, size_t *album);
static void view_drag_arm(struct ph_view *view, struct kl_ui *ui, long photo);
static void view_pick_mark(const struct kl_style *style, float cx, float cy);
static size_t view_picked_of(const struct ph_view *view, const size_t *indices, size_t count);
static void view_log_picked(struct ph_view *view);
static void view_note_picked(const struct ph_view *view, struct ph_view_keep *keep);
static void view_restore_picked(struct ph_view *view, struct ph_view_keep *keep);
static void view_note_id(long photo, char *id);
static long view_found(const char *id);

/*
 * Makes the view's state: the timeline shown, nothing chosen or open, a
 * thumbnail's place for each photo of the library.  Returns 0 or an errno
 * value.
 */
int
ph_view_init(
	struct ph_view *view)
{
	int error;

	/* Nothing yet. */
	memset(view, 0, sizeof(*view));
	view->list = PH_LIST_TIMELINE;
	view->chosen = -1;
	view->anchor = -1;
	view->open = -1;
	ph_view_fit(view);
	view->logged_zoom = view->zoom;
	view->logged_x = view->middle_x;
	view->logged_y = view->middle_y;

	/* The lists' scroll, down only. */
	error = kl_scroll_init(&view->lists_scroll, KL_SCROLL_Y);
	if (error != 0)
		return error;

	/* The grid's scroll, down only. */
	error = kl_scroll_init(&view->grid_scroll, KL_SCROLL_Y);
	if (error != 0) {
		kl_scroll_release(&view->lists_scroll);
		return error;
	}

	/* Initializes the resizable lists column with its width limits. */
	error = pn_init(&view->panes, view_pane_specs, 1U, VIEW_MAIN_MIN, VIEW_ID_PANES);
	if (error != 0) {
		kl_scroll_release(&view->grid_scroll);
		kl_scroll_release(&view->lists_scroll);
		return error;
	}

	/* The thumbnails' places. */
	error = ph_view_reset(view);
	if (error != 0) {
		kl_scroll_release(&view->grid_scroll);
		kl_scroll_release(&view->lists_scroll);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Frees what the view's state holds.
 */
void
ph_view_release(
	struct ph_view *view)
{
	/* The pictures. */
	view_drop_thumbs(view);
	free(view->thumbs);
	view->thumbs = NULL;
	view->thumb_count = 0;
	free(view->picked);
	view->picked = NULL;
	view->picked_count = 0U;
	free(view->removing);
	view->removing = NULL;
	view->removing_count = 0U;
	kl_image_release(&view->picture);

	/* The scrolls. */
	kl_scroll_release(&view->grid_scroll);
	kl_scroll_release(&view->lists_scroll);
}

/*
 * Starts the view again on the library as it is now (after it was read
 * again): the pictures go, the timeline shows, nothing is chosen or open,
 * and a result made for the library before is not taken.  Returns 0 or
 * ENOMEM.
 */
int
ph_view_reset(
	struct ph_view *view)
{
	size_t count;

	/* The pictures of the library before. */
	view_drop_thumbs(view);
	free(view->thumbs);
	view->thumbs = NULL;
	view->thumb_count = 0;
	free(view->picked);
	view->picked = NULL;
	view->picked_count = 0U;
	view->anchor = -1;
	view->picking = 0;
	kl_image_release(&view->picture);

	/* A place for each photo now, and a flag of its selection. */
	(void)ph_photos(&count);
	if (count > 0U) {
		view->thumbs = calloc(count, sizeof(view->thumbs[0]));
		view->picked = calloc(count, sizeof(view->picked[0]));
		if (view->thumbs == NULL || view->picked == NULL) {
			free(view->thumbs);
			free(view->picked);
			view->thumbs = NULL;
			view->picked = NULL;
			return ENOMEM;
		}
	}

	/* Their count. */
	view->thumb_count = count;

	/* The timeline, from its top. */
	view->list = PH_LIST_TIMELINE;
	view->album = 0;
	view->chosen = -1;
	view->open = -1;
	view->picture_failed = 0;
	view->slideshow = 0;
	view->want_count = 0;
	view->generation++;
	view->grid_valid = 0;
	view->anchor_valid = 0;
	kl_scroll_move_to(&view->grid_scroll, 0.0, 0.0, 0, 0);
	return 0;
}

/*
 * Notes what a reread of the library is to keep of the view (before the
 * library goes): what it lists, its photos by their ids, the slideshow and
 * the grid's place.  The picture shown whole moves into the note.
 */
void
ph_view_remember(
	struct ph_view *view,
	struct ph_view_keep *keep)
{
	struct ph_album *albums;
	size_t album_count;

	/* Nothing yet. */
	memset(keep, 0, sizeof(*keep));

	/* The list, an album by its id. */
	keep->list = view->list;
	albums = ph_albums(&album_count);
	if (view->list == PH_LIST_ALBUM && view->album < album_count)
		memcpy(keep->album, albums[view->album].id, PH_ID_SIZE);

	/* The photos shown whole and chosen, by their ids. */
	view_note_id(view->open, keep->open);
	view_note_id(view->chosen, keep->chosen);

	/* The photos selected, by their ids. */
	view_note_picked(view, keep);

	/* The photo of the album card, or the card that makes or renames, and the photo armed for a drag. */
	if (view->adding && view->card_kind == PH_CARD_ADD)
		view_note_id(view->card_photo, keep->card);
	else if (view->adding)
		keep->naming = 1;
	if (view->drag_armed)
		view_note_id(view->drag_photo, keep->drag);

	/* The picture shown whole (already fitted and turned): moved, not made again. */
	keep->picture = view->picture;
	keep->picture_turns = view->picture_turns;
	keep->picture_failed = view->picture_failed;
	memset(&view->picture, 0, sizeof(view->picture));

	/* The slideshow and the grid's place. */
	keep->slideshow = view->slideshow;
	keep->slide_at = view->slide_at;
	keep->grid_y = view->grid_scroll.y;
}

/*
 * Puts back, after ph_view_reset on the library read again, what
 * ph_view_remember noted: what is gone from the library is not put back
 * (a gone album leaves the Timeline, a gone photo shown whole leaves the
 * grid).  The note's picture is the view's or freed.
 */
void
ph_view_restore(
	struct ph_view *view,
	struct ph_view_keep *keep)
{
	struct ph_photo *photos;
	struct ph_album *albums;
	size_t album_count;
	size_t count;
	size_t album;
	long photo;
	int step;
	int same;

	/* The favourites, or the album found again by its id (else the Timeline that ph_view_reset left). */
	albums = ph_albums(&album_count);
	if (keep->list == PH_LIST_FAVORITES) {
		view->list = PH_LIST_FAVORITES;
	} else if (keep->list == PH_LIST_ALBUM) {
		/* Looks for the album's id among those read. */
		for (album = 0; album < album_count; album++) {
			same = strcmp(albums[album].id, keep->album);
			if (same == 0) {
				view->list = PH_LIST_ALBUM;
				view->album = album;
				break;
			}
		}
	}

	/* The photo chosen in the grid, at its new place, and the selection of the photos still there. */
	view->chosen = view_found(keep->chosen);
	view_restore_picked(view, keep);

	/* The photo shown whole, with its picture turned as the photo is now, and the slideshow on it. */
	photos = ph_photos(&count);
	photo = view_found(keep->open);
	if (photo >= 0) {
		view->open = photo;
		view->chosen = photo;
		view->picture = keep->picture;
		memset(&keep->picture, 0, sizeof(keep->picture));
		view->picture_turns = photos[photo].turns;
		view->picture_failed = keep->picture_failed;
		step = (photos[photo].turns - keep->picture_turns) & 3;
		if (view->picture.pixels != NULL && step != 0)
			view_turn_image(&view->picture, step);
		view->slideshow = keep->slideshow;
		view->slide_at = keep->slide_at;
	}

	/* The album card on its photo, closed when the photo is gone. */
	photo = view_found(keep->card);
	view->adding = 0;
	if (photo >= 0) {
		view->card_photo = photo;
		view->adding = 1;
	}

	/* The card that makes an album stays; the one that renames closes when its album is gone. */
	if (keep->naming &&
	    (view->card_kind == PH_CARD_NEW || view_album_of(view->card_album, &album)))
		view->adding = 1;

	/* The drag armed on its photo, disarmed when the photo is gone. */
	photo = view_found(keep->drag);
	view->drag_armed = 0;
	if (photo >= 0) {
		view->drag_photo = photo;
		view->drag_armed = 1;
	}

	/* The grid where it was (the scroll's bounds hold it in the list as it is now). */
	kl_scroll_move_to(&view->grid_scroll, 0.0, keep->grid_y, 0, 0);

	/* A picture not put back. */
	kl_image_release(&keep->picture);
}

/*
 * Carries out an action of the menu, a key or a button on the photo shown
 * whole, else the photo chosen.
 */
void
ph_view_action(
	struct ph_view *view,
	unsigned action,
	uint64_t now_us)
{
	struct ph_album *albums;
	size_t count;
	size_t album;
	int shown;

	/* Each action. */
	switch (action) {
	case PH_ACTION_DELETE:
		view_ask_delete(view, now_us);
		break;
	case PH_ACTION_ZOOM_IN:
		view_zoom_step(view, VIEW_ZOOM_STEP);
		break;
	case PH_ACTION_ZOOM_OUT:
		view_zoom_step(view, 1.0 / VIEW_ZOOM_STEP);
		break;
	case PH_ACTION_FIT:
		ph_view_fit(view);
		break;
	case PH_ACTION_QUIT:
		view->quit = 1;
		break;
	case PH_ACTION_REFRESH:
		view->refresh = 1;
		break;
	case PH_ACTION_FAVORITE:
		view_favorite(view, now_us);
		break;
	case PH_ACTION_TURN_LEFT:
		view_turn(view, 3, now_us);
		break;
	case PH_ACTION_TURN_RIGHT:
		view_turn(view, 1, now_us);
		break;
	case PH_ACTION_SLIDESHOW:
		view_slideshow(view, now_us);
		break;
	case PH_ACTION_BACK:
		view_back(view);
		break;
	case PH_ACTION_NEXT:
		view_step(view, 1, 0, 0, now_us);
		break;
	case PH_ACTION_PREVIOUS:
		view_step(view, -1, 0, 0, now_us);
		break;
	case PH_ACTION_OPEN:
		if (view->chosen >= 0)
			ph_view_open(view, view->chosen, now_us);
		break;
	case PH_ACTION_IMPORT:
	case PH_ACTION_IMPORT_FOLDER:
	case PH_ACTION_IMPORT_PICTURES:
		view->import = action;
		ph_log("REQUEST import=%u", action);
		break;
	case PH_ACTION_ALBUM_NEW:
		view_card_open(view, PH_CARD_NEW);
		ph_log("CARD new");
		break;
	case PH_ACTION_ALBUM_RENAME:
		shown = view_shown_album(view, &album, now_us);
		if (!shown)
			break;
		albums = ph_albums(&count);
		view_card_open(view, PH_CARD_RENAME);
		memcpy(view->card_album, albums[album].id, PH_ID_SIZE);

		/* The name it has, all of it selected, so that typing replaces it. */
		kl_field_set(&view->album_name, albums[album].name);
		view->album_name.anchor = 0U;
		ph_log("CARD rename");
		break;
	case PH_ACTION_ALBUM_DELETE:
		shown = view_shown_album(view, &album, now_us);
		if (!shown)
			break;
		albums = ph_albums(&count);
		view->adding = 0;
		view->slideshow = 0;
		memcpy(view->delete_album, albums[album].id, PH_ID_SIZE);
		ph_log("ALBUM delete ask");
		break;
	case PH_ACTION_ALBUM_REMOVE:
		shown = view_shown_album(view, &album, now_us);
		if (shown)
			view_remove_from_album(view, album, now_us);
		break;
	case PH_ACTION_ALBUM:
		/* The card keeps the photo shown whole; in the grid it adds the photos selected. */
		count = view_targets(view, view_target_indices, VIEW_LIST_MAX);
		view->adding = count != 0U;
		view->card_kind = PH_CARD_ADD;
		view->card_focus = 0;
		view->card_photo = view_target(view);
		if (view->adding &&
		    view->open < 0 &&
		    (view->card_photo < 0 || view->picked[view->card_photo] == 0))
			view->card_photo = (long)view_target_indices[0];
		kl_field_set(&view->album_name, "");
		kl_field_set_limit(&view->album_name, PH_NAME_MAX - 1U);
		if (view->adding)
			ph_log("CARD album photo=%ld count=%lu", view->card_photo, (unsigned long)count);
		break;
	default:
		break;
	}
}

/*
 * Takes the modifier keys held now (KL_MOD_*), for the clicks of the next
 * presses.
 */
void
ph_view_modifiers(
	struct ph_view *view,
	unsigned modifiers)
{
	view->modifiers = modifiers;
}

/*
 * Takes a finger's long press at a place of the window: the next frame's
 * grid selects the photo under it and starts picking.
 */
void
ph_view_long_press(
	struct ph_view *view,
	double x,
	double y)
{
	view->long_pressed = 1;
	view->long_x = x;
	view->long_y = y;
}

/*
 * Takes a key no widget took.  In the grid: the arrows move the choice
 * (with Shift they extend the selection), Ctrl+A picks every photo of the
 * list, Escape leaves one of several selected, Enter shows it whole.  Shown whole: Left and Right go to the photos
 * beside it, Escape goes back.  Both: Space plays the slideshow, F marks
 * a favourite, R turns right (Shift+R left), A adds to an album, F5 reads
 * the library again.  While the album card shows, Escape closes it.
 */
void
ph_view_key(
	struct ph_view *view,
	uint32_t key,
	unsigned modifiers,
	uint64_t now_us)
{
	size_t *indices;
	size_t count;
	long step;
	int extend;

	/* Ctrl+A picks every photo of the list shown in the grid (A alone adds to an album). */
	if (key == VIEW_KEY_A && (modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) == KL_MOD_CTRL) {
		if (view->open < 0 && !view->adding && view->removing_count == 0U) {
			count = view_shown(view, &indices);
			ph_pick_all(view, indices, count);
			view_log_picked(view);
		}
		return;
	}

	/* The zoom's keys, shown whole, with or without Ctrl (and Shift, which types +). */
	if (view->open >= 0 &&
	    !view->adding &&
	    (modifiers & (KL_MOD_ALT | KL_MOD_SUPER)) == 0U &&
	    (key == VIEW_KEY_0 || key == VIEW_KEY_MINUS || key == VIEW_KEY_PLUS)) {
		if (key == VIEW_KEY_PLUS)
			ph_view_action(view, PH_ACTION_ZOOM_IN, now_us);
		else if (key == VIEW_KEY_MINUS)
			ph_view_action(view, PH_ACTION_ZOOM_OUT, now_us);
		else
			ph_view_action(view, PH_ACTION_FIT, now_us);
		return;
	}

	/* The keys with Ctrl, Alt or Super are the menu's. */
	if ((modifiers & (KL_MOD_CTRL | KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return;

	/* The album card takes the keys: Escape closes it. */
	if (view->adding) {
		if (key == KL_KEY_ESC)
			view->adding = 0;
		return;
	}

	/* The keys of both. */
	switch (key) {
	case KL_KEY_DELETE:
		ph_view_action(view, PH_ACTION_DELETE, now_us);
		return;
	case KL_KEY_SPACE:
		ph_view_action(view, PH_ACTION_SLIDESHOW, now_us);
		return;
	case VIEW_KEY_F:
		ph_view_action(view, PH_ACTION_FAVORITE, now_us);
		return;
	case VIEW_KEY_R:
		if ((modifiers & KL_MOD_SHIFT) != 0U)
			ph_view_action(view, PH_ACTION_TURN_LEFT, now_us);
		else
			ph_view_action(view, PH_ACTION_TURN_RIGHT, now_us);
		return;
	case VIEW_KEY_F5:
		ph_view_action(view, PH_ACTION_REFRESH, now_us);
		return;
	case VIEW_KEY_A:
		ph_view_action(view, PH_ACTION_ALBUM, now_us);
		return;
	default:
		break;
	}

	/* Shown whole. */
	if (view->open >= 0) {
		if (key == KL_KEY_LEFT)
			ph_view_action(view, PH_ACTION_PREVIOUS, now_us);
		else if (key == KL_KEY_RIGHT)
			ph_view_action(view, PH_ACTION_NEXT, now_us);
		else if (key == KL_KEY_ESC || key == KL_KEY_BACKSPACE)
			ph_view_action(view, PH_ACTION_BACK, now_us);
		return;
	}

	/* The grid: Escape leaves only the photo the keys are on of several. */
	if (key == KL_KEY_ESC) {
		if (view->picked_count >= 2U) {
			ph_pick_only(view, view->chosen);
			view_log_picked(view);
		}
		return;
	}

	/* The grid: Enter shows the photo chosen. */
	if (key == KL_KEY_ENTER || key == KL_KEY_KPENTER) {
		ph_view_action(view, PH_ACTION_OPEN, now_us);
		return;
	}

	/* The arrows move the choice, a row being the columns drawn. */
	count = view_shown(view, &indices);
	if (count == 0U)
		return;
	step = 0;
	if (key == KL_KEY_LEFT)
		step = -1;
	else if (key == KL_KEY_RIGHT)
		step = 1;
	else if (key == KL_KEY_UP)
		step = -(long)view->columns;
	else if (key == KL_KEY_DOWN)
		step = (long)view->columns;
	if (step == 0)
		return;
	extend = 0;
	if ((modifiers & KL_MOD_SHIFT) != 0U)
		extend = 1;
	view_step(view, (int)step, 0, extend, now_us);
}

/*
 * Takes a picture the thread made: a thumbnail (some kept ones go when
 * too many are), or the picture of the photo shown whole.  A result of a
 * library read before, or of a photo no longer shown, is let go; one made
 * before the photo was turned is turned now.  The result's picture is the
 * view's or freed.
 */
void
ph_view_result(
	struct ph_view *view,
	struct ph_result *result)
{
	struct ph_photo *photos;
	struct ph_thumb *thumb;
	size_t count;
	int step;

	/* A result of this library. */
	photos = ph_photos(&count);
	if (result->generation != view->generation || result->photo >= count || result->photo >= view->thumb_count) {
		kl_image_release(&result->image);
		return;
	}

	/* Turned as the photo is now. */
	step = (photos[result->photo].turns - result->turns) & 3;
	if (result->error == 0 && step != 0)
		view_turn_image(&result->image, step);

	/* The picture of the photo shown whole. */
	if (result->whole) {
		if ((long)result->photo != view->open || view->picture.pixels != NULL) {
			kl_image_release(&result->image);
			return;
		}

		/* Taken. */
		view->picture = result->image;
		view->picture_turns = photos[result->photo].turns;
		view->picture_failed = result->error != 0;
		ph_log("PICTURE photo=%lu error=%d width=%d height=%d", (unsigned long)result->photo, result->error, result->image.width,
		    result->image.height);
		return;
	}

	/* A thumbnail. */
	thumb = &view->thumbs[result->photo];
	if (thumb->state != PH_THUMB_NONE) {
		kl_image_release(&result->image);
		return;
	}

	/* A video keeps its icon and mark, and is not asked for again. */
	if (result->error == ENOTSUP) {
		thumb->state = PH_THUMB_VIDEO;
		return;
	}

	/* One that cannot be made is not asked for again. */
	if (result->error != 0) {
		thumb->state = PH_THUMB_FAILED;
		ph_log("THUMB photo=%lu error=%d", (unsigned long)result->photo, result->error);
		return;
	}

	/* Kept, the oldest going when there are too many. */
	view_keep(view);
	thumb->image = result->image;
	thumb->turns = photos[result->photo].turns;
	thumb->state = PH_THUMB_READY;
	thumb->drawn = view->frame;
	view->kept++;
}

/*
 * Lists the photos selected that the list shown holds, in its order: writes
 * up to capacity of them into indices and returns how many there are.
 */
size_t
ph_view_picked(
	const struct ph_view *view,
	size_t *indices,
	size_t capacity)
{
	size_t *shown;
	size_t count;
	size_t found;
	size_t index;

	count = view_shown(view, &shown);
	found = 0U;
	for (index = 0; index < count; index++) {
		if (shown[index] >= view->thumb_count || view->picked[shown[index]] == 0)
			continue;

		if (found < capacity)
			indices[found] = shown[index];
		found++;
	}

	return found;
}

/*
 * Shows a photo whole (its picture asked of the window by the next
 * frame).
 */
void
ph_view_open(
	struct ph_view *view,
	long photo,
	uint64_t now_us)
{
	struct ph_photo *photos;
	size_t count;

	/* A photo of the library. */
	photos = ph_photos(&count);
	if (photo < 0 || (size_t)photo >= count)
		return;

	/* Its picture comes from the thread, fitted. */
	ph_view_fit(view);
	kl_image_release(&view->picture);
	view->picture_failed = 0;
	view->open = photo;
	view->chosen = photo;
	if (view->slideshow)
		view->slide_at = now_us + PH_SLIDE_US;
	ph_log("OPEN photo=%ld name=%s turns=%d favorite=%d", photo, photos[photo].name, photos[photo].turns, photos[photo].favorite);
}

/*
 * Reports how long the window may wait (ms) before the view needs a frame
 * by itself: the slideshow's next photo, the notice going, or -1.
 */
int
ph_view_wait(
	const struct ph_view *view,
	uint64_t now_us)
{
	uint64_t left;
	int wait;

	/* Nothing moves by itself. */
	wait = -1;

	/* The slideshow. */
	if (view->slideshow && view->open >= 0) {
		left = 0;
		if (view->slide_at > now_us)
			left = (view->slide_at - now_us) / 1000U + 1U;
		wait = (int)left;
	}

	/* A notice: until it goes. */
	if (view->notice[0] != '\0' && now_us < view->notice_until) {
		left = (view->notice_until - now_us) / 1000U + 1U;
		if (wait < 0 || left < (uint64_t)wait)
			wait = (int)left;
	}

	/* The time. */
	return wait;
}

/*
 * Moves the slideshow on when its time has come (after the last photo,
 * the first again).  Returns 1 when it moved (a frame is due).
 */
int
ph_view_tick(
	struct ph_view *view,
	uint64_t now_us)
{
	/* The slideshow's time. */
	if (!view->slideshow || view->open < 0 || now_us < view->slide_at)
		return 0;
	view_step(view, 1, 1, 0, now_us);
	view->slide_at = now_us + PH_SLIDE_US;
	ph_log("SLIDE photo=%ld", view->open);
	return 1;
}

/*
 * Draws a frame of the view in a window of a size, between the caller's
 * kl_ui_begin and kl_ui_end, takes what the input did to its widgets, and
 * lists the pictures it wants.
 */
void
ph_view_draw(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	const struct pn_look *look;
	struct view_layout layout;
	struct kl_rect whole;
	struct kl_rect between;
	int normal;

	/* A new frame: nothing wanted yet. */
	view->frame++;
	view->want_count = 0;

	/* Resolves the lists column width for this frame (always shown). */
	look = view_look(view);
	normal = view_sidebar_default(width);
	pn_layout(&view->panes, width, look->gap, &normal, 1U);

	/* A photo shown whole has the window. */
	if (view->open >= 0) {
		view_whole(view, ui, style, width, height, now_us);
		if (view->adding)
			view_card(view, ui, style, width, height, now_us);
		if (view->notice[0] != '\0' && now_us < view->notice_until)
			kl_chip(style, width / 2, height - VIEW_BOTTOM - 12, view->notice);
		return;
	}

	/* The ground: clear on glass (the desktop shows between the cards), else the surface. */
	whole.x = 0;
	whole.y = 0;
	whole.width = width;
	whole.height = height;
	if (view->glass)
		kl_canvas_clear(style->canvas);
	else
		kl_canvas_fill(style->canvas, &whole, VIEW_COLOR_SURFACE);

	/* The two parts; on glass each stands on a card of its own. */
	view_layout(view, width, height, &layout);
	if (view->glass) {
		kl_canvas_round(style->canvas, (float)layout.sidebar.x, (float)layout.sidebar.y, (float)layout.sidebar.width,
		    (float)layout.sidebar.height, look->radius, style->theme->glass_sidebar);
		kl_canvas_round(style->canvas, (float)layout.content.x, (float)layout.content.y, (float)layout.content.width,
		    (float)layout.content.height, look->radius, style->theme->glass_content);
	}

	/* The lists column, its divider handle, and the grid. */
	view_sidebar(view, ui, style, &layout.sidebar, now_us);
	between.x = layout.sidebar.x + layout.sidebar.width;
	between.y = layout.sidebar.y;
	between.width = layout.content.x - between.x;
	between.height = layout.sidebar.height;
	pn_handle(&view->panes, ui, style, 0U, &between);
	view_grid(view, ui, style, &layout.content, now_us);

	/* The album card over it, and the notice over the bottom of the grid while it shows. */
	if (view->adding)
		view_card(view, ui, style, width, height, now_us);
	if (view->notice[0] != '\0' && now_us < view->notice_until)
		kl_chip(style, layout.content.x + layout.content.width / 2, layout.content.y + layout.content.height - 16, view->notice);

	/* Draws any hover bar, keyboard focus ring, or drag line when no album card covers the view. */
	if (!view->adding)
		pn_over(&view->panes, style);
}

/*
 * Lists the parts of the view that stand on the compositor's glass (the two
 * cards; none while a photo is shown whole) into up to capacity panels;
 * returns how many there are.
 */
size_t
ph_view_panels(
	const struct ph_view *view,
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	const struct pn_look *look;
	struct view_layout layout;
	struct kl_rect cards[2];
	size_t count;

	/* A photo shown whole is opaque. */
	if (view->open >= 0)
		return 0;

	/* Builds glass panels from the same card layout and corner radius used to draw. */
	look = view_look(view);
	view_layout(view, width, height, &layout);
	cards[0] = layout.sidebar;
	cards[1] = layout.content;
	count = pn_glass(cards, 2U, look->radius, panels, capacity);

	/* Reports the number of glass panels listed. */
	return count;
}

/*
 * Shows a notice for a while (its words copied).
 */
void
ph_view_notice(
	struct ph_view *view,
	const char *message,
	uint64_t now_us)
{
	/* The words in the user's language (one already translated stays), and until when. */
	(void)snprintf(view->notice, sizeof(view->notice), "%s", kl_tr(message));
	view->notice_until = now_us + VIEW_NOTICE_US;
}

/*
 * Tells whether the pointer moved far enough from a press held on a photo
 * for the photo to be dragged out of the window: the photo,
 * once (the press is spent), or -1.
 */
long
ph_view_drag_check(
	struct ph_view *view,
	double x,
	double y)
{
	double dx;
	double dy;

	/* A press held in the last frame drawn. */
	if (!view->drag_armed || view->drag_frame != view->frame)
		return -1;

	/* Far enough. */
	dx = x - view->drag_press_x;
	dy = y - view->drag_press_y;
	if (dx * dx + dy * dy < (double)(VIEW_DRAG_DISTANCE * VIEW_DRAG_DISTANCE))
		return -1;

	/* Succeeded: the photo, the press spent. */
	view->drag_armed = 0;
	return view->drag_photo;
}

/*
 * A right click at a place of the window: on an album in the lists, shows
 * that album and returns 1, so that its menu can be offered; 0 elsewhere.
 */
int
ph_view_album_context(
	struct ph_view *view,
	double x,
	double y,
	uint64_t now_us)
{
	const struct kl_rect *area;
	size_t count;
	int offset;
	int row;

	/* Not while a photo is shown whole or the album card shows. */
	if (view->open >= 0 || view->adding)
		return 0;

	/* In the lists. */
	area = &view->lists_area;
	if (x < (double)(area->x + 8) || x >= (double)(area->x + area->width - 8))
		return 0;
	if (y < (double)area->y || y >= (double)(area->y + area->height))
		return 0;

	/* Under the two lists and the albums' label, on a row and not between two (as view_sidebar places them). */
	offset = (int)y - (area->y - (int)view->lists_scroll.y + 2 * VIEW_ROW + VIEW_ALBUM_LABEL);
	if (offset < 0)
		return 0;
	row = offset / VIEW_ALBUM_ROW;
	if (offset % VIEW_ALBUM_ROW >= VIEW_ALBUM_ROW - 4)
		return 0;
	(void)ph_albums(&count);
	if ((size_t)row >= count)
		return 0;

	/* Succeeded: the album is shown. */
	view_choose(view, PH_LIST_ALBUM, (size_t)row, now_us);
	return 1;
}

/*
 * Carries out the answer to the deletion asked about: the album goes (its
 * photos stay in the library) and the Timeline shows, or nothing when it
 * was not confirmed or the album is gone already.
 */
void
ph_view_album_delete_answer(
	struct ph_view *view,
	int confirmed,
	uint64_t now_us)
{
	struct ph_album *albums;
	char id[PH_ID_SIZE];
	size_t count;
	size_t album;
	size_t photos;
	int found;
	int error;

	/* The question is answered. */
	memcpy(id, view->delete_album, sizeof(id));
	view->delete_album[0] = '\0';
	if (!confirmed)
		return;

	/* The album asked about, by its id. */
	found = view_album_of(id, &album);
	if (!found)
		return;
	albums = ph_albums(&count);
	photos = albums[album].count;

	/* Deleted, to be saved. */
	error = ph_album_delete(album);
	if (error != 0) {
		ph_log("ALBUM delete error=%d", error);
		ph_view_notice(view, "The album could not be deleted.", now_us);
		return;
	}
	ph_log("ALBUM delete photos=%lu", (unsigned long)photos);
	view->save = 1;

	/* The Timeline, from a photo shown whole too. */
	view_back(view);
	view_show_list(view, PH_LIST_TIMELINE, 0U, now_us);
}

/* Returns the card gap and corner radius for the current opaque or glass look. */
static const struct pn_look *
view_look(
	const struct ph_view *view)
{
	/* Glass uses the second table entry; opaque uses the first. */
	if (view->glass)
		return &view_looks[1];

	/* Reports the opaque look. */
	return &view_looks[0];
}

/* Computes the default lists column width for a window width. */
static int
view_sidebar_default(
	int width)
{
	int share;

	/* Scales with the window width within the default bounds. */
	share = (int)((double)width * VIEW_SIDEBAR_SHARE);
	if (share < VIEW_SIDEBAR_MIN)
		share = VIEW_SIDEBAR_MIN;
	else if (share > VIEW_SIDEBAR_MAX)
		share = VIEW_SIDEBAR_MAX;

	/* Reports the default width in logical units. */
	return share;
}

/* Lays out the lists at the left and the grid at the right; on glass, as cards with a gap between. */
static void
view_layout(
	const struct ph_view *view,
	int width,
	int height,
	struct view_layout *layout)
{
	const struct pn_look *look;
	int gap;
	int share;

	/* Reads the gap from the shared look table. */
	look = view_look(view);
	gap = look->gap;

	/* Uses the width computed by pn_layout, falling back to the default before the first frame. */
	if (view->panes.has_layout)
		share = pn_width(&view->panes, 0U);
	else
		share = view_sidebar_default(width);

	/* Places the lists column on the left and the grid in the remaining width. */
	layout->sidebar.x = 0;
	layout->sidebar.y = 0;
	layout->sidebar.width = share;
	layout->sidebar.height = height;
	layout->content.x = share + gap;
	layout->content.y = 0;
	layout->content.width = width - share - gap;
	layout->content.height = height;
}

/* Lists the photos of the list shown; reports how many. */
static size_t
view_shown(
	const struct ph_view *view,
	size_t **indices)
{
	/* The library's list. */
	*indices = view_shown_indices;
	return ph_library_list(view->list, view->album, view_shown_indices, VIEW_LIST_MAX);
}

/* The photo an action is on: the one shown whole, else the one chosen (-1 for none). */
static long
view_target(
	const struct ph_view *view)
{
	/* Shown whole first. */
	if (view->open >= 0)
		return view->open;
	return view->chosen;
}

/*
 * The photos an action is on: the one shown whole, else the ones selected
 * in the grid, in the list's order.  Writes up to capacity of them and
 * returns how many there are.
 */
static size_t
view_targets(
	const struct ph_view *view,
	size_t *indices,
	size_t capacity)
{
	if (view->open >= 0) {
		if (capacity != 0U)
			indices[0] = (size_t)view->open;
		return 1U;
	}

	return ph_view_picked(view, indices, capacity);
}

/*
 * Asks the window to delete the photos (at most as many as one request of
 * the media library takes): their identities are copied, so a reread of the
 * library before the answer does not change what is deleted.
 */
static void
view_ask_delete(
	struct ph_view *view,
	uint64_t now_us)
{
	struct ph_photo *photos;
	char (*ids)[PH_ID_SIZE];
	char words[PH_MESSAGE_MAX];
	char number[24];
	size_t count;
	size_t targets;
	size_t index;

	/* The photos. */
	targets = view_targets(view, view_target_indices, VIEW_LIST_MAX);
	photos = ph_photos(&count);
	if (targets == 0U || view_target_indices[0] >= count) {
		ph_view_notice(view, "Select media to delete.", now_us);
		return;
	}

	if (targets > KL_SYSTEM_MEDIA_IDS_MAX) {
		(void)snprintf(number, sizeof(number), "%u", (unsigned)KL_SYSTEM_MEDIA_IDS_MAX);
		(void)kl_tr_format(words, sizeof(words), kl_tr("Up to {1} items can be deleted at once."), number, (const char *)NULL);
		ph_view_notice(view, words, now_us);
		return;
	}

	ids = malloc(targets * sizeof(ids[0]));
	if (ids == NULL) {
		ph_view_notice(view, "The media deletion could not be started.", now_us);
		return;
	}

	for (index = 0; index < targets; index++)
		memcpy(ids[index], photos[view_target_indices[index]].id, PH_ID_SIZE);

	/* Stop the slideshow while the application asks for confirmation. */
	view->slideshow = 0;
	free(view->removing);
	view->removing = ids;
	view->removing_count = targets;
	ph_log("DELETE ask count=%lu", (unsigned long)targets);
}

/* Marks the photos favourites; when all of them are already, takes the mark from them. */
static void
view_favorite(
	struct ph_view *view,
	uint64_t now_us)
{
	struct ph_photo *photos;
	char words[PH_MESSAGE_MAX];
	char number[24];
	size_t count;
	size_t targets;
	size_t index;
	size_t photo;
	int value;

	/* The photos. */
	targets = view_targets(view, view_target_indices, VIEW_LIST_MAX);
	photos = ph_photos(&count);
	if (targets == 0U || view_target_indices[0] >= count)
		return;

	/* One not marked yet means all are to be. */
	value = 0;
	for (index = 0; index < targets; index++) {
		if (!photos[view_target_indices[index]].favorite)
			value = 1;
	}

	/* Saved by the window (changed names the month the save writes). */
	for (index = 0; index < targets; index++) {
		photo = view_target_indices[index];
		if (photos[photo].favorite == value)
			continue;

		photos[photo].favorite = value;
		photos[photo].changed = 1;
		view->save = 1;
	}

	/* One photo is said by its number, several by how many. */
	if (targets == 1U) {
		ph_log("FAVORITE photo=%lu on=%d", (unsigned long)view_target_indices[0], value);
		if (value)
			ph_view_notice(view, "Added to Favorites", now_us);
		else
			ph_view_notice(view, "Removed from Favorites", now_us);
		return;
	}

	ph_log("FAVORITE count=%lu on=%d", (unsigned long)targets, value);
	(void)snprintf(number, sizeof(number), "%lu", (unsigned long)targets);
	if (value)
		(void)kl_tr_format(words, sizeof(words), kl_tr("Added {1} photos to Favorites"), number, (const char *)NULL);
	else
		(void)kl_tr_format(words, sizeof(words), kl_tr("Removed {1} photos from Favorites"), number, (const char *)NULL);
	ph_view_notice(view, words, now_us);
}

/* Turns the photos by quarter turns clockwise (3 is a quarter to the left); their pictures are turned too. */
static void
view_turn(
	struct ph_view *view,
	int step,
	uint64_t now_us)
{
	struct ph_photo *photos;
	struct ph_thumb *thumb;
	size_t count;
	size_t targets;
	size_t index;
	size_t photo;

	/* The photos. */
	(void)now_us;
	targets = view_targets(view, view_target_indices, VIEW_LIST_MAX);
	photos = ph_photos(&count);
	for (index = 0; index < targets; index++) {
		photo = view_target_indices[index];
		if (photo >= count)
			continue;

		/* Its turns, saved by the window in its month's line (the picture's file is not written). */
		photos[photo].turns = (photos[photo].turns + step) & 3;
		photos[photo].changed = 1;
		view->save = 1;
		ph_log("TURN photo=%lu turns=%d", (unsigned long)photo, photos[photo].turns);

		/* Its thumbnail. */
		if (photo < view->thumb_count) {
			thumb = &view->thumbs[photo];
			if (thumb->state == PH_THUMB_READY) {
				view_turn_image(&thumb->image, step);
				thumb->turns = photos[photo].turns;
			}
		}

		/* The one shown whole is fitted again, and its picture turned. */
		if ((long)photo == view->open)
			ph_view_fit(view);
		if ((long)photo == view->open && view->picture.pixels != NULL) {
			view_turn_image(&view->picture, step);
			view->picture_turns = photos[photo].turns;
		}
	}
}

/* Turns a picture in place by quarter turns (left as it is when there is no room). */
static void
view_turn_image(
	struct kl_image *image,
	int step)
{
	struct kl_image turned;
	int error;

	/* A new picture in place of the old. */
	error = ph_turn(image, step, &turned);
	if (error != 0)
		return;
	kl_image_release(image);
	*image = turned;
}

/*
 * Goes to a photo beside the one shown whole, or moves the choice in the
 * grid, by a step in the list shown; wrapping goes round from the end.  In
 * the grid the photo moved to is selected alone, or (extend, Shift) with
 * every photo from the range's start to it.
 */
static void
view_step(
	struct ph_view *view,
	int step,
	int wrap,
	int extend,
	uint64_t now_us)
{
	size_t *indices;
	size_t count;
	size_t index;
	long current;
	long place;

	/* The list, and where the photo is in it (before the first when it is not). */
	count = view_shown(view, &indices);
	if (count == 0U)
		return;
	current = view_target(view);
	place = -1;
	for (index = 0; index < count; index++) {
		if ((long)indices[index] == current)
			place = (long)index;
	}

	/* The step, within the list or round it. */
	if (place < 0) {
		place = 0;
	} else {
		place += step;
		if (wrap && place >= (long)count)
			place = 0;
		if (place < 0)
			place = 0;
		if (place >= (long)count)
			place = (long)count - 1;
	}

	/* Shown whole, or chosen and brought into sight. */
	if (view->open >= 0) {
		if ((long)indices[place] != view->open)
			ph_view_open(view, (long)indices[place], now_us);
		return;
	}

	/* Chosen and selected. */
	if (extend)
		ph_pick_range(view, indices, count, (long)indices[place]);
	else
		ph_pick_only(view, (long)indices[place]);
	view_log_picked(view);
	view->reveal = 1;
}

/* Starts the slideshow from the photo shown or chosen (the first of the list without one), or stops it. */
static void
view_slideshow(
	struct ph_view *view,
	uint64_t now_us)
{
	size_t *indices;
	size_t count;

	/* Playing: stops. */
	if (view->slideshow) {
		view->slideshow = 0;
		ph_log("SLIDESHOW on=0");
		return;
	}

	/* The photo it starts from. */
	count = view_shown(view, &indices);
	if (view->open < 0) {
		if (view->chosen >= 0)
			ph_view_open(view, view->chosen, now_us);
		else if (count > 0U)
			ph_view_open(view, (long)indices[0], now_us);
	}

	/* None to show. */
	if (view->open < 0)
		return;

	/* Each photo for a while, fitted (a zoom stops the slideshow). */
	ph_view_fit(view);
	view->slideshow = 1;
	view->slide_at = now_us + PH_SLIDE_US;
	ph_log("SLIDESHOW on=1 photo=%ld", view->open);
}

/* Goes back to the grid from the photo shown whole. */
static void
view_back(
	struct ph_view *view)
{
	/* The grid, the photo chosen there and selected alone. */
	if (view->open < 0)
		return;
	ph_log("BACK photo=%ld", view->open);
	ph_pick_only(view, view->open);
	view_log_picked(view);
	ph_view_fit(view);
	view->open = -1;
	view->slideshow = 0;
	view->reveal = 1;
	kl_image_release(&view->picture);
	view->picture_failed = 0;
}

/* Shows a list (an album's for PH_LIST_ALBUM) from its top. */
static void
view_choose(
	struct ph_view *view,
	int list,
	size_t album,
	uint64_t now_us)
{
	/* The same list. */
	if (view->list == list && (list != PH_LIST_ALBUM || view->album == album))
		return;

	/* Another, from the top, nothing chosen or selected. */
	view_show_list(view, list, album, now_us);
}

/* Shows a list from its top with nothing chosen, also the one already shown. */
static void
view_show_list(
	struct ph_view *view,
	int list,
	size_t album,
	uint64_t now_us)
{
	/* The list, from the top, nothing chosen or selected. */
	view->list = list;
	view->album = album;
	view->chosen = -1;
	ph_pick_none(view);
	view_log_picked(view);
	view->grid_valid = 0;
	view->anchor_valid = 0;
	kl_scroll_move_to(&view->grid_scroll, 0.0, 0.0, 0, now_us);
	ph_log("LIST list=%d album=%lu", list, (unsigned long)album);
}

/*
 * Draws the lists' column: the title, Timeline, Favorites, and the albums
 * under their label.
 */
static void
view_sidebar(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const char *words;
	struct kl_rect list;
	struct kl_rect edge;
	struct kl_rect rect;
	unsigned hit;
	size_t albums;
	size_t rows;
	size_t row;
	int y;
	int height;

	/* The column's ground and its edge (on glass, its card is drawn already). */
	if (!view->glass) {
		kl_canvas_fill(style->canvas, area, VIEW_COLOR_SIDEBAR);
		edge = *area;
		edge.x = area->x + area->width - 1;
		edge.width = 1;
		kl_canvas_fill(style->canvas, &edge, style->theme->separator);
	}

	/* The title. */
	words = kl_tr("Photos");
	(void)kl_text_draw(style->text, style->canvas, area->x + 20, area->y + 40, words, strlen(words), VIEW_TEXT_TITLE, 1, style->theme->text);

	/* The viewport, which scrolls: the two lists, the label, the albums. */
	(void)ph_albums(&albums);
	rows = albums + 2U;
	list.x = area->x;
	list.y = area->y + VIEW_TITLE;
	list.width = area->width - 1;
	list.height = area->height - VIEW_TITLE;
	view->lists_area = list;
	height = 2 * VIEW_ROW + VIEW_ALBUM_LABEL + (int)albums * VIEW_ALBUM_ROW + 8;
	kl_scroll_set_size(&view->lists_scroll, (double)list.width, (double)height, (double)list.width, (double)list.height);
	kl_ui_scroll_region(ui, VIEW_ID_LISTS, &list, &view->lists_scroll);
	kl_canvas_clip_push(style->canvas, &list);

	/* Each row. */
	y = list.y - (int)view->lists_scroll.y;
	for (row = 0; row < rows; row++) {
		/* Its place: the two lists, then the label over the albums. */
		if (row == 2U) {
			words = kl_tr("Albums");
			(void)kl_text_draw(style->text, style->canvas, list.x + 20, y + 26, words, strlen(words), VIEW_TEXT_SMALL, 1,
			    style->theme->text_secondary);
			y += VIEW_ALBUM_LABEL;
		}

		/* The row. */
		rect.x = list.x + 8;
		rect.y = y;
		rect.width = list.width - 16;
		rect.height = VIEW_ROW - 4;
		if (row >= 2U)
			rect.height = VIEW_ALBUM_ROW - 4;
		y += rect.height + 4;
		if (rect.y + rect.height < list.y || rect.y > list.y + list.height)
			continue;

		/* Its input: a click shows the list. */
		hit = kl_ui_hit(ui, VIEW_ID_LIST, (uint32_t)row, &rect);
		if ((hit & KL_HIT_CLICKED) != 0U) {
			if (row == 0U)
				view_choose(view, PH_LIST_TIMELINE, 0, now_us);
			else if (row == 1U)
				view_choose(view, PH_LIST_FAVORITES, 0, now_us);
			else
				view_choose(view, PH_LIST_ALBUM, row - 2U, now_us);
		}

		/* The row. */
		view_list_row(view, style, row, &rect, hit);
	}

	/* The rows' clip goes, and the bar shows while the list moves. */
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->lists_scroll, style->canvas, &list, style->theme, now_us);
}

/* Draws one row of the lists: Timeline and Favorites with their marks, an album with its first photo. */
static void
view_list_row(
	struct ph_view *view,
	const struct kl_style *style,
	size_t row,
	const struct kl_rect *rect,
	unsigned hit)
{
	const struct ph_album *albums;
	size_t indices[1];
	size_t album_count;
	size_t count;
	char detail[64];
	char number[24];
	const char *name;
	int selected;
	int side;
	int left;

	/* Chosen, or under the pointer. */
	albums = ph_albums(&album_count);
	selected = (row == 0U && view->list == PH_LIST_TIMELINE) || (row == 1U && view->list == PH_LIST_FAVORITES) ||
	    (row >= 2U && view->list == PH_LIST_ALBUM && view->album == row - 2U);
	if (selected)
		kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, 10.0f, style->theme->selection);
	else if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, 10.0f, style->theme->hover);

	/* Timeline: the pictures' mark and how many photos. */
	left = rect->x + 44;
	if (row == 0U) {
		kl_icon_draw(style->canvas, KL_ICON_PICTURES, (float)rect->x + 10.0f, (float)rect->y + 9.0f, 22.0f, style->theme->accent);
		(void)ph_photos(&count);
		(void)kl_text_draw_fit(style->text, style->canvas, left, rect->y + 26, kl_tr("Timeline"), VIEW_TEXT_NAME, 1, rect->width - 100, style->theme->text);
		(void)snprintf(detail, sizeof(detail), "%lu", (unsigned long)count);
		(void)kl_text_draw(style->text, style->canvas, rect->x + rect->width - 50, rect->y + 26, detail, strlen(detail), VIEW_TEXT_SMALL, 0,
		    style->theme->text_secondary);
		return;
	}

	/* Favorites: a heart and how many. */
	if (row == 1U) {
		view_heart(style->canvas, (float)rect->x + 21.0f, (float)rect->y + 20.0f, 18.0f, VIEW_COLOR_HEART);
		count = ph_library_list(PH_LIST_FAVORITES, 0, view_shown_indices, VIEW_LIST_MAX);
		(void)kl_text_draw_fit(style->text, style->canvas, left, rect->y + 26, kl_tr("Favorites"), VIEW_TEXT_NAME, 1, rect->width - 100, style->theme->text);
		(void)snprintf(detail, sizeof(detail), "%lu", (unsigned long)count);
		(void)kl_text_draw(style->text, style->canvas, rect->x + rect->width - 50, rect->y + 26, detail, strlen(detail), VIEW_TEXT_SMALL, 0,
		    style->theme->text_secondary);
		return;
	}

	/* An album: its first photo, its name and how many. */
	if (row - 2U >= album_count)
		return;
	side = rect->height - 8;
	count = ph_library_list(PH_LIST_ALBUM, row - 2U, indices, 1);
	if (count > 0U)
		view_thumb(view, style, indices[0], rect->x + 6, rect->y + 4, side, 6.0f);
	else
		kl_canvas_round(style->canvas, (float)rect->x + 6.0f, (float)rect->y + 4.0f, (float)side, (float)side, 6.0f, VIEW_COLOR_WAITING);
	name = albums[row - 2U].name;
	(void)snprintf(number, sizeof(number), "%lu", (unsigned long)albums[row - 2U].count);
	(void)kl_tr_format(detail, sizeof(detail), kl_trn("{1} photo", "{1} photos", (unsigned long)albums[row - 2U].count), number, (const char *)NULL);
	(void)kl_text_draw_fit(style->text, style->canvas, rect->x + side + 16, rect->y + 21, name, VIEW_TEXT_NAME, 1, rect->width - side - 24, style->theme->text);
	(void)kl_text_draw_fit(style->text, style->canvas, rect->x + side + 16, rect->y + 39, detail, VIEW_TEXT_SMALL, 0, rect->width - side - 24,
	    style->theme->text_secondary);
}

/*
 * Draws the grid's side: the heading (the list's name, how many, the
 * slideshow), then the photos under their months.
 */
static void
view_grid(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	uint64_t now_us)
{
	const struct ph_album *albums;
	struct ph_photo *photos;
	struct kl_rect button;
	struct kl_rect list;
	struct kl_rect cell_rect;
	size_t *indices;
	size_t album_count;
	size_t photo_count;
	size_t count;
	size_t index;
	char summary[128];
	char month_text[64];
	char number[24];
	char total_number[24];
	const char *title;
	const char *empty;
	const char *label;
	unsigned flags;
	unsigned hit;
	int columns;
	int cell;
	int month;
	int last_month;
	int column;
	int y;
	int total;
	int place_y;
	int year;
	int month_number;
	int day;
	int clicked;
	int found;
	int slideshow_width;
	int import_width;
	int title_width;
	int same_list;
	int preserve;
	int reuse_anchor;
	int done_width;
	int baseline;
	size_t length;
	size_t picked;
	double old_y;
	double delta_y;
	double target_y;

	/* A change the window made to the selection (a drag from a photo not selected) is said too. */
	view_log_picked(view);

	/* The list and its name. */
	count = view_shown(view, &indices);
	photos = ph_photos(&photo_count);
	albums = ph_albums(&album_count);
	title = kl_tr("Timeline");
	if (view->list == PH_LIST_FAVORITES)
		title = kl_tr("Favorites");
	else if (view->list == PH_LIST_ALBUM && view->album < album_count)
		title = albums[view->album].name;
	/* How many are selected once several are, or while a finger picks. */
	picked = view_picked_of(view, indices, count);
	(void)snprintf(number, sizeof(number), "%lu", (unsigned long)picked);
	(void)snprintf(total_number, sizeof(total_number), "%lu", (unsigned long)count);
	if (picked >= 2U || (view->picking && picked != 0U))
		(void)kl_tr_format(summary, sizeof(summary), kl_tr("{1} of {2} selected"), number, total_number, (const char *)NULL);
	else
		(void)kl_tr_format(summary, sizeof(summary), kl_trn("{1} photo", "{1} photos", (unsigned long)count), total_number, (const char *)NULL);

	/* Reserves room for the heading buttons so long titles never overlap them. */
	slideshow_width = kl_button_width(style, kl_tr("Slideshow"));
	import_width = kl_button_width(style, kl_tr("Import"));
	done_width = 0;
	if (view->picking)
		done_width = kl_button_width(style, kl_tr("Done")) + 8;
	title_width = area->width - 2 * VIEW_MARGIN - slideshow_width - import_width - done_width - 20;
	if (title_width < 0)
		title_width = 0;

	/* The heading. */
	(void)kl_text_draw_fit(style->text, style->canvas, area->x + VIEW_MARGIN, area->y + 36, title, VIEW_TEXT_TITLE, 1, title_width, style->theme->text);
	(void)kl_text_draw(style->text, style->canvas, area->x + VIEW_MARGIN, area->y + 56, summary, strlen(summary), VIEW_TEXT_SMALL, 0,
	    style->theme->text_secondary);
	button.width = slideshow_width;
	button.height = 30;
	button.x = area->x + area->width - VIEW_MARGIN - button.width;
	button.y = area->y + 22;
	flags = KL_BUTTON_PRIMARY;
	if (count == 0U)
		flags |= KL_BUTTON_DISABLED;
	clicked = kl_button(ui, style, VIEW_ID_SLIDESHOW, &button, kl_tr("Slideshow"), flags);
	if (clicked && count > 0U) {
		kl_ui_clear_focus(ui);
		ph_view_action(view, PH_ACTION_SLIDESHOW, now_us);
	}

	/* Import, beside it: the folder of a photo chosen. */
	button.width = import_width;
	button.x -= button.width + 8;
	clicked = kl_button(ui, style, VIEW_ID_IMPORT, &button, kl_tr("Import"), 0U);
	if (clicked) {
		kl_ui_clear_focus(ui);
		ph_view_action(view, PH_ACTION_IMPORT_FOLDER, now_us);
	}

	/* Done ends a finger's picking; the photos selected stay. */
	if (view->picking) {
		button.width = done_width - 8;
		button.x -= button.width + 8;
		clicked = kl_button(ui, style, VIEW_ID_DONE, &button, kl_tr("Done"), 0U);
		if (clicked) {
			kl_ui_clear_focus(ui);
			view->picking = 0;
		}
	}

	/* Nothing to show. */
	if (count == 0U) {
		view->grid_valid = 0;
		view->anchor_valid = 0;
		view->long_pressed = 0;
		empty = kl_tr("No photos yet. Drop photos or folders here, or press Import to choose a folder.");
		if (view->list == PH_LIST_FAVORITES)
			empty = kl_tr("No favorites yet. Select a photo and press F to add it.");
		else if (view->list == PH_LIST_ALBUM)
			empty = kl_tr("No photos in this album yet. Select a photo in Timeline and press A to add it.");

		/* What there is to do, on as many lines as the width asks for. */
		baseline = area->y + VIEW_HEADER + 40;
		while (empty[0] != '\0') {
			length = kl_text_break(style->text, empty, VIEW_TEXT_NAME, 0, area->width - 2 * VIEW_MARGIN);
			if (length == 0U)
				break;
			(void)kl_text_draw(style->text, style->canvas, area->x + VIEW_MARGIN, baseline, empty, length, VIEW_TEXT_NAME, 0, style->theme->text_faint);
			baseline += VIEW_EMPTY_LINE;

			/* The next line starts after the spaces between the two. */
			empty += length;
			while (empty[0] == ' ')
				empty++;
		}

		/* An empty library offers the folder most people keep their pictures in, with one press. */
		if (view->list != PH_LIST_FAVORITES && view->list != PH_LIST_ALBUM) {
			button.x = area->x + VIEW_MARGIN;
			button.y = baseline - VIEW_EMPTY_LINE + 18;
			label = kl_tr("Import My Pictures Folder");
			button.width = kl_button_width(style, label);
			clicked = kl_button(ui, style, VIEW_ID_PICTURES, &button, label, 0U);
			if (clicked) {
				kl_ui_clear_focus(ui);
				ph_view_action(view, PH_ACTION_IMPORT_PICTURES, now_us);
			}
		}

		/* No grid. */
		return;
	}

	/* The viewport, which scrolls, and the cells' size. */
	list.x = area->x;
	list.y = area->y + VIEW_HEADER;
	list.width = area->width;
	list.height = area->height - VIEW_HEADER;
	columns = view_grid_columns(list.width, &cell);
	view->columns = columns;
	total = view_grid_place(indices, count, columns, cell, count, &place_y);

	/* Checks whether the shown photo list matches the previous frame before resizing scroll bounds. */
	same_list = 0;
	if (view->grid_valid &&
	    view->grid_list == view->list &&
	    view->grid_album == view->album &&
	    view->grid_generation == view->generation &&
	    view->grid_count == count)
		same_list = 1;
	if (!same_list)
		view->anchor_valid = 0;

	/* Samples the scroll offset and visible anchor before kl_scroll_set_size clamps it. */
	old_y = view->grid_scroll.y;
	delta_y = fabs(old_y - view->anchor_y);
	preserve = 0;
	if (same_list &&
	    !view->reveal &&
	    list.width != view->grid_width &&
	    view->grid_columns > 0 &&
	    view->grid_cell > 0)
		preserve = 1;

	/* Preserves or refreshes the anchor photo on width changes, and clears it after manual scrolling. */
	if (preserve) {
		/* Keeps the same anchor photo across consecutive resizes while the user has not scrolled. */
		reuse_anchor = 0;
		if (view->anchor_valid &&
		    view->anchor_place < count &&
		    delta_y < 0.01)
			reuse_anchor = 1;

		/* Computes a fresh anchor photo when none is active or the user scrolled since the last resize. */
		if (!reuse_anchor) {
			view_grid_first(indices,
					count,
					view->grid_columns,
					view->grid_cell,
					old_y,
					&view->anchor_place,
					&view->anchor_fraction,
					&view->anchor_above);
			view->anchor_valid = 1;
		}
	} else if (!view->reveal &&
		   view->anchor_valid &&
		   delta_y >= 0.01) {
		/* Forgets a stale anchor once the user scrolls to a new position. */
		view->anchor_valid = 0;
	}

	/* The photo chosen brought into sight. */
	if (view->reveal) {
		view->reveal = 0;
		view->anchor_valid = 0;
		found = 0;
		for (index = 0; index < count && !found; index++) {
			if ((long)indices[index] != view->chosen)
				continue;
			found = 1;
			(void)view_grid_place(indices, count, columns, cell, index, &place_y);
			if ((double)place_y < view->grid_scroll.y)
				kl_scroll_move_to(&view->grid_scroll, 0.0, (double)place_y - VIEW_MONTH, 0, now_us);
			else if ((double)(place_y + cell) > view->grid_scroll.y + (double)list.height)
				kl_scroll_move_to(&view->grid_scroll, 0.0, (double)(place_y + cell + VIEW_CELL_GAP - list.height), 0, now_us);
		}
	}

	/* The content and its viewport. */
	kl_scroll_set_size(&view->grid_scroll, (double)list.width, (double)total, (double)list.width, (double)list.height);

	/* Moves directly to the anchor photo's new position after updating scroll bounds. */
	if (preserve) {
		(void)view_grid_place(indices, count, columns, cell, view->anchor_place, &place_y);
		target_y = (double)place_y + view->anchor_above + view->anchor_fraction * (double)cell;
		kl_scroll_move_to(&view->grid_scroll, 0.0, target_y, 0, 0);
		view->anchor_y = view->grid_scroll.y;
	}

	/* Remembers this frame's grid layout for the next width change. */
	view->grid_valid = 1;
	view->grid_list = view->list;
	view->grid_album = view->album;
	view->grid_generation = view->generation;
	view->grid_count = count;
	view->grid_width = list.width;
	view->grid_columns = columns;
	view->grid_cell = cell;
	kl_ui_scroll_region(ui, VIEW_ID_GRID, &list, &view->grid_scroll);
	kl_canvas_clip_push(style->canvas, &list);

	/* The empty part of the grid, under the cells: a click there takes the selection away. */
	hit = kl_ui_hit(ui, VIEW_ID_GROUND, 0U, &list);
	if ((hit & KL_HIT_CLICKED) != 0U) {
		view->chosen = -1;
		ph_pick_none(view);
		view_log_picked(view);
	}

	/* Each photo, under its month's heading. */
	y = list.y + 4 - (int)view->grid_scroll.y;
	last_month = -1;
	column = 0;
	for (index = 0; index < count; index++) {
		/* A new month: a new row under its heading. */
		month = view_month(photos[indices[index]].taken);
		if (month != last_month) {
			if (column != 0)
				y += cell + VIEW_CELL_GAP;
			column = 0;
			last_month = month;
			if (y + VIEW_MONTH >= list.y && y <= list.y + list.height) {
				ph_time_split(photos[indices[index]].taken, &year, &month_number, &day);
				view_month_heading(month_number, year, month_text, sizeof(month_text));
				(void)kl_text_draw(style->text, style->canvas, list.x + VIEW_MARGIN, y + 28, month_text, strlen(month_text), VIEW_TEXT_HEADING, 1,
				    style->theme->text);
			}

			/* Below the heading. */
			y += VIEW_MONTH;
		}

		/* The cell; one out of the viewport is not drawn. */
		cell_rect.x = list.x + VIEW_MARGIN + column * (cell + VIEW_CELL_GAP);
		cell_rect.y = y;
		cell_rect.width = cell;
		cell_rect.height = cell;
		column++;
		if (column == columns) {
			column = 0;
			y += cell + VIEW_CELL_GAP;
		}

		/* Out of sight. */
		if (cell_rect.y + cell < list.y || cell_rect.y > list.y + list.height)
			continue;

		/* Its input: a click selects, a double click or a tap shows it whole, a press held may become a drag out. */
		hit = kl_ui_hit(ui, VIEW_ID_CELL, (uint32_t)indices[index], &cell_rect);
		if ((hit & KL_HIT_ACTIVE) != 0U)
			view_drag_arm(view, ui, (long)indices[index]);
		if ((hit & KL_HIT_CLICKED) != 0U)
			view_click(view, indices, count, indices[index], hit, now_us);
		if (view->long_pressed)
			view_long_take(view, indices[index], &cell_rect, &list);

		/* The cell. */
		view_cell(view, style, indices[index], &cell_rect, hit);
	}

	/* A long press beside the cells selects nothing. */
	view->long_pressed = 0;

	/* The cells' clip goes, and the bar shows while the grid moves. */
	kl_canvas_clip_pop(style->canvas);
	(void)kl_scroll_draw_bars(&view->grid_scroll, style->canvas, &list, style->theme, now_us);
}

/* Reports how many columns fit a width and the cells' side. */
static int
view_grid_columns(
	int width,
	int *cell)
{
	int inner;
	int columns;

	/* The cells near their size, filling the width. */
	inner = width - 2 * VIEW_MARGIN;
	columns = (inner + VIEW_CELL_GAP) / (VIEW_CELL + VIEW_CELL_GAP);
	if (columns < 1)
		columns = 1;
	*cell = (inner - (columns - 1) * VIEW_CELL_GAP) / columns;
	if (*cell < 16)
		*cell = 16;
	return columns;
}

/* Finds the first visible photo at scroll_y and its vertical offset within or above its cell. */
static void
view_grid_first(
	const size_t *indices,
	size_t count,
	int columns,
	int cell,
	double scroll_y,
	size_t *place_out,
	double *fraction_out,
	double *above_out)
{
	struct ph_photo *photos;
	size_t photo_count;
	size_t index;
	int month;
	int last_month;
	int column;
	int at;

	/* Defaults to the first photo when the list is empty or malformed. */
	*place_out = 0U;
	*fraction_out = 0.0;
	*above_out = 0.0;
	if (count == 0U || columns <= 0 || cell <= 0)
		return;

	/* Walks the previous grid layout to find the first cell reaching below scroll_y. */
	photos = ph_photos(&photo_count);
	at = 4;
	last_month = -1;
	column = 0;
	for (index = 0U; index < count; index++) {
		month = view_month(photos[indices[index]].taken);
		if (month != last_month) {
			if (column != 0)
				at += cell + VIEW_CELL_GAP;
			column = 0;
			last_month = month;
			at += VIEW_MONTH;
		}

		/* Records the first visible photo and either its cell fraction or fixed heading offset. */
		if ((double)(at + cell) > scroll_y) {
			*place_out = index;
			if (scroll_y < (double)at) {
				*fraction_out = 0.0;
				*above_out = scroll_y - (double)at;
			} else {
				*fraction_out = (scroll_y - (double)at) / (double)cell;
				*above_out = 0.0;
			}
			return;
		}

		/* Advances to the next cell in the grid. */
		column++;
		if (column == columns) {
			column = 0;
			at += cell + VIEW_CELL_GAP;
		}
	}

	/* Falls back to the bottom of the last photo if scrolled into the trailing margin. */
	*place_out = count - 1U;
	*fraction_out = 1.0;
	*above_out = 0.0;
}

/*
 * Lays out the grid as it is drawn: the top of the cell of a place in the
 * list (the content's top 0; any place past the end gives nothing), and
 * returns the content's height.
 */
static int
view_grid_place(
	const size_t *indices,
	size_t count,
	int columns,
	int cell,
	size_t place,
	int *y)
{
	struct ph_photo *photos;
	size_t photo_count;
	size_t index;
	int month;
	int last_month;
	int column;
	int at;

	/* Each photo, as view_grid places it. */
	photos = ph_photos(&photo_count);
	at = 4;
	last_month = -1;
	column = 0;
	*y = 0;
	for (index = 0; index < count; index++) {
		month = view_month(photos[indices[index]].taken);
		if (month != last_month) {
			if (column != 0)
				at += cell + VIEW_CELL_GAP;
			column = 0;
			last_month = month;
			at += VIEW_MONTH;
		}

		/* The place asked for. */
		if (index == place)
			*y = at;
		column++;
		if (column == columns) {
			column = 0;
			at += cell + VIEW_CELL_GAP;
		}
	}

	/* The height, the last row's and a margin. */
	if (column != 0)
		at += cell + VIEW_CELL_GAP;
	return at + VIEW_MARGIN;
}

/* The month of a time as one number (the year's months counted). */
static int
view_month(
	ph_time when)
{
	int year;
	int month;
	int day;

	/* Split. */
	ph_time_split(when, &year, &month, &day);
	return year * 12 + month - 1;
}

/* Draws a cell: its thumbnail, the choice around it and a heart on a favourite. */
static void
view_cell(
	struct ph_view *view,
	const struct kl_style *style,
	size_t photo,
	const struct kl_rect *rect,
	unsigned hit)
{
	struct ph_photo *photos;
	size_t count;

	/* The thumbnail. */
	view_thumb(view, style, photo, rect->x, rect->y, rect->width, 4.0f);

	/* Under the pointer: lighter. */
	if ((hit & KL_HIT_HOT) != 0U)
		kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, 4.0f, KL_RGBA(0xffffff, 0x30));

	/* A favourite: a heart in its corner. */
	photos = ph_photos(&count);
	if (photo < count && photos[photo].favorite) {
		view_heart(style->canvas, (float)rect->x + 15.0f, (float)(rect->y + rect->height) - 14.0f, 18.0f, VIEW_COLOR_WHITE);
		view_heart(style->canvas, (float)rect->x + 15.0f, (float)(rect->y + rect->height) - 14.0f, 14.0f, VIEW_COLOR_HEART);
	}

	/* Selected: a ring of the accent and a check mark at its top right. */
	if (photo < view->thumb_count && view->picked[photo] != 0) {
		kl_canvas_round_border(style->canvas, (float)rect->x - 2.0f, (float)rect->y - 2.0f, (float)rect->width + 4.0f, (float)rect->height + 4.0f, 6.0f, 3.0f,
		    style->theme->accent);
		view_pick_mark(style, (float)(rect->x + rect->width) - VIEW_PICK_INSET, (float)rect->y + VIEW_PICK_INSET);
		return;
	}

	/* Only where the keys are (taken out of the selection): a thin ring. */
	if ((long)photo == view->chosen) {
		kl_canvas_round_border(style->canvas, (float)rect->x - 2.0f, (float)rect->y - 2.0f, (float)rect->width + 4.0f, (float)rect->height + 4.0f, 6.0f, 1.5f,
		    style->theme->accent);
	}
}

/* Draws the mark of a selected photo: a circle of the accent with a white check. */
static void
view_pick_mark(
	const struct kl_style *style,
	float cx,
	float cy)
{
	/* The circle, then the check's two strokes. */
	kl_canvas_circle(style->canvas, cx, cy, VIEW_PICK_RADIUS, style->theme->accent);
	kl_canvas_line(style->canvas, cx - 4.5f, cy + 0.5f, cx - 1.0f, cy + 4.0f, 2.0f, VIEW_COLOR_WHITE);
	kl_canvas_line(style->canvas, cx - 1.0f, cy + 4.0f, cx + 5.0f, cy - 3.5f, 2.0f, VIEW_COLOR_WHITE);
}

/* Draws a photo's thumbnail in a square (a grey square while it is made, asked for). */
static void
view_thumb(
	struct ph_view *view,
	const struct kl_style *style,
	size_t photo,
	int x,
	int y,
	int side,
	float radius)
{
	struct ph_thumb *thumb;

	/* A photo the view has a place for. */
	if (photo >= view->thumb_count)
		return;
	thumb = &view->thumbs[photo];
	thumb->drawn = view->frame;

	/* The picture. */
	if (thumb->state == PH_THUMB_READY) {
		kl_canvas_image(style->canvas, &thumb->image, (float)x, (float)y, (float)side, (float)side, radius, 1.0f);
		return;
	}

	/* Waiting, or a picture that cannot be made. */
	kl_canvas_round(style->canvas, (float)x, (float)y, (float)side, (float)side, radius, VIEW_COLOR_WAITING);

	/* A video: the films' icon, and the play mark at the bottom left as the media picker draws it. */
	if (thumb->state == PH_THUMB_VIDEO) {
		kl_icon_draw(style->canvas, KL_ICON_MOVIES, (float)x + (float)side * 0.3f, (float)y + (float)side * 0.3f, (float)side * 0.4f,
		    style->theme->text_faint);
		view_video_mark(style, x, y, side);
		return;
	}

	/* A picture that cannot be made. */
	if (thumb->state == PH_THUMB_FAILED) {
		kl_icon_draw(style->canvas, KL_ICON_PICTURE, (float)x + (float)side * 0.3f, (float)y + (float)side * 0.3f, (float)side * 0.4f,
		    style->theme->text_faint);
		return;
	}

	/* Asked for. */
	view_want(view, photo);
}

/* Draws a video's mark at the bottom left of its square: a play triangle on a dark chip. */
static void
view_video_mark(
	const struct kl_style *style,
	int x,
	int y,
	int side)
{
	float points[6];
	float left;
	float top;

	/* The chip. */
	left = (float)x + 6.0f;
	top = (float)(y + side) - 26.0f;
	kl_canvas_round(style->canvas, left, top, 30.0f, 20.0f, 6.0f, VIEW_COLOR_VIDEO);

	/* The triangle, pointing right. */
	points[0] = left + 11.0f;
	points[1] = top + 5.0f;
	points[2] = left + 11.0f;
	points[3] = top + 15.0f;
	points[4] = left + 20.0f;
	points[5] = top + 10.0f;
	kl_canvas_polygon(style->canvas, points, 3, VIEW_COLOR_WHITE);
}

/*
 * Draws the photo shown whole: the bar at the top (Back, its name and
 * date, the slideshow, the turns, the favourite), the picture fitted to
 * the window, the buttons to the photos beside it, and where it is in the
 * list.
 */
static void
view_whole(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	struct ph_photo *photos;
	struct ph_thumb *thumb;
	const struct kl_image *image;
	struct kl_rect whole;
	struct kl_rect button;
	struct kl_rect picture_rect;
	unsigned hit;
	size_t *indices;
	size_t count;
	size_t shown;
	size_t index;
	char date[128];
	char where[48];
	char number[24];
	char total_number[24];
	const char *words;
	const char *label;
	long photo;
	double scale;
	double across;
	double down;
	int area_width;
	int area_height;
	int draw_width;
	int draw_height;
	int clicked;
	int right;
	int place;
	int twice;
	double zoomed_left;
	double zoomed_top;
	double zoomed_width;
	double zoomed_height;
	double pointer_x;
	double pointer_y;
	int percent;

	/* The ground. */
	whole.x = 0;
	whole.y = 0;
	whole.width = width;
	whole.height = height;
	kl_canvas_fill(style->canvas, &whole, VIEW_COLOR_DARK);
	photos = ph_photos(&count);
	photo = view->open;
	if (photo < 0 || (size_t)photo >= count)
		return;

	/* The picture: the whole one, else its thumbnail for now. */
	image = NULL;
	if (view->picture.pixels != NULL) {
		image = &view->picture;
	} else if ((size_t)photo < view->thumb_count) {
		thumb = &view->thumbs[photo];
		thumb->drawn = view->frame;
		if (thumb->state == PH_THUMB_READY)
			image = &thumb->image;
	}

	/* Fitted to the space between the bars; zoomed, the window's width is taken too (zoom.c). */
	area_width = width - 2 * (VIEW_SIDE_BUTTON * 2 + 24);
	area_height = height - VIEW_TOP - VIEW_BOTTOM;
	view->area_x = 0.0;
	view->area_y = (double)VIEW_TOP;
	view->area_width = (double)width;
	view->area_height = (double)area_height;
	view->fit_width = 0.0;
	view->fit_height = 0.0;
	if (image != NULL && area_width > 0 && area_height > 0) {
		across = (double)area_width / (double)image->width;
		down = (double)area_height / (double)image->height;
		scale = across;
		if (down < scale)
			scale = down;
		if (image == &view->picture && scale > 1.0 && view->picture.width < PH_VIEW_SIDE && view->picture.height < PH_VIEW_SIDE)
			scale = 1.0;
		draw_width = (int)((double)image->width * scale);
		draw_height = (int)((double)image->height * scale);

		/* A picture that cannot be shown is not zoomed. */
		if (!view->picture_failed) {
			view->fit_width = (double)draw_width;
			view->fit_height = (double)draw_height;
		}

		/* The part of the picture drawn, for its input: fitted, or zoomed and cut to the area. */
		picture_rect.x = (width - draw_width) / 2;
		picture_rect.y = VIEW_TOP + (area_height - draw_height) / 2;
		picture_rect.width = draw_width;
		picture_rect.height = draw_height;
		if (view->zoom > 1.0 && view->fit_width > 0.0) {
			/* The slideshow stops at a zoom. */
			if (view->slideshow) {
				view->slideshow = 0;
				ph_log("SLIDESHOW on=0");
			}

			ph_view_place(view, &zoomed_left, &zoomed_top, &zoomed_width, &zoomed_height);
			picture_rect.x = 0;
			picture_rect.y = VIEW_TOP;
			picture_rect.width = width;
			picture_rect.height = area_height;
			kl_canvas_clip_push(style->canvas, &picture_rect);
			kl_canvas_image(style->canvas, image, (float)zoomed_left, (float)zoomed_top, (float)zoomed_width, (float)zoomed_height, 0.0f, 1.0f);
			kl_canvas_clip_pop(style->canvas);
			if (zoomed_width < (double)width) {
				picture_rect.x = (int)zoomed_left;
				picture_rect.width = (int)zoomed_width;
			}
			if (zoomed_height < (double)area_height) {
				picture_rect.y = (int)zoomed_top;
				picture_rect.height = (int)zoomed_height;
			}
		} else {
			kl_canvas_image(style->canvas, image, (float)picture_rect.x, (float)picture_rect.y, (float)draw_width, (float)draw_height, 0.0f, 1.0f);
		}

		/*
		 * A press held on the picture may become a drag of the photo out of
		 * the window.  The picture draws the same with the
		 * pointer on it, so the pointer coming and going draws nothing
		 * again (a whole picture scaled again for each pass between it and
		 * a button was slow on the Pi 4).
		 */
		hit = kl_ui_hit_still(ui, VIEW_ID_PICTURE, (uint32_t)photo, &picture_rect);
		if ((hit & KL_HIT_ACTIVE) != 0U && view->zoom <= 1.0)
			view_drag_arm(view, ui, photo);

		/* A zoomed picture is dragged about instead (main.c follows the pointer). */
		if ((hit & KL_HIT_ACTIVE) != 0U && view->zoom > 1.0 && view->button_held) {
			view->drag_armed = 0;
			if (!view->panning) {
				view->panning = 1;
				kl_ui_pointer(ui, &view->pan_x, &view->pan_y);
			}
		} else {
			view->panning = 0;
		}

		/* A tap that only stopped a glide is no half of a double tap: neither it nor the next one. */
		twice = 0;
		if ((hit & KL_HIT_CLICKED) != 0U) {
			if ((hit & KL_HIT_DOUBLE) != 0U && !view->tap_caught && !view->tap_spent)
				twice = 1;
			view->tap_spent = view->tap_caught;
		}

		/* A double click or tap: twice the size about that place, or back to fitted. */
		if (twice) {
			kl_ui_pointer(ui, &pointer_x, &pointer_y);
			if (view->zoom > 1.0)
				ph_view_fit(view);
			else
				ph_view_zoom(view, VIEW_DOUBLE_ZOOM, pointer_x, pointer_y);
		}
	} else if (view->picture_failed) {
		words = kl_tr("This photo cannot be shown.");
		(void)kl_text_draw(style->text, style->canvas, width / 2 - 120, height / 2, words, strlen(words),
		    VIEW_TEXT_NAME, 0, VIEW_COLOR_PALE);
	}

	/* The picture asked for. */
	if (view->picture.pixels == NULL && !view->picture_failed)
		view_want(view, (size_t)photo);

	/* Back. */
	button.x = 12;
	button.y = 13;
	label = kl_tr("Back");
	button.width = kl_button_width(style, label);
	button.height = 30;
	clicked = kl_button(ui, style, VIEW_ID_BACK, &button, label, 0U);
	if (clicked) {
		kl_ui_clear_focus(ui);
		view_back(view);
		return;
	}

	/* Its name and date. */
	view_date(photos[photo].taken, date, sizeof(date));
	(void)kl_text_draw_fit(style->text, style->canvas, button.x + button.width + 16, 26, photos[photo].name, VIEW_TEXT_NAME, 1, width / 3,
	    VIEW_COLOR_WHITE);
	(void)kl_text_draw(style->text, style->canvas, button.x + button.width + 16, 44, date, strlen(date), VIEW_TEXT_SMALL, 0, VIEW_COLOR_PALE);

	/* At the right: the favourite, the turns, the slideshow. */
	right = width - 12;
	label = kl_tr("Favorite");
	if (photos[photo].favorite)
		label = kl_tr("Unfavorite");
	button.width = kl_button_width(style, label);
	right -= button.width;
	button.x = right;
	clicked = kl_button(ui, style, VIEW_ID_FAVORITE, &button, label, 0U);
	if (clicked) {
		kl_ui_clear_focus(ui);
		view_favorite(view, now_us);
	}

	/* Rotate Right. */
	label = kl_tr("Rotate Right");
	button.width = kl_button_width(style, label);
	right -= button.width + 8;
	button.x = right;
	clicked = kl_button(ui, style, VIEW_ID_RIGHT, &button, label, 0U);
	if (clicked) {
		kl_ui_clear_focus(ui);
		view_turn(view, 1, now_us);
	}

	/* Rotate Left. */
	label = kl_tr("Rotate Left");
	button.width = kl_button_width(style, label);
	right -= button.width + 8;
	button.x = right;
	clicked = kl_button(ui, style, VIEW_ID_LEFT, &button, label, 0U);
	if (clicked) {
		kl_ui_clear_focus(ui);
		view_turn(view, 3, now_us);
	}

	/* The slideshow. */
	label = kl_tr("Slideshow");
	if (view->slideshow)
		label = kl_tr("Stop");
	button.width = kl_button_width(style, label);
	right -= button.width + 8;
	button.x = right;
	clicked = kl_button(ui, style, VIEW_ID_PLAY, &button, label, KL_BUTTON_PRIMARY);
	if (clicked) {
		kl_ui_clear_focus(ui);
		view_slideshow(view, now_us);
	}

	/* The photos beside it. */
	clicked = view_side_button(ui, style, VIEW_ID_PREVIOUS, VIEW_SIDE_BUTTON + 12, VIEW_TOP + area_height / 2, KL_ICON_BACK);
	if (clicked)
		view_step(view, -1, 0, 0, now_us);
	clicked = view_side_button(ui, style, VIEW_ID_NEXT, width - VIEW_SIDE_BUTTON - 12, VIEW_TOP + area_height / 2, KL_ICON_FORWARD);
	if (clicked)
		view_step(view, 1, 0, 0, now_us);

	/* Where it is in the list. */
	shown = view_shown(view, &indices);
	place = 0;
	for (index = 0; index < shown; index++) {
		if ((long)indices[index] == view->open)
			place = (int)index + 1;
	}

	/* The words. */
	(void)snprintf(number, sizeof(number), "%d", place);
	(void)snprintf(total_number, sizeof(total_number), "%lu", (unsigned long)shown);
	if (place > 0)
		(void)kl_tr_format(where, sizeof(where), kl_tr("{1} of {2}"), number, total_number, (const char *)NULL);
	else
		(void)snprintf(where, sizeof(where), "%s", photos[photo].name);

	/* The zoom beside it, in times the fitted size. */
	percent = (int)(view->zoom * 100.0 + 0.5);
	if (view->zoom > 1.0)
		(void)snprintf(where + strlen(where), sizeof(where) - strlen(where), "  %d%%", percent);
	view_log_zoom(view);
	draw_width = kl_text_width(style->text, where, strlen(where), VIEW_TEXT_SMALL, 0);
	(void)kl_text_draw(style->text, style->canvas, (width - draw_width) / 2, height - 14, where, strlen(where), VIEW_TEXT_SMALL, 0, VIEW_COLOR_PALE);
}

/* Draws a round button with an icon at its centre; nonzero when it was clicked. */
static int
view_side_button(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	int cx,
	int cy,
	enum kl_icon icon)
{
	struct kl_rect rect;
	unsigned hit;
	kl_color ground;

	/* Its square and input. */
	rect.x = cx - VIEW_SIDE_BUTTON;
	rect.y = cy - VIEW_SIDE_BUTTON;
	rect.width = VIEW_SIDE_BUTTON * 2;
	rect.height = VIEW_SIDE_BUTTON * 2;
	hit = kl_ui_hit(ui, id, 0, &rect);

	/* The circle, lighter under the pointer, and the icon. */
	ground = KL_RGBA(0xffffff, 0x22);
	if ((hit & KL_HIT_HOT) != 0U)
		ground = KL_RGBA(0xffffff, 0x44);
	kl_canvas_circle(style->canvas, (float)cx, (float)cy, (float)VIEW_SIDE_BUTTON, ground);
	kl_icon_draw(style->canvas, icon, (float)cx - 10.0f, (float)cy - 10.0f, 20.0f, VIEW_COLOR_WHITE);
	return (hit & KL_HIT_CLICKED) != 0U;
}

/* Draws a heart of a size centred on a point: two circles over a point. */
static void
view_heart(
	struct kl_canvas *canvas,
	float cx,
	float cy,
	float size,
	kl_color color)
{
	float points[6];
	float radius;

	/* The two lobes. */
	radius = size * 0.27f;
	kl_canvas_circle(canvas, cx - radius * 0.9f, cy - size * 0.12f, radius, color);
	kl_canvas_circle(canvas, cx + radius * 0.9f, cy - size * 0.12f, radius, color);

	/* The point below. */
	points[0] = cx - radius * 1.85f;
	points[1] = cy - size * 0.02f;
	points[2] = cx + radius * 1.85f;
	points[3] = cy - size * 0.02f;
	points[4] = cx;
	points[5] = cy + size * 0.42f;
	kl_canvas_polygon(canvas, points, 3, color);
}

/* Writes a date as its month's name, day and year with the time. */
static void
view_date(
	ph_time when,
	char *text,
	size_t size)
{
	char day_number[24];
	char year_number[24];
	long seconds;
	size_t length;
	int year;
	int month;
	int day;

	/* The day and the time of day. */
	ph_time_split(when, &year, &month, &day);
	seconds = (long)(when % 86400);
	if (seconds < 0)
		seconds += 86400;
	(void)snprintf(day_number, sizeof(day_number), "%d", day);
	(void)snprintf(year_number, sizeof(year_number), "%d", year);
	(void)kl_tr_format(text, size, kl_trc("date", "{1} {2}, {3}"), kl_trc("day", view_months[month - 1]), day_number, year_number, (const char *)NULL);
	length = strlen(text);
	(void)snprintf(text + length, size - length, "  %02ld:%02ld", seconds / 3600, seconds / 60 % 60);
}

/* A month's heading over its photos, in the user's language. */
static void
view_month_heading(
	int month,
	int year,
	char *text,
	size_t size)
{
	char year_number[24];

	/* The month's name and the year. */
	(void)snprintf(year_number, sizeof(year_number), "%d", year);
	(void)kl_tr_format(text, size, kl_trc("date", "{1} {2}"), kl_tr(view_months[month - 1]), year_number, (const char *)NULL);
}

/* Lists a photo whose picture the view wants (once a frame, as many as there is room for). */
static void
view_want(
	struct ph_view *view,
	size_t photo)
{
	size_t index;

	/* Already listed. */
	for (index = 0; index < view->want_count; index++) {
		if (view->wants[index] == photo)
			return;
	}

	/* Listed. */
	if (view->want_count < PH_WANTS_MAX) {
		view->wants[view->want_count] = photo;
		view->want_count++;
	}
}

/* Makes room for a thumbnail: when too many are kept, the one drawn longest ago (not this frame) goes. */
static void
view_keep(
	struct ph_view *view)
{
	struct ph_thumb *thumb;
	size_t oldest;
	size_t index;
	uint64_t drawn;

	/* Room left. */
	if (view->kept < PH_THUMBS_KEPT)
		return;

	/* The one drawn longest ago. */
	oldest = view->thumb_count;
	drawn = view->frame;
	for (index = 0; index < view->thumb_count; index++) {
		thumb = &view->thumbs[index];
		if (thumb->state == PH_THUMB_READY && thumb->drawn < drawn) {
			drawn = thumb->drawn;
			oldest = index;
		}
	}

	/* It goes (made again when it is drawn again). */
	if (oldest == view->thumb_count)
		return;
	kl_image_release(&view->thumbs[oldest].image);
	view->thumbs[oldest].state = PH_THUMB_NONE;
	view->kept--;
}

/* Frees the thumbnails kept. */
static void
view_drop_thumbs(
	struct ph_view *view)
{
	size_t index;

	/* Each one. */
	for (index = 0; index < view->thumb_count; index++) {
		kl_image_release(&view->thumbs[index].image);
		view->thumbs[index].state = PH_THUMB_NONE;
	}

	/* None kept. */
	view->kept = 0;
}

/*
 * Draws the album card: for adding, the albums (a click adds the photos to
 * one) and a field for a new album's name with New Album; for a new album
 * or a new name, the field alone with Create or Rename.  Enter does the
 * same as the button, Esc and Cancel close the card.
 */
static void
view_card(
	struct ph_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	struct ph_album *albums;
	struct kl_rect whole;
	struct kl_rect card;
	struct kl_rect row;
	char label[PH_NAME_MAX + 32];
	char heading[PH_MESSAGE_MAX];
	char number[24];
	const char *button;
	const char *placeholder;
	size_t targets;
	size_t count;
	size_t shown;
	size_t index;
	unsigned changes;
	int clicked;
	int submit;

	/* The view dimmed, the card in its middle; only adding lists the albums. */
	albums = ph_albums(&count);
	shown = 0U;
	if (view->card_kind == PH_CARD_ADD)
		shown = count;
	if (shown > VIEW_CARD_ALBUMS)
		shown = VIEW_CARD_ALBUMS;
	whole.x = 0;
	whole.y = 0;
	whole.width = width;
	whole.height = height;
	kl_canvas_fill(style->canvas, &whole, KL_RGBA(0x000000, 0x60));
	card.width = VIEW_CARD_WIDTH;
	card.height = 160 + (int)shown * VIEW_CARD_ROW;
	card.x = (width - card.width) / 2;
	card.y = (height - card.height) / 2;
	kl_canvas_shadow(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, 18.0f, KL_RGBA(0x000000, 0x50));
	kl_canvas_round(style->canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 14.0f, VIEW_COLOR_SURFACE);
	targets = 1U;
	if (view->open < 0)
		targets = view_targets(view, view_target_indices, VIEW_LIST_MAX);
	(void)snprintf(heading, sizeof(heading), "%s", kl_tr("Add to Album"));
	(void)snprintf(number, sizeof(number), "%lu", (unsigned long)targets);
	if (targets > 1U)
		(void)kl_tr_format(heading, sizeof(heading), kl_tr("Add {1} Photos to Album"), number, (const char *)NULL);
	button = kl_tr("New Album");
	placeholder = kl_tr("New album name");
	if (view->card_kind == PH_CARD_NEW) {
		(void)snprintf(heading, sizeof(heading), "%s", kl_tr("New Album"));
		button = kl_tr("Create");
	} else if (view->card_kind == PH_CARD_RENAME) {
		(void)snprintf(heading, sizeof(heading), "%s", kl_tr("Rename Album"));
		button = kl_tr("Rename");
		placeholder = kl_tr("Album name");
	}
	(void)kl_text_draw(style->text, style->canvas, card.x + 20, card.y + 34, heading, strlen(heading), VIEW_TEXT_HEADING, 1, style->theme->text);

	/* Each album (the first ones), a click adds the photo to it. */
	for (index = 0; index < shown; index++) {
		row.x = card.x + 16;
		row.y = card.y + 48 + (int)index * VIEW_CARD_ROW;
		row.width = card.width - 32;
		row.height = VIEW_CARD_ROW - 4;
		(void)snprintf(label, sizeof(label), "%s (%lu)", albums[index].name, (unsigned long)albums[index].count);
		clicked = kl_button(ui, style, VIEW_ID_CARD_ALBUM + (uint32_t)index, &row, label, 0U);
		if (clicked) {
			view_add_to(view, index, now_us);
			return;
		}
	}

	/* The name, and the card's button (Enter does the same, Esc closes). */
	row.x = card.x + 16;
	row.y = card.y + 56 + (int)shown * VIEW_CARD_ROW;
	row.width = card.width - 32 - 120;
	row.height = 30;
	changes = kl_field(ui, style, VIEW_ID_CARD_NAME, &row, &view->album_name, placeholder);
	if (view->card_focus) {
		kl_ui_set_focus(ui, VIEW_ID_CARD_NAME, 0U);
		view->card_focus = 0;
	}
	row.x += row.width + 8;
	row.width = 112;
	clicked = kl_button(ui, style, VIEW_ID_CARD_NEW, &row, button, KL_BUTTON_PRIMARY);
	if ((changes & KL_FIELD_CANCELLED) != 0U) {
		view_card_close(view, ui);
		return;
	}

	/* An empty field of the adding card does nothing; the others say why the name will not do. */
	submit = clicked || (changes & KL_FIELD_SUBMITTED) != 0U;
	if (view->card_kind == PH_CARD_ADD && view->album_name.length == 0U)
		submit = 0;
	if (submit) {
		view_card_name(view, ui, now_us);
		return;
	}

	/* Cancel. */
	row.x = card.x + card.width - 16 - 96;
	row.y = card.y + card.height - 40;
	row.width = 96;
	row.height = 28;
	clicked = kl_button(ui, style, VIEW_ID_CARD_CANCEL, &row, kl_tr("Cancel"), 0U);
	if (clicked)
		view_card_close(view, ui);
}

/* Opens the card that makes or renames an album, its field empty and to take the keyboard. */
static void
view_card_open(
	struct ph_view *view,
	int kind)
{
	view->adding = 1;
	view->card_kind = kind;
	view->card_photo = -1;
	view->card_focus = 1;
	view->slideshow = 0;
	kl_field_set(&view->album_name, "");
	kl_field_set_limit(&view->album_name, PH_NAME_MAX - 1U);
}

/* Closes the album card and gives the keyboard back to the view. */
static void
view_card_close(
	struct ph_view *view,
	struct kl_ui *ui)
{
	view->adding = 0;
	kl_ui_clear_focus(ui);
}

/*
 * Takes the name typed in the card: makes a new album of it (and adds the
 * photos to it, or shows it), or renames the album of the card.  A name an
 * album cannot have leaves the card.
 */
static void
view_card_name(
	struct ph_view *view,
	struct kl_ui *ui,
	uint64_t now_us)
{
	struct ph_album *albums;
	char shown_id[PH_ID_SIZE];
	char room[TYPED_LOG_ROOM];
	const char *said;
	size_t count;
	size_t album;
	size_t made;
	int found;
	int error;

	/* The album shown keeps its place in the list (the albums are sorted again). */
	albums = ph_albums(&count);
	shown_id[0] = '\0';
	if (view->list == PH_LIST_ALBUM && view->album < count)
		(void)snprintf(shown_id, sizeof(shown_id), "%s", albums[view->album].id);

	/* The album of the card renamed, or a new one made. */
	made = 0U;
	if (view->card_kind == PH_CARD_RENAME) {
		found = view_album_of(view->card_album, &album);
		if (!found) {
			view_card_close(view, ui);
			return;
		}
		error = ph_album_rename(album, view->album_name.text);
		ph_log("ALBUM rename error=%d", error);
	} else {
		error = ph_album_create(view->album_name.text, &made);
		said = typed_log_text(room, view->album_name.text);
		ph_log("ALBUM create name=%s error=%d", said, error);
	}

	/* The album shown, at its index now. */
	found = view_album_of(shown_id, &album);
	if (found)
		view->album = album;

	/* A name that will not do leaves the card to be put right. */
	if (error == EINVAL || error == ENAMETOOLONG) {
		ph_view_notice(view, "That name cannot be an album's.", now_us);
		return;
	}
	if (error != 0) {
		ph_view_notice(view, "The album could not be changed.", now_us);
		return;
	}

	/* A new name only needs saving. */
	if (view->card_kind == PH_CARD_RENAME) {
		view_card_close(view, ui);
		view->save = 1;
		return;
	}

	/* The photos added to the new album. */
	if (view->card_kind == PH_CARD_ADD) {
		view_add_to(view, made, now_us);
		return;
	}

	/* The empty album saved, and shown (from a photo shown whole, the grid). */
	view_card_close(view, ui);
	view->save = 1;
	view_back(view);
	view_show_list(view, PH_LIST_ALBUM, made, now_us);
}

/* Adds the photos to an album (the one shown whole, else the ones selected), the card closed and the database to be written. */
static void
view_add_to(
	struct ph_view *view,
	size_t album,
	uint64_t now_us)
{
	struct ph_photo *photos;
	struct ph_album *albums;
	char words[PH_MESSAGE_MAX];
	char number[24];
	size_t count;
	size_t album_count;
	size_t targets;
	size_t added;
	size_t index;
	size_t photo;
	int error;
	int failed;
	char room[TYPED_LOG_ROOM];
	const char *said;

	/* The photo the card was shown for (the slideshow may have moved on), else the ones selected. */
	view->adding = 0;
	if (view->open >= 0) {
		view_target_indices[0] = (size_t)view->card_photo;
		targets = view->card_photo >= 0 ? 1U : 0U;
	} else {
		targets = view_targets(view, view_target_indices, VIEW_LIST_MAX);
	}

	/* Into the album. */
	photos = ph_photos(&count);
	albums = ph_albums(&album_count);
	if (targets == 0U || album >= album_count)
		return;

	added = 0U;
	failed = 0;
	for (index = 0; index < targets; index++) {
		photo = view_target_indices[index];
		if (photo >= count)
			continue;

		error = ph_album_add(album, photos[photo].id);
		if (error == 0)
			added++;
		else
			failed = error;
	}

	/* The album's name was typed: the line says it only when asked for. */
	said = typed_log_text(room, albums[album].name);
	if (targets == 1U)
		ph_log("ALBUM add album=%s photo=%lu error=%d", said, (unsigned long)view_target_indices[0], failed);
	else
		ph_log("ALBUM add album=%s count=%lu error=%d", said, (unsigned long)added, failed);
	if (added == 0U)
		return;

	/* Written, and said. */
	view->save = 1;
	(void)snprintf(number, sizeof(number), "%lu", (unsigned long)added);
	if (targets == 1U)
		(void)kl_tr_format(words, sizeof(words), kl_tr("Added to {1}"), albums[album].name, (const char *)NULL);
	else
		(void)kl_tr_format(words, sizeof(words), kl_tr("Added {1} photos to {2}"), number, albums[album].name, (const char *)NULL);
	ph_view_notice(view, words, now_us);
}

/*
 * Takes the photos selected (the one shown whole) out of the album shown;
 * they stay in the library.
 */
static void
view_remove_from_album(
	struct ph_view *view,
	size_t album,
	uint64_t now_us)
{
	struct ph_photo *photos;
	struct ph_album *albums;
	char words[PH_MESSAGE_MAX];
	char number[24];
	size_t count;
	size_t album_count;
	size_t targets;
	size_t removed;
	size_t index;
	size_t photo;
	int error;
	int failed;

	/* The photos. */
	targets = view_targets(view, view_target_indices, VIEW_LIST_MAX);
	photos = ph_photos(&count);
	if (targets == 0U) {
		ph_view_notice(view, "Select photos to remove from the album.", now_us);
		return;
	}

	/* Out of the album, each that is in it. */
	removed = 0U;
	failed = 0;
	for (index = 0U; index < targets; index++) {
		photo = view_target_indices[index];
		if (photo >= count)
			continue;
		error = ph_album_drop(album, photos[photo].id);
		if (error == 0)
			removed++;
		else if (error != ENOENT)
			failed = error;
	}
	ph_log("ALBUM drop photos=%lu", (unsigned long)removed);
	if (failed != 0)
		ph_view_notice(view, "Some photos could not be removed from the album.", now_us);
	if (removed == 0U)
		return;

	/* The grid without them, nothing selected, and the album to be saved. */
	view->adding = 0;
	view->save = 1;
	view_back(view);
	view->chosen = -1;
	ph_pick_none(view);
	view_log_picked(view);
	view->grid_valid = 0;
	view->anchor_valid = 0;

	/* Said. */
	albums = ph_albums(&album_count);
	(void)snprintf(number, sizeof(number), "%lu", (unsigned long)removed);
	(void)kl_tr_format(words, sizeof(words), kl_tr("Removed {1} photos from {2}"), number, albums[album].name, (const char *)NULL);
	if (removed == 1U)
		(void)kl_tr_format(words, sizeof(words), kl_tr("Removed 1 photo from {1}"), albums[album].name, (const char *)NULL);
	if (failed == 0)
		ph_view_notice(view, words, now_us);
}

/* The album shown (its index), or says that one is to be chosen first. */
static int
view_shown_album(
	struct ph_view *view,
	size_t *album,
	uint64_t now_us)
{
	size_t count;

	/* An album's list. */
	(void)ph_albums(&count);
	if (view->list != PH_LIST_ALBUM || view->album >= count) {
		ph_view_notice(view, "Choose an album first.", now_us);
		return 0;
	}

	/* Succeeded: the album. */
	*album = view->album;
	return 1;
}

/* Finds an album by its id: whether it is there, and its index. */
static int
view_album_of(
	const char *id,
	size_t *album)
{
	const struct ph_album *albums;
	size_t count;
	size_t index;
	int same;

	/* Each album. */
	albums = ph_albums(&count);
	for (index = 0U; index < count; index++) {
		same = strcmp(albums[index].id, id);
		if (same == 0) {
			*album = index;
			return 1;
		}
	}

	/* Not there. */
	return 0;
}

/* Notes a press held on a photo: where the pointer was when it was first seen held (a drag starts from there). */
static void
view_drag_arm(
	struct ph_view *view,
	struct kl_ui *ui,
	long photo)
{
	double x;
	double y;

	/* The same press seen again: only its frame. */
	if (view->drag_armed &&
	    view->drag_photo == photo &&
	    view->drag_frame + 1U >= view->frame) {
		view->drag_frame = view->frame;
		return;
	}

	/* A new press. */
	kl_ui_pointer(ui, &x, &y);
	view->drag_armed = 1;
	view->drag_photo = photo;
	view->drag_press_x = x;
	view->drag_press_y = y;
	view->drag_frame = view->frame;
}

/*
 * Takes a click on a photo of the grid: Ctrl (or a finger picking) turns
 * its selection over, Shift picks the range to it, a plain click selects it
 * alone; a double click without them, or a tap while not picking, shows it
 * whole.
 */
static void
view_click(
	struct ph_view *view,
	const size_t *indices,
	size_t count,
	size_t photo,
	unsigned hit,
	uint64_t now_us)
{
	unsigned modifiers;
	int picking;
	int show;

	/* A finger's tap carries no modifier; a mouse's click the ones held at its press. */
	modifiers = view->press_modifiers & (KL_MOD_CTRL | KL_MOD_SHIFT);
	if ((hit & KL_HIT_TOUCHED) != 0U)
		modifiers = 0U;

	/* The selection. */
	picking = view->picking;
	if (picking || (modifiers & KL_MOD_CTRL) != 0U)
		ph_pick_toggle(view, (long)photo);
	else if ((modifiers & KL_MOD_SHIFT) != 0U)
		ph_pick_range(view, indices, count, (long)photo);
	else
		ph_pick_only(view, (long)photo);
	view_log_picked(view);

	/* A tap shows it while not picking; a mouse's double click always does. */
	show = 0;
	if ((hit & KL_HIT_TOUCHED) != 0U)
		show = !picking;
	else if ((hit & KL_HIT_DOUBLE) != 0U && modifiers == 0U)
		show = 1;

	if (show)
		ph_view_open(view, (long)photo, now_us);
}

/* Selects the photo of a cell under a long press and starts picking (adds it while already picking). */
static void
view_long_take(
	struct ph_view *view,
	size_t photo,
	const struct kl_rect *rect,
	const struct kl_rect *list)
{
	double x;
	double y;

	/* Inside the cell, and inside the part of the grid in sight. */
	x = view->long_x;
	y = view->long_y;
	if (x < (double)rect->x || x >= (double)(rect->x + rect->width))
		return;
	if (y < (double)rect->y || y >= (double)(rect->y + rect->height))
		return;
	if (y < (double)list->y || y >= (double)(list->y + list->height))
		return;

	view->long_pressed = 0;
	view->drag_armed = 0;
	if (!view->picking)
		ph_pick_only(view, (long)photo);
	else if (photo < view->thumb_count && view->picked[photo] == 0)
		ph_pick_toggle(view, (long)photo);
	view->picking = 1;
	view_log_picked(view);
}

/* Zooms about the middle of the window (the keys and the menu). */
static void
view_zoom_step(
	struct ph_view *view,
	double factor)
{
	ph_view_zoom(view, factor, view->area_x + view->area_width / 2.0, view->area_y + view->area_height / 2.0);
}

/* Says the zoom and the place in view, once it changed and was drawn. */
static void
view_log_zoom(
	struct ph_view *view)
{
	if (view->zoom == view->logged_zoom &&
	    view->middle_x == view->logged_x &&
	    view->middle_y == view->logged_y)
		return;

	view->logged_zoom = view->zoom;
	view->logged_x = view->middle_x;
	view->logged_y = view->middle_y;
	ph_log("ZOOM zoom=%.3f x=%.3f y=%.3f", view->zoom, view->middle_x, view->middle_y);
}

/* How many of the photos listed are selected. */
static size_t
view_picked_of(
	const struct ph_view *view,
	const size_t *indices,
	size_t count)
{
	size_t picked;
	size_t index;

	picked = 0U;
	for (index = 0; index < count; index++) {
		if (indices[index] < view->thumb_count && view->picked[indices[index]] != 0)
			picked++;
	}

	return picked;
}

/* Says how many photos are selected, when that changed. */
static void
view_log_picked(
	struct ph_view *view)
{
	if (view->picked_count == view->picked_logged)
		return;

	view->picked_logged = view->picked_count;
	ph_log("PICK count=%lu", (unsigned long)view->picked_count);
}

/* Notes the ids of the photos selected, for a reread (none kept when there is no memory). */
static void
view_note_picked(
	const struct ph_view *view,
	struct ph_view_keep *keep)
{
	struct ph_photo *photos;
	size_t count;
	size_t photo;

	photos = ph_photos(&count);
	if (view->picked_count == 0U)
		return;

	keep->picked = malloc(view->picked_count * sizeof(keep->picked[0]));
	if (keep->picked == NULL)
		return;

	for (photo = 0; photo < count && photo < view->thumb_count && keep->picked_count < view->picked_count; photo++) {
		if (view->picked[photo] == 0)
			continue;
		memcpy(keep->picked[keep->picked_count], photos[photo].id, PH_ID_SIZE);
		keep->picked_count++;
	}

	keep->picking = view->picking;
}

/* Selects again the photos of the note still in the library; a range starts at the one the keys are on. */
static void
view_restore_picked(
	struct ph_view *view,
	struct ph_view_keep *keep)
{
	long chosen;
	long photo;
	size_t index;

	chosen = view->chosen;
	for (index = 0; index < keep->picked_count; index++) {
		photo = view_found(keep->picked[index]);
		if (photo >= 0 && (size_t)photo < view->thumb_count && view->picked[photo] == 0)
			ph_pick_toggle(view, photo);
	}

	view->chosen = chosen;
	view->anchor = chosen;
	view->picking = 0;
	if (keep->picking && view->picked_count != 0U)
		view->picking = 1;

	free(keep->picked);
	keep->picked = NULL;
	keep->picked_count = 0U;
}

/* Notes a photo's id (an empty string for none). */
static void
view_note_id(
	long photo,
	char *id)
{
	struct ph_photo *photos;
	size_t count;

	/* None, or one of the library. */
	id[0] = '\0';
	photos = ph_photos(&count);
	if (photo < 0 || (size_t)photo >= count)
		return;
	memcpy(id, photos[photo].id, PH_ID_SIZE);
}

/* Finds a photo of the library by its id (-1 for an empty id or one not there). */
static long
view_found(
	const char *id)
{
	long photo;

	/* No photo noted. */
	if (id[0] == '\0')
		return -1;

	/* Looks for it in the library read again. */
	photo = ph_library_find_id(id);

	/* Its index, or -1 when it is gone. */
	return photo;
}
