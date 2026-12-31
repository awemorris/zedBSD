/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sheets of the library's window (see library-view.h), which stand in the
 * right panel in place of the search and the list: the card that asks how far
 * back to clear the history, the sheet that edits a bookmark's name and address
 * or a folder's name, the one that names a new folder and the one that moves an
 * item to a folder.  What is not drawn takes no input, so that the rows wait
 * behind a sheet unused.  The question before a folder with bookmarks in it
 * goes is a dialog over the window (kl_dialog), the rows drawn behind it.
 *
 * The address is read as the URL's field is (location.c), except that words for
 * a search are no address; one left as it was is kept as it is.  "Save" is
 * faded while the sheet has nothing to save, and while a change waits for its
 * answer (library_view_answer).
 */

#include "shell/library-view.h"

#include "shell/location.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The card: the sizes of its title and words, their lines' height, the items' width and the room between its parts. */
#define SHEET_TEXT_CARD		16U
#define SHEET_TEXT_BODY		13U
#define SHEET_LINE		20
#define SHEET_CARD_ITEMS	320
#define SHEET_CARD_GAP		12
#define SHEET_BODY_LINES	6
#define SHEET_BODY_MAX		512U

/* The sheets that edit: the fields' widest, the address's height (three lines) and a label's. */
#define SHEET_FIELD_MAX		480
#define SHEET_AREA_HEIGHT	76
#define SHEET_LABEL_HEIGHT	20

/* The sheet that moves: how far one depth moves right, the room at a row's ends and the icon's size. */
#define SHEET_INDENT		16
#define SHEET_ROW_PAD		8
#define SHEET_ICON_SIZE		16

/* The room of the question before a folder goes. */
#define SHEET_QUESTION_MAX	640U

static void sheet_open(struct library_view *view, int sheet);
static void sheet_edit_draw(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, struct library_act *act);
static int sheet_label(const struct kl_style *style, const char *words, int x, int y, int width);
static unsigned sheet_address(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect);
static void sheet_one_line(struct kl_text_area *area);
static int sheet_ready(struct library_view *view, struct bookmark_change *change);
static int sheet_url(struct library_view *view, const struct bookmark *item, const char **url);
static int sheet_blank(const char *words);
static void sheet_move_draw(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, struct library_act *act);
static void sheet_move_row(const struct library_view *view, const struct kl_style *style, long row, const struct kl_rect *rect, kl_color ink, int selected);
static uint32_t sheet_folder_of_row(const struct library_view *view, long row);
static int sheet_movable(const struct library_view *view, uint32_t folder);
static void sheet_ask(struct library_view *view, const struct bookmark_change *change, struct library_act *act);
static void sheet_clear_draw(struct library_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, struct library_act *act);
static int sheet_body(const struct kl_style *style, const char *body, int x, int y, int width);
static void sheet_clear(struct library_view *view, struct library_act *act);

/*
 * Draws the sheet shown and says in *act what the person chose in it.
 */
void
library_sheet_draw(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	struct library_act *act)
{
	/* The card that clears the history. */
	if (view->sheet == LIBRARY_SHEET_CLEAR)
		sheet_clear_draw(view, ui, style, panel, act);

	/* The sheets of the bookmarks. */
	if (view->sheet == LIBRARY_SHEET_EDIT || view->sheet == LIBRARY_SHEET_FOLDER)
		sheet_edit_draw(view, ui, style, panel, act);

	/* The move's sheet draws its own list. */
	if (view->sheet == LIBRARY_SHEET_MOVE)
		sheet_move_draw(view, ui, style, panel, act);
}

/*
 * Shows the card that asks what to clear, the last hour chosen and the
 * keyboard on Cancel.
 */
void
library_sheet_clear(
	struct library_view *view)
{
	/* The card, its keyboard on Cancel. */
	sheet_open(view, LIBRARY_SHEET_CLEAR);
	view->span = LIBRARY_SPAN_HOUR;
	view->focus_wanted = LIBRARY_ID_CANCEL;
}

/*
 * Shows the sheet that edits the bookmark or folder of an id, its name as it
 * is and the keyboard in it.
 */
