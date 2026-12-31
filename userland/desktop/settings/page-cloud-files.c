/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files view of the Cloud page: every file that could not be synced,
 * those the user must act on first, then those that will be tried again by
 * themselves.  A row opens to what may be done and to the service's
 * details; renaming and discarding ask in a popup.  Also the card of the
 * Cloud page that leads here.
 *
 *   ‹ Online Accounts
 *   N items                                          Try all again
 *   Needs your attention
 *   [O] name  OneDrive / folder · 48 MB       [Try Again]  ›
 *       why
 *   ...
 *
 * Only the rows in the pane are drawn, so a long list scrolls freely.  The
 * controls are remembered by account and key, so that a list renewed
 * between a frame and a click never moves a click to another file.
 */

#include "settings.h"

#include "userland/desktop/paths.h"

#include <keiland/keiland.h>
#include <keiland/keiland_online_account.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The program that shows a folder. */
#define FILES_PROGRAM		KEILAND_BINDIR "/files"

/* The margins, the rows of the head of the card and of a group, and a row's parts. */
#define FILES_PAD		18
#define FILES_HEAD		46
#define FILES_GROUP		30
#define FILES_ROW		56
#define FILES_HOLDING		18
#define FILES_BUTTONS		40
#define FILES_LINE		18
#define FILES_BADGE		28
#define FILES_GAP		16
#define FILES_BUTTON_HEIGHT	32
#define FILES_BUTTON_GAP	8

/* The width of a card below which a row's button stands under its words. */
#define FILES_NARROW		520

/* The room of the open row's box, and the most lines of its words and details. */
#define FILES_BOX_PAD		12
#define FILES_WRAP		4
#define FILES_DETAIL_LINES	12

/* The most bytes of a row's title, its place and a sentence. */
#define FILES_TITLE		384
#define FILES_TEXT		640

/* The text sizes. */
#define FILES_TEXT_BIG		15U
#define FILES_TEXT_NAME		14U
#define FILES_TEXT_SMALL	13U
#define FILES_TEXT_FINE		12U

/* The badges' colours, the services' own. */
#define FILES_MICROSOFT		KL_RGB(0x4a6fa5)
#define FILES_GOOGLE		KL_RGB(0x5a8f6a)

static struct kl_rect files_pane(const struct se_app *app);
static int files_narrow(int width);
static int files_words_height(const struct se_cloud_file *file);
static int files_button_label(const struct se_cloud_file *file, const char **label);
static int files_fit_button(struct se_app *app, const char *label, int room, char *fitted, size_t size);
static int files_opened(const struct se_app *app, const struct se_cloud_file *file);
static int files_row_height(const struct se_app *app, const struct se_cloud_file *file, int width);
static int files_top_of(const struct se_app *app, size_t at);
static int files_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int files_head(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static void files_row(struct se_app *app, struct kl_canvas *canvas, const struct se_cloud_file *file, int x, int top, int width);
static void files_row_words(struct se_app *app, struct kl_canvas *canvas, const struct se_cloud_file *file, int left, int top, int room);
static int files_refused(const struct se_app *app, const struct se_cloud_file *file);
static int files_open_box(struct se_app *app, struct kl_canvas *canvas, const struct se_cloud_file *file, int x, int top, int width);
static int files_open_buttons(struct se_app *app, struct kl_canvas *canvas, const struct se_cloud_file *file, int x, int top, int width);
static int files_details(struct se_app *app, struct kl_canvas *canvas, const struct se_cloud_file *file, int x, int top, int width);
static int files_wrap(struct se_app *app, struct kl_canvas *canvas, const char *text, int x, int top, int width, kl_color color);
static int files_enabled(const struct se_app *app, const struct se_cloud_file *file);
static int files_hit(struct se_app *app, unsigned part, const struct se_cloud_file *file);
static int files_focused(const struct se_app *app, unsigned part, const struct se_cloud_file *file);
static void files_ring(struct se_app *app, struct kl_canvas *canvas, unsigned part, const struct se_cloud_file *file, int x, int y, int width, int height, float radius);
static void files_reveal(struct se_app *app, unsigned part, const struct se_cloud_file *file, int y, int height);
static void files_name(const struct se_cloud_file *file, char *name, size_t room);
static void files_where(const struct se_app *app, const struct se_cloud_file *file, char *text, size_t size);
static const struct se_cloud_account *files_account(const struct se_app *app, const char *id);
static void files_elide(struct se_app *app, const char *text, unsigned pixels, int bold, int width, char *fitted, size_t size);
static unsigned files_parts(const struct se_app *app, const struct se_cloud_file *file, unsigned *parts);
static unsigned files_top_parts(const struct se_app *app, unsigned *parts);
static int files_step(struct se_app *app, int direction);
static void files_focus_on(struct se_app *app, unsigned part, const struct se_cloud_file *file);
static void files_do(struct se_app *app, unsigned part, const struct se_cloud_file *file);
static void files_rename(struct se_app *app, const struct se_cloud_file *file);
static void files_rename_act(struct se_app *app, unsigned action);
static int files_rename_ready(const struct se_app *app);
static void files_suggest(const char *name, char *out, size_t room);
static void files_discard(struct se_app *app, const struct se_cloud_file *file);
static void files_discard_act(struct se_app *app, unsigned action);
static void files_open_folder(struct se_app *app, const char *path);

/*
 * Shows the files view, from its top.
 */
void
se_cloud_files_show(
	struct se_app *app)
{
	struct se_cloud_files *files;

	/* The view, with a fetch of the whole list due at once. */
	files = &app->cloud.files;
	files->view = 1U;
	files->stale = 1U;
	files->started = 0U;
	memset(&files->open, 0, sizeof(files->open));
	memset(&files->focus, 0, sizeof(files->focus));
	files->failed = NULL;
	files->moved[0] = '\0';
	app->cloud.focus = 0;
	app->page_scroll = 0;
	app->dirty = 1;
	se_log("CLOUD files show");
}

/*
 * Goes back to the accounts (also when the page is left).
 */
void
se_cloud_files_leave(
	struct se_app *app)
{
	struct se_cloud_files *files;

	/* The view goes; the list stays for its card. */
	files = &app->cloud.files;
	if (files->view == 0U)
		return;
	files->view = 0U;
	memset(&files->open, 0, sizeof(files->open));
	memset(&files->focus, 0, sizeof(files->focus));
	files->failed = NULL;
	files->moved[0] = '\0';
	app->dirty = 1;
}

/*
 * Draws the way back above the view's header; returns the edge the header
 * starts at (top itself on the accounts).
 */
int
se_cloud_files_back(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct kl_text_line line;
	struct kl_rect rect;
	char words[64];
	int control;

	/* The view's controls are remembered again at each frame. */
	app->cloud.files.hit_count = 0U;
	if (app->cloud.files.view == 0U)
		return top;

	/* The link. */
	(void)snprintf(words, sizeof(words), "\xe2\x80\xb9 %s", kl_tr("Online Accounts"));
	rect.x = x;
	rect.y = top;
	rect.width = kl_text_width(app->text, words, strlen(words), FILES_TEXT_NAME, 0);
	rect.height = 22;
	if (rect.width > width)
		rect.width = width;
	kl_text_metrics(app->text, FILES_TEXT_NAME, &line);
	(void)kl_text_draw_fit(app->text, canvas, x, top + line.ascent + 2, words, FILES_TEXT_NAME, 0, width, SE_COLOR_ACCENT);
	files_ring(app, canvas, SE_CLOUD_FILE_BACK, NULL, rect.x, rect.y, rect.width, rect.height, 6.0f);
	control = files_hit(app, SE_CLOUD_FILE_BACK, NULL);
	se_ui_hit(app, &rect, SE_HIT_CONTROL, control);
	files_reveal(app, SE_CLOUD_FILE_BACK, NULL, rect.y, rect.height);

	/* The header below it. */
	return top + 26;
}

/*
 * Draws the card of the accounts' page that counts the files that could not
 * be synced, when there are any; returns the edge below it (top with none).
 */
int
se_cloud_files_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const struct se_cloud_files *files;
	struct kl_text_line line;
	char title[FILES_TEXT];
	char number[32];
	const char *show;
	int height;
	int button;
	int button_x;

	/* Only when the daemon has told of some. */
	files = &app->cloud.files;
	if (app->welcome != 0 || files->loaded == 0U || files->total == 0U)
		return top;

	/* The count and the button that opens the list. */
	height = 2 * FILES_PAD + FILES_BUTTON_HEIGHT;
	(void)se_card_begin(app, canvas, x, top, width, height, NULL, NULL);
	(void)snprintf(number, sizeof(number), "%zu", files->total);
	(void)kl_tr_format(title, sizeof(title), kl_tr("Files that could not be synced: {1}"), number, (const char *)NULL);
	show = kl_tr("Show");
	button = se_button_width(app, show);
	button_x = x + width - FILES_PAD - button;
	kl_text_metrics(app->text, FILES_TEXT_BIG, &line);
	(void)kl_text_draw_fit(app->text, canvas, x + FILES_PAD, top + FILES_PAD + 6 + line.ascent, title, FILES_TEXT_BIG, 1, button_x - x - 2 * FILES_PAD, SE_COLOR_TEXT);
	if (app->cloud.focus == SE_CLOUD_FILES_SHOW)
		kl_canvas_round_border(canvas, (float)button_x - 3.0f, (float)top + FILES_PAD - 3.0f, (float)button + 6.0f, (float)FILES_BUTTON_HEIGHT + 6.0f, 11.0f, 2.0f, SE_COLOR_ACCENT);
	(void)se_button_draw(app, canvas, button_x, top + FILES_PAD, show, 0, 1, SE_CLOUD_FILES_SHOW);

	/* The edge below the card and the space after it. */
	return top + height + FILES_GAP;
}