void
library_sheet_edit(
	struct library_view *view,
	uint32_t id)
{
	const struct bookmark *item;

	/* One that is there. */
	if (view->bookmarks == NULL)
		return;

	/* Finds the item being edited. */
	item = bookmark_find(view->bookmarks, id);
	if (item == NULL)
		return;

	/* The sheet with its words. */
	sheet_open(view, LIBRARY_SHEET_EDIT);
	view->target = id;
	view->target_folder = 0;
	if (item->url == NULL)
		view->target_folder = 1;

	/* Fills the fields with its name, and a bookmark's address. */
	kl_field_set(&view->name, item->title);
	if (item->url != NULL)
		kl_text_area_set(&view->address, item->url);

	/* The keyboard goes to the name. */
	view->focus_wanted = LIBRARY_ID_NAME;
}

/*
 * Shows the sheet that names a new folder in a folder, the name it starts with
 * selected to be typed over.
 */
void
library_sheet_folder(
	struct library_view *view,
	uint32_t parent)
{
	/* The sheet with its name selected. */
	sheet_open(view, LIBRARY_SHEET_FOLDER);
	view->target = parent;
	view->target_folder = 1;
	kl_field_set(&view->name, kl_tr("New Folder"));
	view->name.anchor = 0U;
	view->name.caret = view->name.length;
	view->focus_wanted = LIBRARY_ID_NAME;
}

/*
 * Shows the sheet that moves the item of an id, the folder it is in chosen.
 */
void
library_sheet_move(
	struct library_view *view,
	uint32_t id)
{
	const struct bookmark *item;
	size_t index;

	/* One that is there. */
	if (view->bookmarks == NULL)
		return;

	/* Finds the item being moved. */
	item = bookmark_find(view->bookmarks, id);
	if (item == NULL)
		return;

	/* The sheet with the folders. */
	sheet_open(view, LIBRARY_SHEET_MOVE);
	view->target = id;
	view->target_folder = 0;
	if (item->url == NULL)
		view->target_folder = 1;

	/* Chooses the folder it is in now. */
	view->move_list.selected = 0;
	for (index = 0U; index < view->folder_count; index++) {
		if (view->bookmarks->items[view->folders[index]].id == item->parent)
			view->move_list.selected = (long)index + 1L;
	}

	/* Shows the list from its top. */
	kl_scroll_move_to(&view->move_list.scroll, 0.0, 0.0, 0, view->frame_us);
	view->focus_wanted = LIBRARY_ID_MOVE_LIST;
}

/*
 * Asks before the folder of an id goes with all that is in it.
 */
void
library_sheet_delete(
	struct library_view *view,
	uint32_t id)
{
	sheet_open(view, LIBRARY_SHEET_DELETE);
	view->target = id;
	view->target_folder = 1;
}

/*
 * Draws the question over the window, and asks for the removal on "Delete".
 */
void
library_sheet_dialog(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *area,
	struct library_act *act)
{
	struct bookmark_change change;
	const struct bookmark *folder;
	const char *labels[2];
	char title[SHEET_QUESTION_MAX];
	int failed;
	int chosen;

	/* Only while it asks. */
	if (view->sheet != LIBRARY_SHEET_DELETE || view->bookmarks == NULL)
		return;

	/* Finds the folder asked about. */
	folder = bookmark_find(view->bookmarks, view->target);
	if (folder == NULL)
		return;

	/* The question, naming the folder. */
	failed = kl_tr_format(title, sizeof(title), kl_tr("Delete \"{1}\"?"), folder->title, (const char *)NULL);
	if (failed != 0)
		(void)snprintf(title, sizeof(title), "Delete \"%s\"?", folder->title);

	/* Draws the question. */
	labels[0] = kl_tr("Delete");
	labels[1] = kl_tr("Cancel");
	chosen = kl_dialog(ui, style, LIBRARY_ID_DIALOG, area, title, kl_tr("The bookmarks in this folder are deleted too."), labels, 2);
	if (chosen < 0)
		return;

	/* The question goes either way. */
	library_sheet_close(view);
	if (chosen != 0 || view->changing)
		return;

	/* The removal, the row at its place chosen after it. */
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_REMOVE;
	change.id = view->target;
	sheet_ask(view, &change, act);
	view->sheet_sent = 0;
}

/*
 * Takes the sheet away with nothing done, the keyboard going back to what
 * opened it.
 */
void
library_sheet_close(
	struct library_view *view)
{
	/* The keyboard returns to the button of the card that clears, else to the list. */
	view->focus_wanted = LIBRARY_ID_LIST;
	if (view->sheet == LIBRARY_SHEET_CLEAR)
		view->focus_wanted = LIBRARY_ID_CLEAR_OPEN;

	/* The sheet goes. */
	view->sheet = LIBRARY_SHEET_NONE;
	view->sheet_sent = 0;
	view->message[0] = '\0';
	view->redraw = 1;
}

/* Puts a sheet in place of the list, nothing of the rows left waiting. */
static void
sheet_open(
	struct library_view *view,
	int sheet)
{
	view->sheet = sheet;
	view->sheet_sent = 0;
	view->message[0] = '\0';
	view->opening = LIBRARY_ACT_NONE;
	view->menu_wanted = 0;
	view->redraw = 1;
}

/* Draws the sheet that edits an item or names a new folder, and asks for the change on "Save" or Enter. */
static void
sheet_edit_draw(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	struct library_act *act)
{
	struct bookmark_change change;
	struct kl_rect rect;
	const char *title;
	unsigned changes;
	unsigned flags;
	int inner;
	int ready;
	int save;
	int cancel;
	int pressed;
	int x;
	int y;

	/* The title of what the sheet does. */
	x = panel->x + LIBRARY_PADDING;
	y = panel->y + LIBRARY_PADDING;
	inner = panel->width - 2 * LIBRARY_PADDING;
	title = kl_tr("Edit Bookmark");
	if (view->target_folder)
		title = kl_tr("Rename Folder");

	/* A new folder has its own title. */
	if (view->sheet == LIBRARY_SHEET_FOLDER)
		title = kl_tr("New Folder");

	/* Draws the title. */
	(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_CARD, y, style->theme->control_height),
	    title, SHEET_TEXT_CARD, 1, inner, style->theme->text);
	y += style->theme->control_height;
	rect.x = x;
	rect.width = inner;
	if (rect.width > SHEET_FIELD_MAX)
		rect.width = SHEET_FIELD_MAX;

	/* The name. */
	y = sheet_label(style, kl_tr("Name"), x, y, rect.width);
	rect.y = y;
	rect.height = style->theme->control_height;
	changes = kl_field(ui, style, LIBRARY_ID_NAME, &rect, &view->name, "");
	y += rect.height + LIBRARY_GAP;

	/* A bookmark's address below it. */
	if (!view->target_folder) {
		y = sheet_label(style, kl_tr("Address"), x, y, rect.width);
		rect.y = y;
		rect.height = SHEET_AREA_HEIGHT;
		changes |= sheet_address(view, ui, style, &rect);
		y += rect.height + LIBRARY_GAP;
	}

	/* Enter in a field saves, Esc cancels. */
	save = 0;
	if ((changes & KL_FIELD_SUBMITTED) != 0U)
		save = 1;

	/* A field cancelled. */
	cancel = 0;
	if ((changes & KL_FIELD_CANCELLED) != 0U)
		cancel = 1;

	/* Why the last change failed. */
	if (view->message[0] != '\0') {
		(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_BODY, y, SHEET_LINE),
		    view->message, SHEET_TEXT_BODY, 0, inner, style->theme->danger);
		y += SHEET_LINE;
	}

	/* What would be saved; while a change waits, the words the act points to are left as they are. */
	ready = 0;
	if (!view->changing)
		ready = sheet_ready(view, &change);

	/* "Save", faded with nothing to save or while a change waits, and "Cancel" beside it. */
	flags = KL_BUTTON_PRIMARY;
	if (!ready)
		flags |= KL_BUTTON_DISABLED;

	/* Places the Save button. */
	rect.y = y + SHEET_CARD_GAP - LIBRARY_GAP;
	rect.width = kl_button_width(style, kl_tr("Save"));
	rect.height = style->theme->control_height;
	pressed = kl_button(ui, style, LIBRARY_ID_SAVE, &rect, kl_tr("Save"), flags);
	if (pressed)
		save = 1;

	/* The Cancel button goes beside it. */
	rect.x += rect.width + LIBRARY_GAP;
	rect.width = kl_button_width(style, kl_tr("Cancel"));
	flags = 0U;
	if (view->sheet_sent)
		flags = KL_BUTTON_DISABLED;

	/* Draws Cancel. */
	pressed = kl_button(ui, style, LIBRARY_ID_CANCEL, &rect, kl_tr("Cancel"), flags);
	if (pressed)
		cancel = 1;

	/* Cancel or Esc leaves the sheet with nothing asked. */
	if (cancel && !view->sheet_sent) {
		library_sheet_close(view);
		return;
	}

	/* The change, one at a time. */
	if (!save || !ready)
		return;

	/* A change asked keeps no removed row. */
	view->removed_row = -1;
	sheet_ask(view, &change, act);
}