/*
 * Draws the files view from a top edge; returns the edge below it.
 */
int
se_cloud_files_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct se_cloud_files *files;
	struct kl_text_line line;
	char words[FILES_TEXT];
	char number[32];
	const char *open;
	int height;
	int running;
	int button;
	int button_x;
	int bottom;
	int y;
	size_t more;

	/* The daemons are followed from here as from the accounts. */
	se_cloud_open(app);
	se_cloud_sync_open(app);
	files = &app->cloud.files;
	files->width = width;
	running = app->cloud.sync.status[2].running != 0;
	bottom = top;

	/* A daemon that does not run is said, and its rows below fade. */
	if (running == 0) {
		kl_text_metrics(app->text, FILES_TEXT_NAME, &line);
		(void)kl_text_draw_fit(app->text, canvas, x + 2, bottom + line.ascent, kl_tr("Sync is not running"), FILES_TEXT_NAME, 0, width, SE_COLOR_BAD);
		bottom += 28;
	}

	/* The folder the files were moved to, with a button that opens it. */
	if (files->moved[0] != '\0') {
		height = 2 * FILES_PAD + FILES_BUTTON_HEIGHT;
		(void)se_card_begin(app, canvas, x, bottom, width, height, NULL, NULL);
		y = bottom;
		(void)kl_tr_format(words, sizeof(words), kl_tr("Moved to \"{1}\""), files->moved, (const char *)NULL);
		open = kl_tr("Open Folder");
		button = se_button_width(app, open);
		button_x = x + width - FILES_PAD - button;
		kl_text_metrics(app->text, FILES_TEXT_NAME, &line);
		(void)kl_text_draw_fit(app->text, canvas, x + FILES_PAD, y + FILES_PAD + 6 + line.ascent, words, FILES_TEXT_NAME, 0, button_x - x - 2 * FILES_PAD, SE_COLOR_TEXT);
		files_ring(app, canvas, SE_CLOUD_FILE_OPEN_MOVED, NULL, button_x, y + FILES_PAD, button, FILES_BUTTON_HEIGHT, 8.0f);
		(void)se_button_draw(app, canvas, button_x, y + FILES_PAD, open, 0, 1, files_hit(app, SE_CLOUD_FILE_OPEN_MOVED, NULL));
		files_reveal(app, SE_CLOUD_FILE_OPEN_MOVED, NULL, y + FILES_PAD, FILES_BUTTON_HEIGHT);
		bottom += height + FILES_GAP;
	}

	/* Until a list arrives, one line. */
	if (files->loaded == 0U) {
		if (running != 0) {
			kl_text_metrics(app->text, FILES_TEXT_NAME, &line);
			(void)kl_text_draw_fit(app->text, canvas, x + 2, bottom + line.ascent, kl_tr("Reading the files..."), FILES_TEXT_NAME, 0, width, SE_COLOR_TEXT_SECONDARY);
			bottom += 24;
		}
		return bottom;
	}

	/* The card of the rows. */
	bottom += files_card(app, canvas, x, bottom, width);

	/* The rows past the most shown. */
	if (files->total > files->count) {
		more = files->total - files->count;
		(void)snprintf(number, sizeof(number), "%zu", more);
		(void)kl_tr_format(words, sizeof(words), kl_tr("{1} more"), number, (const char *)NULL);
		kl_text_metrics(app->text, FILES_TEXT_NAME, &line);
		(void)kl_text_draw_fit(app->text, canvas, x + FILES_PAD, bottom + 4 + line.ascent, words, FILES_TEXT_NAME, 0, width - 2 * FILES_PAD, SE_COLOR_TEXT_SECONDARY);
		bottom += 28;
	}
	return bottom;
}

/*
 * Carries out a click on one of the view's controls.
 */
void
se_cloud_files_press(
	struct se_app *app,
	int index)
{
	struct se_cloud_files *files;
	struct se_cloud_file_target target;
	struct se_cloud_file *file;
	unsigned slot;

	/* A control of the last frame. */
	files = &app->cloud.files;
	if (index < SE_CLOUD_FILES_FIRST || index >= SE_CLOUD_FILES_FIRST + (int)files->hit_count)
		return;
	slot = (unsigned)(index - SE_CLOUD_FILES_FIRST);
	target = files->hits[slot];

	/* One of no row. */
	if (target.key[0] == '\0') {
		files_do(app, target.part, NULL);
		return;
	}

	/* A row's: the row it was drawn for, when the list still has it. */
	file = se_cloud_files_find(app, target.account, target.key);
	if (file != NULL)
		files_do(app, target.part, file);
}

/*
 * Takes a key in the view: Tab, Shift+Tab and the arrows move among the
 * controls, Enter and Space press, Esc gives the keyboard back.  Returns 1
 * when the key was taken.
 */
int
se_cloud_files_key(
	struct se_app *app,
	const struct se_event *event)
{
	struct se_cloud_files *files;
	struct se_cloud_file *file;
	int direction;
	int taken;

	/* Tab moves on, Shift+Tab back. */
	files = &app->cloud.files;
	if (event->key == SE_KEY_TAB) {
		direction = 1;
		if ((event->modifiers & SE_MOD_SHIFT) != 0U)
			direction = -1;
		taken = files_step(app, direction);
		return taken;
	}

	/* The other keys are the controls' only while one has the keyboard. */
	if (files->focus.part == SE_CLOUD_FILE_NONE)
		return 0;

	/* Each key the controls take. */
	switch (event->key) {
	case SE_KEY_LEFT:
	case SE_KEY_UP:
		(void)files_step(app, -1);
		return 1;
	case SE_KEY_RIGHT:
	case SE_KEY_DOWN:
		(void)files_step(app, 1);
		return 1;
	case SE_KEY_SPACE:
	case SE_KEY_ENTER:
		file = NULL;
		if (files->focus.key[0] != '\0')
			file = se_cloud_files_find(app, files->focus.account, files->focus.key);
		if (files->focus.key[0] == '\0' || file != NULL)
			files_do(app, files->focus.part, file);
		return 1;
	case SE_KEY_ESC:
		memset(&files->focus, 0, sizeof(files->focus));
		app->dirty = 1;
		return 1;
	default:
		break;
	}

	/* Another key is not the controls'. */
	return 0;
}

/*
 * Gives the first row the pane shows of a scrolled list, and how far below
 * the top of the pane it starts; returns 0 when the list is not scrolled.
 */