/* Writes a field's label and gives where the field goes. */
static int
sheet_label(
	const struct kl_style *style,
	const char *words,
	int x,
	int y,
	int width)
{
	(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_BODY, y, SHEET_LABEL_HEIGHT), words, SHEET_TEXT_BODY, 0, width, style->theme->text_secondary);

	/* Succeeded: the y below the label. */
	return y + SHEET_LABEL_HEIGHT;
}

/*
 * Draws the address, an area of a few lines as a URL can be long; it holds one
 * line, so that Enter asks to save (KL_FIELD_SUBMITTED) and the line breaks of
 * a pasted text are taken out.
 */
static unsigned
sheet_address(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect)
{
	static char before[KL_TEXT_AREA_MAX];
	const char *text;
	unsigned changes;
	size_t from;
	size_t to;
	int entered;
	int same;

	/* The text before the frame, and what was selected. */
	memcpy(before, view->address.text, view->address.length + 1U);
	from = view->address.anchor;
	to = view->address.caret;
	if (from > to) {
		from = view->address.caret;
		to = view->address.anchor;
	}

	/* Draws the address and takes what was typed in it. */
	changes = kl_text_area(ui, style, LIBRARY_ID_ADDRESS, rect, &view->address, NULL);
	if ((changes & KL_FIELD_CHANGED) == 0U)
		return changes;

	/* Enter put a line break in place of the selection. */
	text = view->address.text;
	entered = 0;
	if (view->address.length > from && text[from] == '\n') {
		same = strncmp(text, before, from);
		if (same == 0) {
			same = strcmp(text + from + 1U, before + to);
			if (same == 0)
				entered = 1;
		}
	}

	/* The address stays one line. */
	sheet_one_line(&view->address);
	view->redraw = 1;
	if (entered)
		changes |= KL_FIELD_SUBMITTED;

	/* Succeeded: what the field reports. */
	return changes;
}

/* Takes the line breaks out of an area's text, the caret and the selection moving back with what goes. */
static void
sheet_one_line(
	struct kl_text_area *area)
{
	size_t read;
	size_t write;
	size_t caret;
	size_t anchor;

	/* Each byte but a line break moves down over the ones gone. */
	write = 0U;
	caret = area->caret;
	anchor = area->anchor;
	for (read = 0U; read < area->length; read++) {
		if (area->text[read] == '\n' || area->text[read] == '\r') {
			if (read < area->caret)
				caret--;

			/* A newline before the anchor moves it back. */
			if (read < area->anchor)
				anchor--;

			/* The newline is not kept. */
			continue;
		}

		/* Keeps the byte. */
		area->text[write] = area->text[read];
		write++;
	}

	/* Ends the text at its new length. */
	area->text[write] = '\0';
	area->length = write;
	area->caret = caret;
	area->anchor = anchor;
}

/* Tells whether the sheet's words can be saved, and gives the change that would save them. */
static int
sheet_ready(
	struct library_view *view,
	struct bookmark_change *change)
{
	const struct bookmark *item;
	const char *url;
	int blank;
	int ready;

	/* The change begins empty. */
	memset(change, 0, sizeof(*change));
	blank = sheet_blank(view->name.text);
	(void)strncpy(view->change_title, view->name.text, sizeof(view->change_title) - 1U);
	view->change_title[sizeof(view->change_title) - 1U] = '\0';
	change->title = view->change_title;

	/* A new folder at the end of the folder, with the name it was given. */
	if (view->sheet == LIBRARY_SHEET_FOLDER) {
		change->kind = BOOKMARK_ADD;
		change->parent = view->target;
		change->when_ms = view->now_ms;
		if (blank)
			return 0;

		/* A new folder can be saved once it has a name. */
		return 1;
	}

	/* A folder's new name. */
	change->kind = BOOKMARK_EDIT;
	change->id = view->target;
	if (view->target_folder) {
		if (blank)
			return 0;

		/* A folder can be saved once it has a name. */
		return 1;
	}

	/* A bookmark's address, and its name (the address without one). */
	if (view->bookmarks == NULL)
		return 0;

	/* Finds the bookmark being edited. */
	item = bookmark_find(view->bookmarks, view->target);
	if (item == NULL || item->url == NULL)
		return 0;

	/* Takes the address typed. */
	ready = sheet_url(view, item, &url);
	if (!ready)
		return 0;

	/* The new address, and a name for an address left without one. */
	change->url = url;
	if (blank && url != NULL)
		change->title = url;

	/* A bookmark kept at its address takes that as its name. */
	if (blank && url == NULL)
		change->title = item->url;

	/* Succeeded: it can be saved. */
	return 1;
}

/*
 * Reads the address: left as it was, *url is NULL to keep it; else *url is the
 * URL the URL's field would open, without a user's name, when it is one a
 * bookmark keeps.  Returns 1 when there is an address to save.
 */
static int
sheet_url(
	struct library_view *view,
	const struct bookmark *item,
	const char **url)
{
	static char typed[SHELL_LOCATION_OUT_MAX];
	enum shell_typed_kind kind;
	char *kept;
	int same;
	int blank;
	int error;

	/* The address as it was. */
	*url = NULL;
	same = strcmp(view->address.text, item->url);
	if (same == 0)
		return 1;

	/* A blank address keeps the old one. */
	blank = sheet_blank(view->address.text);
	if (blank)
		return 0;

	/* What the URL's field would open; words for a search are no address. */
	error = shell_location_typed(view->address.text, "", typed, sizeof(typed), &kind);
	if (error != 0 || kind == SHELL_TYPED_SEARCH)
		return 0;

	/* Keeps the URL as the bookmarks hold it. */
	error = history_url_keep(typed, &kept);
	if (error != 0)
		return 0;

	/* The view keeps it until the next reading. */
	free(view->change_url);
	view->change_url = kept;
	*url = view->change_url;

	/* Succeeded: an address to save. */
	return 1;
}

/* Tells whether words are nothing but spaces. */
static int
sheet_blank(
	const char *words)
{
	size_t index;

	/* Looks for a byte that is neither a space nor a tab. */
	for (index = 0U; words[index] != '\0'; index++) {
		if (words[index] != ' ' && words[index] != '\t')
			return 0;
	}

	/* Succeeded: the text is blank. */
	return 1;
}