int
se_cloud_files_anchor(
	const struct se_app *app,
	struct se_cloud_file_target *anchor,
	int *offset)
{
	const struct se_cloud_files *files;
	const struct se_cloud_file *file;
	size_t at;
	int top;
	int height;

	/* A list scrolled. */
	files = &app->cloud.files;
	if (app->page_scroll <= 0)
		return 0;

	/* The first row not above the pane. */
	for (at = 0U; at < files->count; at++) {
		file = &files->rows[files->order[at]];
		top = files->list_top + files_top_of(app, at);
		height = files_row_height(app, file, files->width);
		if (top + height <= app->page_scroll)
			continue;
		memset(anchor, 0, sizeof(*anchor));
		(void)snprintf(anchor->account, sizeof(anchor->account), "%s", file->account);
		(void)snprintf(anchor->key, sizeof(anchor->key), "%s", file->key);
		*offset = top - app->page_scroll;
		return 1;
	}

	/* None. */
	return 0;
}

/*
 * Scrolls so that the row an anchor names stands where it stood, when the
 * renewed list still has it.
 */
void
se_cloud_files_restore(
	struct se_app *app,
	const struct se_cloud_file_target *anchor,
	int offset)
{
	const struct se_cloud_files *files;
	const struct se_cloud_file *file;
	size_t at;
	int differs;

	/* The row, in its new place. */
	files = &app->cloud.files;
	for (at = 0U; at < files->count; at++) {
		file = &files->rows[files->order[at]];
		differs = strcmp(file->key, anchor->key);
		if (differs != 0)
			continue;
		differs = strcmp(file->account, anchor->account);
		if (differs != 0)
			continue;
		app->page_scroll = files->list_top + files_top_of(app, at) - offset;
		if (app->page_scroll < 0)
			app->page_scroll = 0;
		return;
	}
}

/* Gives the pane the view scrolls in. */
static struct kl_rect
files_pane(
	const struct se_app *app)
{
	/* The page's. */
	return app->layout.page;
}

/* Tells whether a card is narrow. */
static int
files_narrow(
	int width)
{
	/* A row's button goes under its words. */
	if (width < FILES_NARROW)
		return 1;
	return 0;
}

/* Reports how tall a row's words are: two lines, and one more for what waits for it. */
static int
files_words_height(
	const struct se_cloud_file *file)
{
	int height;

	/* The name and the reason. */
	height = FILES_ROW;
	if (file->holding != 0U)
		height += FILES_HOLDING;
	return height;
}

/* Tells whether a row has a button on its closed form, and its words: Rename for a name, else Try Again. */
static int
files_button_label(
	const struct se_cloud_file *file,
	const char **label)
{
	/* A name the service refuses is renamed. */
	if (file->renaming != 0U && (file->can & SE_CLOUD_CAN_RENAME) != 0U) {
		*label = kl_tr("Rename");
		return 1;
	}
	if ((file->can & SE_CLOUD_CAN_RETRY) != 0U) {
		*label = kl_tr("Try Again");
		return 1;
	}

	/* None. */
	*label = NULL;
	return 0;
}

/* Gives the width of a button's words, cut in their middle into fitted until the button fits a room. */
static int
files_fit_button(
	struct se_app *app,
	const char *label,
	int room,
	char *fitted,
	size_t size)
{
	int width;
	int words;

	/* As it is, when it fits. */
	(void)snprintf(fitted, size, "%s", label);
	width = se_button_width(app, fitted);
	if (width <= room)
		return width;

	/* Shorter words, the room for the button's margins taken off. */
	words = room - (width - kl_text_width(app->text, label, strlen(label), FILES_TEXT_NAME, 1));
	if (words < 0)
		words = 0;
	files_elide(app, label, FILES_TEXT_NAME, 1, words, fitted, size);
	width = se_button_width(app, fitted);
	if (width > room)
		width = room;
	return width;
}

/* Tells whether a row is the open one. */
static int
files_opened(
	const struct se_app *app,
	const struct se_cloud_file *file)
{
	int differs;

	/* By its key and account. */
	differs = strcmp(app->cloud.files.open.key, file->key);
	if (differs != 0)
		return 0;
	differs = strcmp(app->cloud.files.open.account, file->account);
	if (differs != 0)
		return 0;
	return 1;
}

/* Reports how tall a row is, open or closed, at a card's width. */
static int
files_row_height(
	const struct se_app *app,
	const struct se_cloud_file *file,
	int width)
{
	const char *label;
	int height;
	int button;
	int narrow;
	int opened;

	/* Its words, and the button under them when narrow. */
	height = files_words_height(file);
	button = files_button_label(file, &label);
	narrow = files_narrow(width);
	if (button != 0 && narrow != 0)
		height += FILES_BUTTONS;

	/* The open row's box, as the last frame measured it. */
	opened = files_opened(app, file);
	if (opened != 0)
		height += app->cloud.files.open_height;
	return height;
}

/* Reports how far below the card's top the row at a place of the order starts (at count: the end of the rows). */
static int
files_top_of(
	const struct se_app *app,
	size_t at)
{
	const struct se_cloud_files *files;
	size_t index;
	int top;

	/* The head, then every row before it, under its group's heading. */
	files = &app->cloud.files;
	top = FILES_HEAD;
	for (index = 0U; index < files->count && index <= at; index++) {
		if (index == 0U && files->automatic_from != 0U)
			top += FILES_GROUP;
		if (index == files->automatic_from)
			top += FILES_GROUP;
		if (index < at)
			top += files_row_height(app, &files->rows[files->order[index]], files->width);
	}
	return top;
}

/* Draws the card of the rows, only those in the pane; returns its height. */
static int
files_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct se_cloud_files *files;
	const struct se_cloud_file *file;
	struct kl_text_line line;
	struct kl_rect pane;
	const char *group;
	size_t at;
	int height;
	int row_height;
	int opened;
	int content;
	int y;

	/* The open row's box is measured first, so every place below it is right. */
	files = &app->cloud.files;
	files->open_height = 0;
	for (at = 0U; at < files->count; at++) {
		file = &files->rows[at];
		opened = files_opened(app, file);
		if (opened != 0)
			files->open_height = files_open_box(app, NULL, file, x + FILES_PAD, 0, width - 2 * FILES_PAD) + 8;
	}

	/* As tall as its rows. */
	height = FILES_HEAD + FILES_PAD;
	if (files->count != 0U)
		height = files_top_of(app, files->count) + FILES_PAD;
	(void)se_card_begin(app, canvas, x, top, width, height, NULL, NULL);
	pane = files_pane(app);
	files->list_top = top - pane.y + app->page_scroll;

	/* How many, and trying all again. */
	content = files_head(app, canvas, x, top, width);
	if (files->count == 0U) {
		kl_text_metrics(app->text, FILES_TEXT_NAME, &line);
		(void)kl_text_draw_fit(app->text, canvas, x + FILES_PAD, content + line.ascent - 4, kl_tr("Every file is synced."), FILES_TEXT_NAME, 0, width - 2 * FILES_PAD, SE_COLOR_TEXT_SECONDARY);
		return height;
	}

	/* Each row and its group's heading, those in the pane drawn. */
	y = top + FILES_HEAD;
	for (at = 0U; at < files->count; at++) {
		group = NULL;
		if (at == 0U && files->automatic_from != 0U)
			group = kl_tr("Needs your attention");
		if (at == files->automatic_from)
			group = kl_tr("Will be tried again automatically");
		if (group != NULL) {
			if (y + FILES_GROUP > pane.y && y < pane.y + pane.height) {
				kl_text_metrics(app->text, FILES_TEXT_SMALL, &line);
				(void)kl_text_draw_fit(app->text, canvas, x + FILES_PAD, y + 6 + line.ascent, group, FILES_TEXT_SMALL, 1, width - 2 * FILES_PAD, SE_COLOR_TEXT_SECONDARY);
			}
			y += FILES_GROUP;
		}
		file = &files->rows[files->order[at]];
		row_height = files_row_height(app, file, files->width);
		if (y + row_height > pane.y && y < pane.y + pane.height)
			files_row(app, canvas, file, x, y, width);
		if (files->focus.key[0] != '\0')
			files_reveal(app, files->focus.part, file, y, row_height);
		y += row_height;
	}

	/* The card's height. */
	return height;
}