/* Draws the card that asks how far back to clear, in the panel. */
static void
sheet_clear_draw(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	struct library_act *act)
{
	static const enum kl_icon icons[LIBRARY_SPANS] = { KL_ICON_RECENTS, KL_ICON_TODAY, KL_ICON_LIST, KL_ICON_TRASH };
	const char *labels[LIBRARY_SPANS];
	struct kl_rect item;
	struct kl_rect button;
	int inner;
	int index;
	int current;
	int pressed;
	int x;
	int y;

	/* The title. */
	x = panel->x + LIBRARY_PADDING;
	y = panel->y + LIBRARY_PADDING;
	inner = panel->width - 2 * LIBRARY_PADDING;
	(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_CARD, y, style->theme->control_height),
	    kl_tr("Clear history?"), SHEET_TEXT_CARD, 1, inner, style->theme->text);
	y += style->theme->control_height;

	/* What goes and what stays. */
	y = sheet_body(style, kl_tr("The pages you visited are removed from this computer. Bookmarks, cookies and signed-in sites stay."), x, y, inner);
	y += LIBRARY_GAP;

	/* How far back. */
	labels[LIBRARY_SPAN_HOUR] = kl_tr("Last hour");
	labels[LIBRARY_SPAN_TODAY] = kl_tr("Today");
	labels[LIBRARY_SPAN_WEEK] = kl_tr("Last 7 days");
	labels[LIBRARY_SPAN_ALL] = kl_tr("All time");
	item.x = x;
	item.width = inner;
	if (item.width > SHEET_CARD_ITEMS)
		item.width = SHEET_CARD_ITEMS;

	/* Draws one row for each span and marks the chosen one. */
	item.height = style->theme->row_height;
	for (index = 0; index < LIBRARY_SPANS; index++) {
		item.y = y;
		current = 0;
		if (index == view->span)
			current = 1;

		/* Chooses the span pressed. */
		pressed = kl_sidebar_item(ui, style, LIBRARY_ID_SPAN, (uint32_t)index, &item, icons[index], labels[index], current);
		if (pressed) {
			view->span = index;
			view->redraw = 1;
		}

		/* Goes below the row. */
		y += item.height;
	}

	/* Clear, and Cancel beside it. */
	button.x = x;
	button.y = y + SHEET_CARD_GAP;
	button.width = kl_button_width(style, kl_tr("Clear"));
	button.height = style->theme->control_height;
	pressed = kl_button(ui, style, LIBRARY_ID_CLEAR, &button, kl_tr("Clear"), KL_BUTTON_DANGER);
	if (pressed)
		sheet_clear(view, act);

	/* The Cancel button goes beside Clear. */
	button.x += button.width + LIBRARY_GAP;
	button.width = kl_button_width(style, kl_tr("Cancel"));
	pressed = kl_button(ui, style, LIBRARY_ID_CANCEL, &button, kl_tr("Cancel"), 0U);
	if (pressed && view->sheet != LIBRARY_SHEET_NONE)
		library_sheet_close(view);
}

/* Writes a card's words broken into lines, and gives the height they end at. */
static int
sheet_body(
	const struct kl_style *style,
	const char *body,
	int x,
	int y,
	int width)
{
	char line[SHEET_BODY_MAX];
	size_t length;
	int lines;

	/* Each line holds what fits; the spaces that ended it are passed over. */
	for (lines = 0; lines < SHEET_BODY_LINES && body[0] != '\0'; lines++) {
		length = kl_text_break(style->text, body, SHEET_TEXT_BODY, 0, width);
		if (length == 0U)
			break;

		/* Keeps a line to the room of the copy. */
		if (length >= sizeof(line))
			length = sizeof(line) - 1U;

		/* Draws the line. */
		memcpy(line, body, length);
		line[length] = '\0';
		(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_BODY, y, SHEET_LINE), line, SHEET_TEXT_BODY, 0, width, style->theme->text_secondary);
		y += SHEET_LINE;
		body += length;
		while (body[0] == ' ')
			body++;
	}

	/* Succeeded: where the words end. */
	return y;
}

/* Asks to remove every visit of the time the card chose, up to any later one (a clock that went back). */
static void
sheet_clear(
	struct library_view *view,
	struct library_act *act)
{
	int64_t today;
	int64_t unused;
	int64_t from;

	/* One removal at a time. */
	library_sheet_close(view);
	if (view->busy)
		return;

	/* Where the time begins. */
	from = INT64_MIN;
	if (view->span == LIBRARY_SPAN_HOUR)
		from = view->now_ms - 60LL * 60LL * 1000LL;

	/* Today reaches back to the day's start. */
	if (view->span == LIBRARY_SPAN_TODAY) {
		library_day(view->now_ms, &today, &unused);
		from = today;
	}

	/* The last week. */
	if (view->span == LIBRARY_SPAN_WEEK)
		from = view->now_ms - 7LL * 24LL * 60LL * 60LL * 1000LL;

	/* Asks to erase from that moment on. */
	act->kind = LIBRARY_ACT_ERASE;
	act->erase.from_ms = from;
	act->erase.to_ms = INT64_MAX;
	act->erase.url = NULL;
	act->erase.host = NULL;
	library_view_erasing(view, view->list.selected);
}