/* Draws the head of the card: how many, and Try all again; returns the edge below it. */
static int
files_head(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const struct se_cloud_files *files;
	struct kl_text_line line;
	struct kl_rect rect;
	char words[FILES_TEXT];
	char number[32];
	const char *all;
	const char *pattern;
	int running;
	int control;

	/* The count. */
	files = &app->cloud.files;
	(void)snprintf(number, sizeof(number), "%zu", files->total);
	pattern = kl_trn("{1} item", "{1} items", (unsigned long)files->total);
	(void)kl_tr_format(words, sizeof(words), pattern, number, (const char *)NULL);
	kl_text_metrics(app->text, FILES_TEXT_BIG, &line);
	(void)kl_text_draw_fit(app->text, canvas, x + FILES_PAD, top + 16 + line.ascent, words, FILES_TEXT_BIG, 1, width / 2, SE_COLOR_TEXT);

	/* Try all again, while there is something to try and the daemon runs. */
	running = app->cloud.sync.status[2].running != 0;
	if (files->count != 0U && running != 0) {
		all = kl_tr("Try all again");
		rect.width = kl_text_width(app->text, all, strlen(all), FILES_TEXT_SMALL, 0);
		rect.x = x + width - FILES_PAD - rect.width;
		rect.y = top + 14;
		rect.height = 22;
		kl_text_metrics(app->text, FILES_TEXT_SMALL, &line);
		(void)kl_text_draw_fit(app->text, canvas, rect.x, rect.y + 2 + line.ascent, all, FILES_TEXT_SMALL, 0, rect.width, SE_COLOR_ACCENT);
		files_ring(app, canvas, SE_CLOUD_FILE_ALL, NULL, rect.x, rect.y, rect.width, rect.height, 6.0f);
		control = files_hit(app, SE_CLOUD_FILE_ALL, NULL);
		se_ui_hit(app, &rect, SE_HIT_CONTROL, control);
		files_reveal(app, SE_CLOUD_FILE_ALL, NULL, rect.y, rect.height);
	}

	/* The rows start below. */
	return top + FILES_HEAD;
}

/* Draws one row from a top edge. */
static void
files_row(
	struct se_app *app,
	struct kl_canvas *canvas,
	const struct se_cloud_file *file,
	int x,
	int top,
	int width)
{
	const struct se_cloud_account *account;
	struct kl_text_line line;
	struct kl_rect rule;
	struct kl_rect head;
	const char *label;
	const char *letter;
	char fitted[FILES_TITLE];
	const char *chevron;
	kl_color badge;
	int button;
	int button_width;
	int narrow;
	int enabled;
	int opened;
	int right;
	int left;
	int room;
	int control;
	int y;

	/* A rule above. */
	rule.x = x + FILES_PAD;
	rule.y = top;
	rule.width = width - 2 * FILES_PAD;
	rule.height = 1;
	kl_canvas_fill(canvas, &rule, SE_COLOR_SEPARATOR);

	/* The service's badge. */
	account = files_account(app, file->account);
	letter = "O";
	badge = FILES_MICROSOFT;
	if (account != NULL && account->service == KL_ONLINE_SERVICE_GOOGLE) {
		letter = "G";
		badge = FILES_GOOGLE;
	}
	kl_canvas_round(canvas, (float)x + FILES_PAD, (float)top + 14.0f, (float)FILES_BADGE, (float)FILES_BADGE, 8.0f, badge);
	kl_text_metrics(app->text, FILES_TEXT_NAME, &line);
	(void)kl_text_draw_fit(app->text, canvas, x + FILES_PAD + 9, top + 19 + line.ascent, letter, FILES_TEXT_NAME, 1, FILES_BADGE, KL_RGB(0xffffff));

	/* The chevron, and the button left of it (under the words when narrow). */
	opened = files_opened(app, file);
	enabled = files_enabled(app, file);
	narrow = files_narrow(app->cloud.files.width);
	chevron = opened != 0 ? "\xe2\x8c\x84" : "\xe2\x80\xba";
	right = x + width - FILES_PAD;
	(void)kl_text_draw_fit(app->text, canvas, right - 10, top + 20 + line.ascent, chevron, FILES_TEXT_NAME, 0, 16, SE_COLOR_TEXT_SECONDARY);
	right -= 20;
	left = x + FILES_PAD + FILES_BADGE + 12;
	button = files_button_label(file, &label);
	button_width = 0;
	if (button != 0 && narrow == 0)
		button_width = se_button_width(app, label);
	if (button != 0 && narrow != 0) {
		button_width = files_fit_button(app, label, x + width - FILES_PAD - left, fitted, sizeof(fitted));
		label = fitted;
	}
	if (button != 0 && narrow == 0) {
		right -= button_width;
		files_ring(app, canvas, SE_CLOUD_FILE_BUTTON, file, right, top + 12, button_width, FILES_BUTTON_HEIGHT, 8.0f);
		(void)se_button_draw(app, canvas, right, top + 12, label, 0, enabled, files_hit(app, SE_CLOUD_FILE_BUTTON, file));
		right -= 10;
	}

	/* The words, which open the row. */
	room = right - left;
	files_row_words(app, canvas, file, left, top, room);
	head.x = x + FILES_PAD;
	head.y = top + 1;
	head.width = right - head.x;
	head.height = files_words_height(file) - 2;
	files_ring(app, canvas, SE_CLOUD_FILE_HEAD, file, head.x + 2, head.y + 2, head.width - 4, head.height - 4, 8.0f);
	control = files_hit(app, SE_CLOUD_FILE_HEAD, file);
	se_ui_hit(app, &head, SE_HIT_CONTROL, control);
	head.x = x + width - FILES_PAD - 16;
	head.width = 22;
	control = files_hit(app, SE_CLOUD_FILE_HEAD, file);
	se_ui_hit(app, &head, SE_HIT_CONTROL, control);

	/* The narrow card's button, under the words. */
	y = top + files_words_height(file);
	if (button != 0 && narrow != 0) {
		files_ring(app, canvas, SE_CLOUD_FILE_BUTTON, file, left, y - 2, button_width, FILES_BUTTON_HEIGHT, 8.0f);
		(void)se_button_draw(app, canvas, left, y - 2, label, 0, enabled, files_hit(app, SE_CLOUD_FILE_BUTTON, file));
		y += FILES_BUTTONS;
	}

	/* The open box. */
	if (opened != 0)
		(void)files_open_box(app, canvas, file, x + FILES_PAD, y, width - 2 * FILES_PAD);
}

/* Draws a row's words: its name, where it is and how big, why it is not synced, and what waits for it. */
static void
files_row_words(
	struct se_app *app,
	struct kl_canvas *canvas,
	const struct se_cloud_file *file,
	int left,
	int top,
	int room)
{
	const struct se_cloud_files *files;
	struct kl_text_line line;
	char title[FILES_TITLE];
	char fitted[FILES_TITLE];
	char where[FILES_TEXT];
	char words[FILES_TEXT];
	char number[32];
	const char *pattern;
	const char *reason;
	kl_color ink;
	kl_color tone;
	int name_width;
	int width;
	int refused;
	int enabled;

	/* The name, faded while a request waits or nothing runs. */
	files_name(file, title, sizeof(title));
	enabled = files_enabled(app, file);
	ink = enabled != 0 ? SE_COLOR_TEXT : SE_COLOR_TEXT_SECONDARY;
	files_elide(app, title, FILES_TEXT_NAME, 1, room * 2 / 3, fitted, sizeof(fitted));
	name_width = kl_text_width(app->text, fitted, strlen(fitted), FILES_TEXT_NAME, 1);
	kl_text_metrics(app->text, FILES_TEXT_NAME, &line);
	(void)kl_text_draw_fit(app->text, canvas, left, top + 10 + line.ascent, fitted, FILES_TEXT_NAME, 1, room, ink);

	/* The place and the size after it, as far as there is room. */
	files_where(app, file, where, sizeof(where));
	width = room - name_width - 10;
	if (width > 24) {
		kl_text_metrics(app->text, FILES_TEXT_FINE, &line);
		(void)kl_text_draw_fit(app->text, canvas, left + name_width + 10, top + 12 + line.ascent, where, FILES_TEXT_FINE, 0, width, SE_COLOR_TEXT_SECONDARY);
	}

	/* Why, or the refusal of the last request. */
	files = &app->cloud.files;
	reason = kl_tr(file->reason);
	tone = file->in_use != 0U ? SE_COLOR_TEXT_SECONDARY : SE_COLOR_BAD;
	refused = files_refused(app, file);
	if (refused != 0) {
		reason = kl_tr(files->failed);
		tone = SE_COLOR_BAD;
	}
	if (enabled == 0)
		tone = SE_COLOR_TEXT_SECONDARY;
	kl_text_metrics(app->text, FILES_TEXT_SMALL, &line);
	(void)kl_text_draw_fit(app->text, canvas, left, top + 32 + line.ascent, reason, FILES_TEXT_SMALL, 0, room, tone);

	/* What waits for this one. */
	if (file->holding == 0U)
		return;
	(void)snprintf(number, sizeof(number), "%u", (unsigned)file->holding);
	pattern = kl_trn("{1} other file is waiting for this one.", "{1} other files are waiting for this one.", (unsigned long)file->holding);
	(void)kl_tr_format(words, sizeof(words), pattern, number, (const char *)NULL);
	(void)kl_text_draw_fit(app->text, canvas, left, top + FILES_ROW - 6 + line.ascent, words, FILES_TEXT_SMALL, 0, room, SE_COLOR_TEXT_SECONDARY);
}

/* Tells whether the last refusal was about a row (or all of its account). */
static int
files_refused(
	const struct se_app *app,
	const struct se_cloud_file *file)
{
	const struct se_cloud_files *files;
	int differs;

	/* One refusal is kept. */
	files = &app->cloud.files;
	if (files->failed == NULL)
		return 0;
	differs = strcmp(files->failed_account, file->account);
	if (differs != 0)
		return 0;

	/* About all of the account, or about this row. */
	if (files->failed_key[0] == '\0')
		return 1;
	differs = strcmp(files->failed_key, file->key);
	if (differs != 0)
		return 0;
	return 1;
}

/*
 * Draws (or, without a canvas, only measures) the box of an open row: what
 * helps, the buttons of what may be done and the service's details.
 * Returns its height.
 */
static int
files_open_box(
	struct se_app *app,
	struct kl_canvas *canvas,
	const struct se_cloud_file *file,
	int x,
	int top,
	int width)
{
	struct kl_rect box;
	char words[FILES_TEXT];
	char number[32];
	int inner;
	int left;
	int y;
	int height;

	/* The height first, for the box's ground. */
	if (canvas != NULL) {
		height = files_open_box(app, NULL, file, x, top, width);
		box.x = x;
		box.y = top;
		box.width = width;
		box.height = height;
		kl_canvas_round(canvas, (float)box.x, (float)box.y, (float)box.width, (float)box.height, 10.0f, SE_COLOR_TILE);
	}

	/* What helps, how many, and that it goes on by itself. */
	left = x + FILES_BOX_PAD;
	inner = width - 2 * FILES_BOX_PAD;
	y = top + FILES_BOX_PAD;
	if (file->next[0] != '\0')
		y += files_wrap(app, canvas, kl_tr(file->next), left, y, inner, SE_COLOR_TEXT);
	if (file->count > 1U) {
		(void)snprintf(number, sizeof(number), "%u", (unsigned)file->count);
		(void)kl_tr_format(words, sizeof(words), kl_tr("{1} items"), number, (const char *)NULL);
		y += files_wrap(app, canvas, words, left, y, inner, SE_COLOR_TEXT_SECONDARY);
	}
	if (file->trying != 0U)
		y += files_wrap(app, canvas, kl_tr("Retrying automatically."), left, y, inner, SE_COLOR_TEXT_SECONDARY);

	/* What may be done, and the service's details. */
	y += files_open_buttons(app, canvas, file, left, y + 6, inner);
	y += files_details(app, canvas, file, left, y + 8, inner);

	/* The box's height. */
	return y + FILES_BOX_PAD - top;
}

/* Draws (or measures) the open row's buttons, wrapping; returns the height they take. */
static int
files_open_buttons(
	struct se_app *app,
	struct kl_canvas *canvas,
	const struct se_cloud_file *file,
	int x,
	int top,
	int width)
{
	static const unsigned parts[5] = { SE_CLOUD_FILE_AGAIN, SE_CLOUD_FILE_RENAME, SE_CLOUD_FILE_MOVE, SE_CLOUD_FILE_DISCARD, SE_CLOUD_FILE_OPEN };
	static const unsigned bits[5] = { SE_CLOUD_CAN_RETRY, SE_CLOUD_CAN_RENAME, SE_CLOUD_CAN_MOVE, SE_CLOUD_CAN_DISCARD, SE_CLOUD_CAN_OPEN };
	const char *labels[5];
	char fitted[FILES_TITLE];
	unsigned flags;
	unsigned index;
	int button;
	int at;
	int row;
	int enabled;
	int any;

	/* The words. */
	labels[0] = kl_tr("Start Over");
	labels[1] = kl_tr("Rename...");
	labels[2] = kl_tr("Move to a local folder");
	labels[3] = kl_tr("Discard Changes...");
	labels[4] = kl_tr("Open Folder");

	/* Each that may be done, left to right, onto a new line when there is no room. */
	enabled = files_enabled(app, file);
	at = x;
	row = 0;
	any = 0;
	for (index = 0U; index < 5U; index++) {
		if ((file->can & bits[index]) == 0U)
			continue;
		button = files_fit_button(app, labels[index], width, fitted, sizeof(fitted));
		if (at != x && at + button > x + width) {
			at = x;
			row += FILES_BUTTONS;
		}
		if (canvas != NULL) {
			flags = 0U;
			if (parts[index] == SE_CLOUD_FILE_OPEN)
				enabled = 1;
			if (parts[index] == SE_CLOUD_FILE_AGAIN)
				flags = KL_BUTTON_PRIMARY;
			if (parts[index] == SE_CLOUD_FILE_DISCARD)
				flags = KL_BUTTON_DANGER;
			files_ring(app, canvas, parts[index], file, at, top + row, button, FILES_BUTTON_HEIGHT, 8.0f);
			se_wide_button_draw(app, canvas, at, top + row, button, fitted, flags, enabled, files_hit(app, parts[index], file));
		}
		at += button + FILES_BUTTON_GAP;
		any = 1;
	}

	/* The height of the lines. */
	if (any == 0)
		return 0;
	return 6 + row + FILES_BUTTON_HEIGHT;
}

/* Draws (or measures) the service's details with Copy; returns the height they take. */
static int
files_details(
	struct se_app *app,
	struct kl_canvas *canvas,
	const struct se_cloud_file *file,
	int x,
	int top,
	int width)
{
	struct kl_text_line line;
	struct kl_rect box;
	struct kl_rect link;
	const char *at;
	const char *end;
	const char *copy;
	char text[FILES_TEXT];
	size_t length;
	int lines;
	int count;
	int height;
	int control;
	int y;

	/* None without a detail. */
	if (file->detail == NULL)
		return 0;

	/* How many lines show. */
	count = 0;
	for (at = file->detail; *at != '\0'; at++) {
		if (*at == '\n')
			count++;
	}
	if (at > file->detail && at[-1] != '\n')
		count++;
	if (count > FILES_DETAIL_LINES)
		count = FILES_DETAIL_LINES;
	height = 28 + count * FILES_LINE + 8;
	if (canvas == NULL)
		return 8 + height;

	/* The box and its heading, with Copy. */
	box.x = x;
	box.y = top;
	box.width = width;
	box.height = height;
	kl_canvas_round(canvas, (float)box.x, (float)box.y, (float)box.width, (float)box.height, 8.0f, SE_COLOR_CARD);
	kl_text_metrics(app->text, FILES_TEXT_SMALL, &line);
	(void)kl_text_draw_fit(app->text, canvas, x + 10, top + 6 + line.ascent, kl_tr("Details"), FILES_TEXT_SMALL, 1, width / 2, SE_COLOR_TEXT);
	copy = kl_tr("Copy");
	link.width = kl_text_width(app->text, copy, strlen(copy), FILES_TEXT_SMALL, 0);
	link.x = x + width - 10 - link.width;
	link.y = top + 4;
	link.height = 22;
	(void)kl_text_draw_fit(app->text, canvas, link.x, top + 6 + line.ascent, copy, FILES_TEXT_SMALL, 0, link.width, SE_COLOR_ACCENT);
	files_ring(app, canvas, SE_CLOUD_FILE_COPY, file, link.x, link.y, link.width, link.height, 6.0f);
	control = files_hit(app, SE_CLOUD_FILE_COPY, file);
	se_ui_hit(app, &link, SE_HIT_CONTROL, control);

	/* The lines. */
	at = file->detail;
	y = top + 28;
	for (lines = 0; lines < count; lines++) {
		end = strchr(at, '\n');
		length = strlen(at);
		if (end != NULL)
			length = (size_t)(end - at);
		if (length >= sizeof(text))
			length = sizeof(text) - 1U;
		memcpy(text, at, length);
		text[length] = '\0';
		(void)kl_text_draw_fit(app->text, canvas, x + 10, y + line.ascent, text, FILES_TEXT_SMALL, 0, width - 20, SE_COLOR_TEXT_SECONDARY);
		y += FILES_LINE;
		if (end == NULL)
			break;
		at = end + 1;
	}
	return 8 + height;
}