/* Draws the sheet that moves an item: the folders, the item's own and those in it faded, "Move" and "Cancel". */
static void
sheet_move_draw(
	struct library_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *panel,
	struct library_act *act)
{
	const struct bookmark *item;
	struct bookmark_change change;
	struct kl_rect list;
	struct kl_rect row;
	struct kl_rect button;
	kl_color ink;
	uint32_t folder;
	unsigned changes;
	unsigned row_changes;
	unsigned flags;
	size_t count;
	size_t first;
	size_t last;
	size_t index;
	int inner;
	int movable;
	int selected;
	int move;
	int cancel;
	int pressed;
	int x;
	int y;

	/* The item moved, while it is there. */
	if (view->bookmarks == NULL)
		return;

	/* Finds the item being moved. */
	item = bookmark_find(view->bookmarks, view->target);
	if (item == NULL)
		return;

	/* The title, and the item's name under it. */
	x = panel->x + LIBRARY_PADDING;
	y = panel->y + LIBRARY_PADDING;
	inner = panel->width - 2 * LIBRARY_PADDING;
	(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_CARD, y, style->theme->control_height),
	    kl_tr("Move To..."), SHEET_TEXT_CARD, 1, inner, style->theme->text);
	y += style->theme->control_height;
	y = sheet_label(style, item->title, x, y, inner);

	/* The root and the folders, over the buttons. */
	list.x = x;
	list.y = y;
	list.width = inner;
	if (list.width > SHEET_FIELD_MAX)
		list.width = SHEET_FIELD_MAX;

	/* The list fills what is left above the buttons. */
	list.height = panel->y + panel->height - LIBRARY_PADDING - style->theme->control_height - SHEET_CARD_GAP - y;
	if (list.height < style->theme->row_height)
		list.height = style->theme->row_height;

	/* The bookmarks' root and each folder are rows. */
	count = view->folder_count + 1U;
	move = 0;
	changes = kl_list_begin(ui, style, LIBRARY_ID_MOVE_LIST, &list, &view->move_list, count, &first, &last);
	if ((changes & KL_LIST_ACTIVATED) != 0U)
		move = 1;

	/* Draws the rows on screen. */
	for (index = first; index < last; index++) {
		row_changes = kl_list_row(ui, style, LIBRARY_ID_MOVE_LIST, &list, &view->move_list, index, &row, &ink);
		if ((row_changes & KL_LIST_ACTIVATED) != 0U)
			move = 1;

		/* Marks the chosen row. */
		selected = 0;
		if ((long)index == view->move_list.selected)
			selected = 1;

		/* Draws the folder of the row. */
		sheet_move_row(view, style, (long)index, &row, ink, selected);
	}

	/* Ends the list. */
	kl_list_end(ui, style, &list, &view->move_list);

	/* The folder chosen, if the item can go there. */
	movable = 0;
	folder = BOOKMARK_ROOT;
	if (view->move_list.selected >= 0 && (size_t)view->move_list.selected < count) {
		folder = sheet_folder_of_row(view, view->move_list.selected);
		movable = sheet_movable(view, folder);
	}

	/* "Move", faded without such a folder or while a change waits, and "Cancel" beside it. */
	flags = KL_BUTTON_PRIMARY;
	if (!movable || view->changing)
		flags |= KL_BUTTON_DISABLED;

	/* Places the Move button. */
	button.x = x;
	button.y = list.y + list.height + SHEET_CARD_GAP;
	button.width = kl_button_width(style, kl_tr("Move"));
	button.height = style->theme->control_height;
	pressed = kl_button(ui, style, LIBRARY_ID_MOVE, &button, kl_tr("Move"), flags);
	if (pressed)
		move = 1;

	/* The Cancel button goes beside it. */
	button.x += button.width + LIBRARY_GAP;
	button.width = kl_button_width(style, kl_tr("Cancel"));
	flags = 0U;
	if (view->sheet_sent)
		flags = KL_BUTTON_DISABLED;

	/* Draws Cancel. */
	cancel = kl_button(ui, style, LIBRARY_ID_CANCEL, &button, kl_tr("Cancel"), flags);
	if (cancel && !view->sheet_sent) {
		library_sheet_close(view);
		return;
	}

	/* Why the last change failed, beside them. */
	if (view->message[0] != '\0') {
		x = button.x + button.width + LIBRARY_GAP;
		(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_BODY, button.y, button.height),
		    view->message, SHEET_TEXT_BODY, 0, panel->x + panel->width - LIBRARY_PADDING - x, style->theme->danger);
	}

	/* The move, to the end of the folder; the row at its place is chosen if it left the folder shown. */
	if (!move || !movable || view->changing)
		return;

	/* Builds the move. */
	memset(&change, 0, sizeof(change));
	change.kind = BOOKMARK_MOVE;
	change.id = view->target;
	change.parent = folder;
	view->removed_row = -1;
	if (folder != (uint32_t)view->place)
		view->removed_row = view->list.selected;

	/* Asks for the change. */
	sheet_ask(view, &change, act);
}