/* Draws (or measures) a sentence wrapped to a width; returns the height it takes. */
static int
files_wrap(
	struct se_app *app,
	struct kl_canvas *canvas,
	const char *text,
	int x,
	int top,
	int width,
	kl_color color)
{
	struct kl_text_line line;
	size_t done;
	size_t length;
	int lines;
	int y;

	/* Each line as far as it breaks; the last one takes the rest. */
	kl_text_metrics(app->text, FILES_TEXT_SMALL, &line);
	done = 0U;
	lines = 0;
	while (text[done] != '\0') {
		y = top + lines * FILES_LINE + line.ascent;
		length = kl_text_break(app->text, text + done, FILES_TEXT_SMALL, 0, width);
		lines++;
		if (lines == FILES_WRAP || length == 0U) {
			if (canvas != NULL)
				(void)kl_text_draw_fit(app->text, canvas, x, y, text + done, FILES_TEXT_SMALL, 0, width, color);
			break;
		}
		if (canvas != NULL)
			(void)kl_text_draw(app->text, canvas, x, y, text + done, length, FILES_TEXT_SMALL, 0, color);
		done += length;
		while (text[done] == ' ')
			done++;
	}
	return lines * FILES_LINE;
}

/* Tells whether a row may be acted on now: the daemon runs and no request about it waits. */
static int
files_enabled(
	const struct se_app *app,
	const struct se_cloud_file *file)
{
	unsigned sent;

	/* Nothing without the daemon. */
	if (app->cloud.sync.status[2].running == 0)
		return 0;

	/* One request at a time. */
	sent = se_cloud_files_sent_for(app, file);
	if (sent != 0U)
		return 0;
	return 1;
}

/* Remembers a control of this frame and returns its number. */
static int
files_hit(
	struct se_app *app,
	unsigned part,
	const struct se_cloud_file *file)
{
	struct se_cloud_files *files;
	struct se_cloud_file_target *target;

	/* Past the room, the last place is used again. */
	files = &app->cloud.files;
	if (files->hit_count == SE_CLOUD_FILES_HITS)
		files->hit_count--;
	target = &files->hits[files->hit_count];
	memset(target, 0, sizeof(*target));
	target->part = part;
	if (file != NULL) {
		(void)snprintf(target->account, sizeof(target->account), "%s", file->account);
		(void)snprintf(target->key, sizeof(target->key), "%s", file->key);
	}
	files->hit_count++;
	return SE_CLOUD_FILES_FIRST + (int)files->hit_count - 1;
}

/* Tells whether the keyboard is on a control. */
static int
files_focused(
	const struct se_app *app,
	unsigned part,
	const struct se_cloud_file *file)
{
	const struct se_cloud_file_target *focus;
	int differs;

	/* The same control of the same row. */
	focus = &app->cloud.files.focus;
	if (focus->part != part)
		return 0;
	if (file == NULL) {
		if (focus->key[0] != '\0')
			return 0;
		return 1;
	}
	differs = strcmp(focus->key, file->key);
	if (differs != 0)
		return 0;
	differs = strcmp(focus->account, file->account);
	if (differs != 0)
		return 0;
	return 1;
}

/* Draws the keyboard's ring around a control that has it. */
static void
files_ring(
	struct se_app *app,
	struct kl_canvas *canvas,
	unsigned part,
	const struct se_cloud_file *file,
	int x,
	int y,
	int width,
	int height,
	float radius)
{
	int focused;

	/* Only the focused one. */
	focused = files_focused(app, part, file);
	if (focused == 0)
		return;
	kl_canvas_round_border(canvas, (float)x - 2.0f, (float)y - 2.0f, (float)width + 4.0f, (float)height + 4.0f, radius + 2.0f, 2.0f, SE_COLOR_ACCENT);
}

/* Scrolls the pane so that the focused control's row is in it, when the keyboard has just moved there. */
static void
files_reveal(
	struct se_app *app,
	unsigned part,
	const struct se_cloud_file *file,
	int y,
	int height)
{
	struct kl_rect pane;
	int focused;
	int top;
	int bottom;

	/* Only just after a move, and only for the focused one. */
	if (app->cloud.files.reveal == 0)
		return;
	focused = files_focused(app, part, file);
	if (focused == 0)
		return;
	app->cloud.files.reveal = 0;

	/* Above the pane, or below it (the whole row, or its top when taller). */
	pane = files_pane(app);
	top = pane.y + 8;
	bottom = pane.y + pane.height - 8;
	if (y < top) {
		app->page_scroll -= top - y;
		if (app->page_scroll < 0)
			app->page_scroll = 0;
		app->dirty = 1;
		return;
	}
	if (y + height > bottom) {
		if (height > bottom - top)
			height = bottom - top;
		app->page_scroll += y + height - bottom;
		app->dirty = 1;
	}
}

/* Gives a row's name, or the words for one that has none, with how many items it stands for. */
static void
files_name(
	const struct se_cloud_file *file,
	char *name,
	size_t room)
{
	const char *number;
	char count[32];
	char items[128];
	size_t length;

	/* The name, else the number of its key. */
	if (file->name[0] != '\0') {
		(void)snprintf(name, room, "%s", file->name);
	} else {
		number = strchr(file->key, ':');
		if (number != NULL) {
			number++;
		} else {
			number = file->key;
		}
		(void)kl_tr_format(name, room, kl_tr("A file with no known name {1}"), number, (const char *)NULL);
	}

	/* A row that stands for several says how many. */
	if (file->count <= 1U)
		return;
	(void)snprintf(count, sizeof(count), "%u", (unsigned)file->count);
	(void)kl_tr_format(items, sizeof(items), kl_tr("{1} items"), count, (const char *)NULL);
	length = strlen(name);
	(void)snprintf(name + length, room - length, " (%s)", items);
}

/* Writes where a file is: its service, its folder and its size. */
static void
files_where(
	const struct se_app *app,
	const struct se_cloud_file *file,
	char *text,
	size_t size)
{
	const struct se_cloud_account *account;
	const char *service;
	char amount[32];
	size_t length;

	/* The service of its account. */
	account = files_account(app, file->account);
	service = "OneDrive";
	if (account != NULL && account->service == KL_ONLINE_SERVICE_GOOGLE)
		service = kl_tr("Google Drive");
	(void)snprintf(text, size, "%s", service);

	/* The folder and the size. */
	length = strlen(text);
	if (file->place[0] != '\0')
		(void)snprintf(text + length, size - length, " / %s", file->place);
	if (file->size <= 0)
		return;
	se_bytes_text((uint64_t)file->size, amount, sizeof(amount));
	length = strlen(text);
	(void)snprintf(text + length, size - length, " \xc2\xb7 %s", amount);
}

/* Gives the listed account of an id, or NULL. */
static const struct se_cloud_account *
files_account(
	const struct se_app *app,
	const char *id)
{
	unsigned index;
	int differs;

	/* Each listed. */
	for (index = 0U; index < app->cloud.count; index++) {
		differs = strcmp(app->cloud.accounts[index].id, id);
		if (differs == 0)
			return &app->cloud.accounts[index];
	}
	return NULL;
}

/* Fits a text into a width, cutting out its middle with an ellipsis when it is longer. */
static void
files_elide(
	struct se_app *app,
	const char *text,
	unsigned pixels,
	int bold,
	int width,
	char *fitted,
	size_t size)
{
	size_t length;
	size_t keep;
	size_t head;
	size_t tail;
	int wide;

	/* The whole text when it fits. */
	(void)snprintf(fitted, size, "%s", text);
	length = strlen(fitted);
	wide = kl_text_width(app->text, fitted, length, pixels, bold);
	if (wide <= width)
		return;

	/* Fewer bytes of each end until the two with the ellipsis fit, cut at characters. */
	for (keep = length / 2U; keep > 2U; keep -= 1U) {
		head = keep;
		while (head > 0U && ((unsigned char)text[head] & 0xc0U) == 0x80U)
			head--;
		tail = length - keep;
		while (tail < length && ((unsigned char)text[tail] & 0xc0U) == 0x80U)
			tail++;
		(void)snprintf(fitted, size, "%.*s\xe2\x80\xa6%s", (int)head, text, text + tail);
		wide = kl_text_width(app->text, fitted, strlen(fitted), pixels, bold);
		if (wide <= width)
			return;
	}
}

/* Lists a row's controls in their order; returns how many there are. */
static unsigned
files_parts(
	const struct se_app *app,
	const struct se_cloud_file *file,
	unsigned *parts)
{
	const char *label;
	unsigned count;
	int enabled;
	int opened;
	int button;

	/* The row itself, its button, and the open box's. */
	count = 0U;
	parts[count++] = SE_CLOUD_FILE_HEAD;
	enabled = files_enabled(app, file);
	button = files_button_label(file, &label);
	if (button != 0 && enabled != 0)
		parts[count++] = SE_CLOUD_FILE_BUTTON;
	opened = files_opened(app, file);
	if (opened == 0)
		return count;
	if (enabled != 0 && (file->can & SE_CLOUD_CAN_RETRY) != 0U)
		parts[count++] = SE_CLOUD_FILE_AGAIN;
	if (enabled != 0 && (file->can & SE_CLOUD_CAN_RENAME) != 0U)
		parts[count++] = SE_CLOUD_FILE_RENAME;
	if (enabled != 0 && (file->can & SE_CLOUD_CAN_MOVE) != 0U)
		parts[count++] = SE_CLOUD_FILE_MOVE;
	if (enabled != 0 && (file->can & SE_CLOUD_CAN_DISCARD) != 0U)
		parts[count++] = SE_CLOUD_FILE_DISCARD;
	if ((file->can & SE_CLOUD_CAN_OPEN) != 0U)
		parts[count++] = SE_CLOUD_FILE_OPEN;
	if (file->detail != NULL)
		parts[count++] = SE_CLOUD_FILE_COPY;
	return count;
}

/* Lists the controls above the rows; returns how many there are. */
static unsigned
files_top_parts(
	const struct se_app *app,
	unsigned *parts)
{
	const struct se_cloud_files *files;
	unsigned count;

	/* The way back, the moved folder, and Try all again. */
	files = &app->cloud.files;
	count = 0U;
	parts[count++] = SE_CLOUD_FILE_BACK;
	if (files->moved[0] != '\0')
		parts[count++] = SE_CLOUD_FILE_OPEN_MOVED;
	if (files->count != 0U && app->cloud.sync.status[2].running != 0)
		parts[count++] = SE_CLOUD_FILE_ALL;
	return count;
}

/*
 * Moves the keyboard to the next control (or the one before), entering at
 * the first (or last) and leaving past the other end.  Returns 1.
 */
static int
files_step(
	struct se_app *app,
	int direction)
{
	struct se_cloud_files *files;
	const struct se_cloud_file *file;
	unsigned tops[4];
	unsigned parts[8];
	unsigned top_count;
	unsigned count;
	unsigned at;
	size_t row;
	int differs;

	/* Where the keyboard is: above the rows, in one, or nowhere. */
	files = &app->cloud.files;
	top_count = files_top_parts(app, tops);
	row = files->count;
	if (files->focus.key[0] != '\0') {
		for (row = 0U; row < files->count; row++) {
			file = &files->rows[files->order[row]];
			differs = strcmp(file->key, files->focus.key);
			if (differs == 0)
				differs = strcmp(file->account, files->focus.account);
			if (differs == 0)
				break;
		}
	}

	/* From outside, into the first control or the last. */
	if (files->focus.part == SE_CLOUD_FILE_NONE || (files->focus.key[0] != '\0' && row == files->count)) {
		if (direction > 0) {
			files_focus_on(app, tops[0], NULL);
			return 1;
		}
		if (files->count == 0U) {
			files_focus_on(app, tops[top_count - 1U], NULL);
			return 1;
		}
		file = &files->rows[files->order[files->count - 1U]];
		count = files_parts(app, file, parts);
		files_focus_on(app, parts[count - 1U], file);
		return 1;
	}

	/* Above the rows. */
	if (files->focus.key[0] == '\0') {
		for (at = 0U; at < top_count && tops[at] != files->focus.part; at++)
			continue;
		if (direction > 0 && at + 1U < top_count) {
			files_focus_on(app, tops[at + 1U], NULL);
		} else if (direction > 0 && files->count != 0U) {
			files_focus_on(app, SE_CLOUD_FILE_HEAD, &files->rows[files->order[0]]);
		} else if (direction < 0 && at > 0U && at < top_count) {
			files_focus_on(app, tops[at - 1U], NULL);
		} else {
			files_focus_on(app, SE_CLOUD_FILE_NONE, NULL);
		}
		return 1;
	}

	/* In a row: its next control, else the next row's. */
	file = &files->rows[files->order[row]];
	count = files_parts(app, file, parts);
	for (at = 0U; at < count && parts[at] != files->focus.part; at++)
		continue;
	if (at == count)
		at = 0U;
	if (direction > 0 && at + 1U < count) {
		files_focus_on(app, parts[at + 1U], file);
		return 1;
	}
	if (direction < 0 && at > 0U) {
		files_focus_on(app, parts[at - 1U], file);
		return 1;
	}
	if (direction > 0) {
		if (row + 1U < files->count) {
			files_focus_on(app, SE_CLOUD_FILE_HEAD, &files->rows[files->order[row + 1U]]);
		} else {
			files_focus_on(app, SE_CLOUD_FILE_NONE, NULL);
		}
		return 1;
	}
	if (row == 0U) {
		files_focus_on(app, tops[top_count - 1U], NULL);
		return 1;
	}
	file = &files->rows[files->order[row - 1U]];
	count = files_parts(app, file, parts);
	files_focus_on(app, parts[count - 1U], file);
	return 1;
}

/* Puts the keyboard on a control, which the next frame scrolls into view. */
static void
files_focus_on(
	struct se_app *app,
	unsigned part,
	const struct se_cloud_file *file)
{
	struct se_cloud_file_target *focus;

	/* The control. */
	focus = &app->cloud.files.focus;
	memset(focus, 0, sizeof(*focus));
	focus->part = part;
	if (file != NULL && part != SE_CLOUD_FILE_NONE) {
		(void)snprintf(focus->account, sizeof(focus->account), "%s", file->account);
		(void)snprintf(focus->key, sizeof(focus->key), "%s", file->key);
	}
	app->cloud.files.reveal = 1;
	app->dirty = 1;
	se_log("CLOUD files focus=%u", part);
}