/* Draws one folder of the sheet that moves, faded when the item cannot go there. */
static void
sheet_move_row(
	const struct library_view *view,
	const struct kl_style *style,
	long row,
	const struct kl_rect *rect,
	kl_color ink,
	int selected)
{
	const char *title;
	kl_color color;
	float top;
	uint32_t folder;
	int movable;
	int depth;
	int x;

	/* The root is at the left, each folder in it one step right. */
	title = kl_tr("Bookmarks");
	depth = 0;
	if (row > 0) {
		title = view->bookmarks->items[view->folders[row - 1]].title;
		depth = view->folder_depths[row - 1];
	}

	/* Whether the item can go into the folder of this row. */
	folder = sheet_folder_of_row(view, row);
	movable = sheet_movable(view, folder);
	color = ink;
	if (!movable && !selected)
		color = style->theme->text_faint;

	/* A deep folder stays at least half as wide as the list. */
	x = depth * SHEET_INDENT;
	if (x > rect->width / 2)
		x = rect->width / 2;

	/* Indents the folder by its depth. */
	x += rect->x + SHEET_ROW_PAD;
	top = (float)rect->y + (float)(rect->height - SHEET_ICON_SIZE) * 0.5f;
	kl_icon_draw(style->canvas, KL_ICON_FOLDER_LINE, (float)x, top, (float)SHEET_ICON_SIZE, color);
	x += SHEET_ICON_SIZE + SHEET_ROW_PAD;
	(void)kl_text_draw_fit(style->text, style->canvas, x, kl_text_center(SHEET_TEXT_BODY, rect->y, rect->height), title, SHEET_TEXT_BODY, 0,
	    rect->x + rect->width - SHEET_ROW_PAD - x, color);
}

/* Gives the folder of a row of the sheet that moves. */
static uint32_t
sheet_folder_of_row(
	const struct library_view *view,
	long row)
{
	if (row <= 0)
		return BOOKMARK_ROOT;

	/* Succeeded: the folder of the row. */
	return view->bookmarks->items[view->folders[row - 1]].id;
}

/* Tells whether the item moved can go into a folder: not into itself or into what is in it. */
static int
sheet_movable(
	const struct library_view *view,
	uint32_t folder)
{
	const struct bookmark *item;
	unsigned depth;

	/* Up from the folder to the root, the item not on the way. */
	for (depth = 0U; folder != BOOKMARK_ROOT && depth <= BOOKMARK_DEEPEST; depth++) {
		if (folder == view->target)
			return 0;

		/* Goes up to the folder's parent. */
		item = bookmark_find(view->bookmarks, folder);
		if (item == NULL)
			return 0;

		/* Looks at that one next. */
		folder = item->parent;
	}

	/* Succeeded: the item can go there. */
	return 1;
}

/* Gives a sheet's change to the frame's act; the sheet waits for its answer. */
static void
sheet_ask(
	struct library_view *view,
	const struct bookmark_change *change,
	struct library_act *act)
{
	act->kind = LIBRARY_ACT_CHANGE;
	act->change = *change;
	view->changing = 1;
	view->sheet_sent = 1;
	view->message[0] = '\0';
	view->redraw = 1;
}