/* Carries out a control. */
static void
files_do(
	struct se_app *app,
	unsigned part,
	const struct se_cloud_file *file)
{
	struct se_cloud_files *files;
	int opened;
	int enabled;
	size_t length;

	/* The view's own. */
	files = &app->cloud.files;
	app->dirty = 1;
	if (part == SE_CLOUD_FILE_BACK) {
		se_cloud_files_leave(app);
		app->page_scroll = 0;
		return;
	}
	if (part == SE_CLOUD_FILE_OPEN_MOVED) {
		files_open_folder(app, files->moved);
		return;
	}
	if (part == SE_CLOUD_FILE_ALL) {
		se_cloud_files_send_all(app);
		return;
	}
	if (file == NULL)
		return;

	/* A row opens or closes. */
	if (part == SE_CLOUD_FILE_HEAD) {
		opened = files_opened(app, file);
		memset(&files->open, 0, sizeof(files->open));
		if (opened == 0) {
			(void)snprintf(files->open.account, sizeof(files->open.account), "%s", file->account);
			(void)snprintf(files->open.key, sizeof(files->open.key), "%s", file->key);
		}
		return;
	}

	/* The folder opens in Files, whatever the daemon does. */
	if (part == SE_CLOUD_FILE_OPEN) {
		files_open_folder(app, file->folder);
		return;
	}

	/* The details are copied, whatever the daemon does. */
	if (part == SE_CLOUD_FILE_COPY) {
		if (file->detail != NULL && app->kl_window != NULL) {
			length = strlen(file->detail);
			kl_window_copy(app->kl_window, file->detail, length);
		}
		return;
	}

	/* The rest asks the daemon, one request a row at a time. */
	enabled = files_enabled(app, file);
	if (enabled == 0)
		return;
	if (part == SE_CLOUD_FILE_BUTTON) {
		part = SE_CLOUD_FILE_AGAIN;
		if (file->renaming != 0U && (file->can & SE_CLOUD_CAN_RENAME) != 0U)
			part = SE_CLOUD_FILE_RENAME;
	}
	if (part == SE_CLOUD_FILE_RENAME) {
		files_rename(app, file);
		return;
	}
	if (part == SE_CLOUD_FILE_DISCARD) {
		files_discard(app, file);
		return;
	}
	se_cloud_files_send(app, part, file, NULL);
}

/* Asks for the new name in a popup, a usable one of the old filled in and selected. */
static void
files_rename(
	struct se_app *app,
	const struct se_cloud_file *file)
{
	struct se_cloud_files *files;
	char name[FILES_TITLE];
	char suggested[FILES_TITLE];

	/* The row asked about. */
	files = &app->cloud.files;
	(void)snprintf(files->asked.account, sizeof(files->asked.account), "%s", file->account);
	(void)snprintf(files->asked.key, sizeof(files->asked.key), "%s", file->key);

	/* The popup and its field. */
	files_name(file, name, sizeof(name));
	se_dialog_open(app, files_rename_act, files_rename_ready);
	se_dialog_step(app, kl_tr("Rename"), 0U, 0U, name, kl_tr("Change"), 0);
	se_dialog_field(app, kl_tr("Name"), "", SE_FIELD_TEXT, 255U);
	files_suggest(file->name, suggested, sizeof(suggested));
	se_dialog_set_text(app, 0U, suggested);
	app->dialog.fields[0].anchor = 0U;
}

/* The popup of the new name: its button sends it. */
static void
files_rename_act(
	struct se_app *app,
	unsigned action)
{
	struct se_cloud_file *file;
	char name[FILES_TITLE];

	/* Cancel, or the popup left alone. */
	if (action != SE_DIALOG_PRIMARY) {
		if (action == SE_DIALOG_CANCEL)
			se_dialog_close(app);
		return;
	}

	/* The row still there, asked to take the name. */
	(void)snprintf(name, sizeof(name), "%s", se_dialog_text(app, 0U));
	file = se_cloud_files_find(app, app->cloud.files.asked.account, app->cloud.files.asked.key);
	se_dialog_close(app);
	if (file != NULL)
		se_cloud_files_send(app, SE_CLOUD_FILE_RENAME, file, name);
}

/* Tells whether the name typed may be sent: not empty, and no slash. */
static int
files_rename_ready(
	const struct se_app *app)
{
	const char *name;
	const char *slash;

	/* What was typed. */
	name = se_dialog_text(app, 0U);
	slash = strchr(name, '/');
	if (name[0] == '\0' || slash != NULL)
		return 0;
	return 1;
}

/* Makes a name the service would take out of one it refused: the refused characters and the spaces and dots at the end go. */
static void
files_suggest(
	const char *name,
	char *out,
	size_t room)
{
	static const char refused[] = "\"*:<>?/\\|";
	const char *found;
	size_t length;
	size_t index;

	/* The refused characters and controls become underscores. */
	(void)snprintf(out, room, "%s", name);
	for (index = 0U; out[index] != '\0'; index++) {
		found = strchr(refused, out[index]);
		if (found != NULL || (unsigned char)out[index] < 0x20U)
			out[index] = '_';
	}

	/* No space or dot at the end. */
	length = strlen(out);
	while (length > 0U && (out[length - 1U] == ' ' || out[length - 1U] == '.'))
		out[--length] = '\0';
}

/* Asks before discarding, saying what is lost; Enter keeps the file. */
static void
files_discard(
	struct se_app *app,
	const struct se_cloud_file *file)
{
	struct se_cloud_files *files;
	struct tm parts;
	const struct tm *local;
	char name[FILES_TITLE];
	char title[FILES_TEXT];
	char body[FILES_TEXT];
	char date[32];
	time_t old;

	/* The row asked about. */
	files = &app->cloud.files;
	(void)snprintf(files->asked.account, sizeof(files->asked.account), "%s", file->account);
	(void)snprintf(files->asked.key, sizeof(files->asked.key), "%s", file->key);

	/* The service's version stays, or nothing does. */
	files_name(file, name, sizeof(name));
	(void)kl_tr_format(title, sizeof(title), kl_tr("Discard the changes to \"{1}\"?"), name, (const char *)NULL);
	date[0] = '\0';
	old = (time_t)file->old;
	local = NULL;
	if (file->old > 0)
		local = localtime_r(&old, &parts);
	if (local != NULL)
		(void)strftime(date, sizeof(date), "%Y-%m-%d", local);
	if (date[0] != '\0') {
		(void)kl_tr_format(body, sizeof(body), kl_tr("It goes back to the version of {1}. Your changes on this computer are lost."), date, (const char *)NULL);
	} else {
		(void)snprintf(body, sizeof(body), "%s", kl_tr("This file is not kept anywhere."));
	}

	/* Cancel is the popup's button, so Enter keeps the file; Discard stands apart. */
	se_dialog_open(app, files_discard_act, NULL);
	se_dialog_step(app, title, 0U, 0U, body, kl_tr("Cancel"), 0);
	se_dialog_apart(app, kl_tr("Discard"));
}

/* The popup before discarding: only the Discard button sends it. */
static void
files_discard_act(
	struct se_app *app,
	unsigned action)
{
	struct se_cloud_file *file;

	/* Cancel, Enter and Esc keep the file; an idle popup stays. */
	if (action == SE_DIALOG_PRIMARY || action == SE_DIALOG_CANCEL) {
		se_dialog_close(app);
		return;
	}
	if (action != SE_DIALOG_OTHER)
		return;

	/* The row still there, discarded. */
	file = se_cloud_files_find(app, app->cloud.files.asked.account, app->cloud.files.asked.key);
	se_dialog_close(app);
	if (file != NULL)
		se_cloud_files_send(app, SE_CLOUD_FILE_DISCARD, file, NULL);
}

/* Opens a folder in Files (the documents' folder when it was not told whole). */
static void
files_open_folder(
	struct se_app *app,
	const char *path)
{
	const char *arguments[3];
	const char *home;
	struct kl_launch_options options;
	char documents[512];
	int error;

	/* The folder. */
	arguments[0] = FILES_PROGRAM;
	arguments[1] = path;
	arguments[2] = NULL;
	if (arguments[1][0] != '/') {
		home = getenv("HOME");
		if (home == NULL)
			return;
		(void)snprintf(documents, sizeof(documents), "%s/Documents", home);
		arguments[1] = documents;
	}

	/* On its own. */
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	error = kl_launch(app->kl_app, &options);
	se_log("CLOUD files open error=%d", error);
}
