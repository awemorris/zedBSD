/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The information card of files (Get Info) and the
 * opening of files with an application.
 *
 * The card is drawn over the window like Quick Look: a table of what
 * info.c gathered (the owner and the permissions shown fully, as a BSD
 * user expects), the checksum computed when asked for, and a pill for each
 * way the file can be opened.  Opening a file from the window (a double
 * click, Enter) takes the first of those ways; the card's pills take any
 * of them.
 */

#include "files.h"
#include "mounts.h"

#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* The command of the way of last resort (open-with.c): the pager in a terminal. */
#define INFO_PAGER		"@terminal less %f"

/* The card's width, its padding, the width of its labels' column and the height of a row. */
#define INFO_WIDTH		580
#define INFO_PADDING		24
#define INFO_LABEL_WIDTH	132
#define INFO_ROW		22
#define INFO_HEADER		76

/* The height of a usual card, whose top the card keeps. */
#define INFO_USUAL_HEIGHT	540

/* The text sizes of the card. */
#define INFO_TEXT_NAME		16U
#define INFO_TEXT_ROW		12U

/* The most rows the card has (the attributes each take one). */
#define INFO_ROWS		(24 + FM_INFO_ATTRIBUTES)

/* How long a round of the checksum may take, in milliseconds. */
#define INFO_CHECKSUM_BUDGET	10U

/* The same for adding up a folder, and how often its running total is drawn. */
#define INFO_SIZE_BUDGET	10U
#define INFO_SIZE_DRAW		100U

/*
 * The width of the labels' column for the card being drawn: the usual one,
 * or wider when a label's translation needs it.  Set by fm_info_draw before
 * anything is drawn or measured; the card is drawn by one thread.
 */
static int info_label_column = INFO_LABEL_WIDTH;

/*
 * One row of the card being drawn: its label (empty for a row that
 * continues the one before) and its value.
 */
struct info_row {
	const char *label;
	char value[FM_PATH_MAX];
};

static int info_gather_several(struct fm_app *app);
static int info_several_rows(struct fm_app *app, struct info_row *rows);
static int info_rows(struct fm_app *app, struct info_row *rows);
static void info_add(struct info_row *rows, int *count, const char *label, const char *value);
static void info_count_folder(struct fm_app *app, const char *path);
static void info_total_size(const struct fm_info *info, uint64_t bytes, uint64_t files, char *text, size_t size);
static void info_size_notes(const struct fm_info *info, struct info_row *rows, int *count);
static void info_date(time_t when, char *text, size_t size);
static void info_bytes(uint64_t bytes, char *text, size_t size);
static void info_person(struct fm_app *app, char *owner, size_t owner_size, char *group, size_t group_size);
static void info_header(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *card);
static int info_checksum_row(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *card, int y);
static int info_openers(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *card, int y, int draw);
static int info_unread(const struct ow_way *opener, const struct fm_mime *mime);
static int info_pill(struct fm_app *app, struct kl_canvas *canvas, int x, int y, const char *label, int index, int primary, int draw);
static int info_column(struct fm_app *app, const struct info_row *rows, int count);

/*
 * Opens the information card on the item shown by the preview (the
 * cursor's, or the first selected), or on the folder shown when nothing is
 * selected; more than one selected are told of together.  Closes the card
 * when it is open.
 */
void
fm_info_open(
	struct fm_app *app)
{
	struct fm_tab *tab;
	const char *path;
	int away;
	int item;
	int several;

	/* Open: it closes. */
	if (app->info_open != 0) {
		fm_info_close(app);
		return;
	}

	/* More than one item selected: the card tells of them together. */
	several = info_gather_several(app);
	if (several != 0) {
		app->info_open = 1;
		app->quicklook = 0;
		app->dirty = 1;
		return;
	}

	/* The item shown, or else the folder. */
	tab = fm_ui_tab(app);
	item = fm_preview_item(app);
	path = fm_current_folder(app);
	if (item >= 0)
		path = tab->listing.entries[item].path;

	/* A place that is neither says so. */
	if (path == NULL) {
		fm_ui_message(app, "Select an item to get its information.");
		return;
	}

	/* What the card shows, over the window (Quick Look gives way). */
	away = fm_cloud_path_away(app, path);
	(void)fm_info_gather_path(&app->info, path, away == 0);

	/* A folder's files are added up from the main loop (fm_info_tick). */
	if (app->info.error == 0 && app->info.folder != 0)
		info_count_folder(app, path);

	/* The card shows on the next frame. */
	app->info_open = 1;
	app->quicklook = 0;
	app->dirty = 1;
}

/*
 * Closes the information card, stopping a checksum in progress.
 */
void
fm_info_close(
	struct fm_app *app)
{
	/* Already closed. */
	if (app->info_open == 0)
		return;

	/* The card and what it showed go. */
	fm_info_release(&app->info);
	app->info_open = 0;
	app->dirty = 1;
	fm_log("INFO close");
}

/*
 * Draws the information card over the window when it is open.
 */
void
fm_info_draw(
	struct fm_app *app,
	struct kl_canvas *canvas)
{
	static struct info_row rows[INFO_ROWS];
	struct kl_rect whole;
	struct kl_rect card;
	int count;
	int index;
	int height;
	int baseline;
	int y;

	/* Closed, nothing is drawn. */
	if (app->info_open == 0)
		return;

	/* The window dimmed; a click on it closes the card. */
	whole.x = 0;
	whole.y = 0;
	whole.width = app->width;
	whole.height = app->height;
	kl_canvas_fill(canvas, &whole, KL_RGBA(0x1b2233, 90));
	fm_ui_hit(app, &whole, FM_HIT_OVERLAY, FM_OVERLAY_INFO_GROUND);

	/* The rows, and the card's height: the header, the rows, the checksum and the openers. */
	count = info_rows(app, rows);
	info_label_column = info_column(app, rows, count);
	card.width = INFO_WIDTH;
	if (card.width > app->width - 40)
		card.width = app->width - 40;
	card.x = (app->width - card.width) / 2;
	height = INFO_HEADER + count * INFO_ROW + 16;
	if (app->info.error == 0 && app->info.folder == 0 && app->info.several == 0) {
		height += 2 * INFO_ROW + 8;
		height += info_openers(app, canvas, &card, 0, 0) + 8;
	}

	/*
	 * The card's top where a card of the usual height would be centred,
	 * so that its rows stay in place whatever its length, moved up when
	 * it would pass the window's bottom.
	 */
	height += INFO_PADDING;
	card.height = height;
	card.y = (app->height - INFO_USUAL_HEIGHT) / 2;
	if (card.y + card.height > app->height - 10)
		card.y = app->height - 10 - card.height;
	if (card.y < 10)
		card.y = 10;

	/* The card; a click on it stays there. */
	kl_canvas_shadow(canvas, (float)card.x, (float)card.y + 10.0f, (float)card.width, (float)card.height, 18.0f, 30.0f, KL_RGBA(0x0f1a33, 90));
	kl_canvas_round(canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, 18.0f, FM_COLOR_PANEL);
	fm_ui_hit(app, &card, FM_HIT_OVERLAY, FM_OVERLAY_CARD);
	info_header(app, canvas, &card);

	/* Each row: its label in the quiet column, its value beside it. */
	y = card.y + INFO_HEADER;
	for (index = 0; index < count; index++) {
		baseline = kl_text_center(INFO_TEXT_ROW, y, INFO_ROW);
		(void)kl_text_draw(app->text, canvas, card.x + INFO_PADDING, baseline, rows[index].label, strlen(rows[index].label), INFO_TEXT_ROW, 0, FM_COLOR_TEXT_SECONDARY);
		(void)kl_text_draw_fit(app->text, canvas, card.x + INFO_PADDING + info_label_column, baseline, rows[index].value, INFO_TEXT_ROW, 0, card.width - 2 * INFO_PADDING - info_label_column, FM_COLOR_TEXT);
		y += INFO_ROW;
	}

	/* A file's checksum and the ways it opens. */
	if (app->info.error != 0 || app->info.folder != 0 || app->info.several != 0)
		return;
	y = info_checksum_row(app, canvas, &card, y + 8);
	(void)info_openers(app, canvas, &card, y + 8, 1);
}

/*
 * Moves the checksum and the adding up of folders on while the card is open.
 */
void
fm_info_tick(
	struct fm_app *app)
{
	uint64_t now;
	int moved;

	/* Only an open card computes. */
	if (app->info_open == 0)
		return;

	/* A round of the checksum; its progress shows in a new frame. */
	moved = fm_info_checksum_step(&app->info, INFO_CHECKSUM_BUDGET);
	if (moved != 0)
		app->dirty = 1;

	/* A round of the adding up; a running total is drawn a few times a second. */
	moved = fm_info_size_step(&app->info, INFO_SIZE_BUDGET);
	if (moved == 0)
		return;
	now = fm_ops_clock();
	if (app->info.size_state == FM_SIZE_RUNNING && now - app->info.size_shown_at < INFO_SIZE_DRAW)
		return;
	app->info.size_shown_at = now;
	app->dirty = 1;
}

/*
 * Carries out a button of the card: close, compute the checksum, or open
 * the file with one of its ways.
 */
void
fm_info_button(
	struct fm_app *app,
	int index)
{
	char path[FM_PATH_MAX];
	struct ow_way opener;
	int error;

	/* The close button. */
	if (index == FM_BUTTON_INFO_CLOSE) {
		fm_info_close(app);
		return;
	}

	/* The checksum's button starts it. */
	if (index == FM_BUTTON_INFO_CHECKSUM) {
		error = fm_info_checksum_start(&app->info);
		if (error != 0)
			fm_ui_message(app, "The checksum can't be computed.");
		app->dirty = 1;
		return;
	}

	/* An opener's pill: the card closes and the file opens with it. */
	if (index < FM_BUTTON_OPENER || index >= FM_BUTTON_OPENER + app->info.opener_count)
		return;
	opener = app->info.openers[index - FM_BUTTON_OPENER];
	snprintf(path, sizeof(path), "%s", app->info.path);
	fm_info_close(app);
	fm_open_with(app, &opener, path);
}

/*
 * Opens an item of the listing with one of its ways, by its index, or with
 * its default way (-1): Quick Look shows it in the window, any other way
 * starts its program.  An item opened with its default way, when that is
 * only the pager for a file that is not text, says instead that no
 * application opens it.
 */
void
fm_open_entry(
	struct fm_app *app,
	int index,
	int opener)
{
	struct ow_way openers[FM_OPENERS];
	const struct fm_mime *mime;
	struct fm_entry *entry;
	struct fm_tab *tab;
	char message[FM_NAME_MAX + 80];
	int away;
	int count;
	int unread;
	int quicklook;

	/* The item, and the type its contents tell (extension only if away). */
	tab = fm_ui_tab(app);
	if (index < 0 || (size_t)index >= tab->listing.count)
		return;
	entry = &tab->listing.entries[index];
	away = fm_cloud_away(app, entry);
	if (away != 0)
		mime = entry->mime;
	else
		mime = fm_mime_sniff(entry->path, entry->mime);

	/* The ways it opens, and the one asked for. */
	count = fm_apps_for(entry->path, mime, entry->mode, openers, FM_OPENERS);
	if (opener >= count || count == 0)
		return;

	/* The default way, unless nothing here reads the file: Open With still offers the terminal. */
	if (opener < 0) {
		opener = 0;
		unread = info_unread(&openers[0], mime);
		if (unread != 0) {
			fm_log("OPEN path=%s app=none", entry->path);
			(void)kl_tr_format(message, sizeof(message), kl_tr("There is no app to open \"{1}\"."), entry->name, (const char *)NULL);
			fm_ui_message(app, message);
			return;
		}
	}

	/* Quick Look shows the item, which becomes the selection. */
	quicklook = fm_apps_is_quicklook(&openers[opener]);
	if (quicklook != 0) {
		fm_select_only(tab, index);
		app->quicklook = 0;
		fm_look_toggle(app);
		fm_log("OPEN path=%s app=%s", entry->path, openers[opener].name);
		fm_recent_add(entry->path);
		return;
	}

	/* Any other way starts its program. */
	fm_open_with(app, &openers[opener], entry->path);
}

/*
 * Tells whether an item's default way is only the pager in a terminal for
 * a file that is not text: no application here reads its kind, and the
 * pager shows bytes nobody can read.  A pager the user chose for the type
 * is the user's way.
 */
static int
info_unread(
	const struct ow_way *opener,
	const struct fm_mime *mime)
{
	int chosen;
	int match;

	/* Text and code are what the pager is for. */
	if (mime->category == FM_CATEGORY_TEXT || mime->category == FM_CATEGORY_CODE)
		return 0;

	/* Another way than the pager. */
	match = strcmp(opener->command, INFO_PAGER);
	if (match != 0)
		return 0;

	/* The user's own choice stands. */
	chosen = fm_apps_has_default(mime->type);
	if (chosen != 0)
		return 0;

	/* Nothing here reads the file. */
	return 1;
}

/*
 * Opens a path with a way that starts a program, keeps it among the recent
 * files, and says so in the status pill.
 */
void
fm_open_with(
	struct fm_app *app,
	const struct ow_way *opener,
	const char *path)
{
	const char *name;
	char message[512];
	int quicklook;
	int extract;
	int error;

	/* Quick Look is the window's own, not a program's. */
	quicklook = fm_apps_is_quicklook(opener);
	if (quicklook != 0) {
		fm_look_toggle(app);
		return;
	}

	/* Extracting is the file manager's own, too. */
	extract = fm_apps_is_extract(opener);
	if (extract != 0) {
		fm_extract_add(app, path);
		return;
	}

	/* The program, on its way. */
	error = fm_apps_launch(opener, path);
	fm_log("OPEN path=%s app=%s error=%d", path, opener->name, error);

	/* The name of the file, for the message. */
	name = strrchr(path, '/');
	if (name == NULL)
		name = path;
	else
		name++;

	/* A program that could not start says so. */
	if (error != 0) {
		(void)kl_tr_format(message, sizeof(message), kl_tr("Couldn't open \"{1}\"."), name, (const char *)NULL);
		fm_ui_message(app, message);
		return;
	}

	/* The file is kept among the recent ones, and the pill says what opens it. */
	fm_recent_add(path);
	(void)kl_tr_format(message, sizeof(message), kl_tr("Opening \"{1}\" with {2}"), name, kl_tr(opener->name), (const char *)NULL);
	fm_ui_message(app, message);
}

/*
 * Gathers what the card says of the selected items together, from the
 * listing.  Reports whether there is more than one; nothing changes when
 * there is not.
 */
static int
info_gather_several(
	struct fm_app *app)
{
	const struct fm_entry *entry;
	const struct fm_entry *first;
	struct fm_listing *listing;
	struct fm_info *info;
	size_t index;
	int count;

	/* How many are selected, and the first of them. */
	listing = &fm_ui_tab(app)->listing;
	first = NULL;
	count = 0;
	for (index = 0; index < listing->count; index++) {
		if (listing->entries[index].selected == 0)
			continue;

		/* The first of them is kept. */
		if (first == NULL)
			first = &listing->entries[index];
		count++;
	}

	/* One item, or none, has the usual card. */
	if (count < 2)
		return 0;

	/* The first one gives the card its icon. */
	info = &app->info;
	fm_info_release(info);
	(void)fm_path_copy(info->path, sizeof(info->path), first->path);
	info->several = count;
	info->mode = first->mode;
	info->folder = first->folder;
	info->mime = first->mime;

	/* The folders and the files' bytes are summed; one other kind among them leaves no kind to name. */
	for (index = 0; index < listing->count; index++) {
		entry = &listing->entries[index];
		if (entry->selected == 0)
			continue;
		if (entry->folder != 0) {
			info->folders++;
			info_count_folder(app, entry->path);
		} else {
			info->size += entry->size;
		}

		/* A kind of its own. */
		if (entry->mime != info->mime)
			info->mime = NULL;
	}

	/* The log line the tests wait for. */
	fm_log("INFO several=%d folders=%d size=%llu", info->several, info->folders, (unsigned long long)info->size);

	/* Reports that the card has several items to tell of. */
	return 1;
}

/*
 * Writes the rows of a card that tells of more than one item: the folder
 * shown, their kind when they share one, how many are files and folders,
 * and their size together, what the folders hold included.  Reports how
 * many rows there are.
 */
static int
info_several_rows(
	struct fm_app *app,
	struct info_row *rows)
{
	const struct fm_info *info;
	const char *folder;
	char value[FM_PATH_MAX];
	int count;

	/* Where they are; a search's results have no one folder. */
	info = &app->info;
	count = 0;
	folder = fm_current_folder(app);
	if (folder != NULL)
		info_add(rows, &count, "Where", folder);

	/* Their kind, when it is one. */
	if (info->mime != NULL)
		info_add(rows, &count, "Kind", kl_tr(info->mime->kind));

	/* How many of each. */
	snprintf(value, sizeof(value), "%d", info->several - info->folders);
	info_add(rows, &count, "Files", value);
	snprintf(value, sizeof(value), "%d", info->folders);
	info_add(rows, &count, "Folders", value);

	/* The files' bytes, with what the folders hold added to them. */
	if (info->folders == 0) {
		info_bytes(info->size, value, sizeof(value));
	} else {
		info_total_size(info, info->size + info->size_total, (uint64_t)(info->several - info->folders) + info->size_files, value, sizeof(value));
	}
	info_add(rows, &count, "Size", value);
	info_size_notes(info, rows, &count);

	/* Reports how many rows there are. */
	return count;
}

/* Fills the card's rows from what was gathered; returns how many there are. */
static int
info_rows(
	struct fm_app *app,
	struct info_row *rows)
{
	const struct fm_info *info;
	char value[FM_PATH_MAX];
	char owner[128];
	char group[128];
	const char *slash;
	int count;
	int index;
	int is_link;

	/* More than one item has rows of its own. */
	info = &app->info;
	if (info->several != 0)
		return info_several_rows(app, rows);

	/* A path that could not be read says why, and nothing more. */
	count = 0;
	if (info->error != 0) {
		snprintf(value, sizeof(value), "%s", kl_tr(strerror(info->error)));
		info_add(rows, &count, "Can't read", value);
		return count;
	}

	/* Where it is: the folder that holds it. */
	slash = strrchr(info->path, '/');
	snprintf(value, sizeof(value), "/");
	if (slash != NULL && slash != info->path)
		snprintf(value, sizeof(value), "%.*s", (int)(slash - info->path), info->path);
	info_add(rows, &count, "Where", value);

	/* Its kind and its MIME type. */
	info_add(rows, &count, "Kind", kl_tr(info->mime->kind));
	info_add(rows, &count, "MIME type", info->mime->type);

	/*
	 * Its size: a file's bytes; a folder's items, and what they hold when
	 * that is added up (not through a link to a folder).
	 */
	if (info->folder == 0) {
		info_bytes(info->size, value, sizeof(value));
		info_add(rows, &count, "Size", value);
	} else if (info->size_state == FM_SIZE_NONE && info->size_cloud == 0) {
		fm_dir_items_text(info->child_count, value, sizeof(value));
		info_add(rows, &count, "Size", value);
	} else {
		fm_dir_items_text(info->child_count, value, sizeof(value));
		info_add(rows, &count, "Contains", value);
		if (info->size_cloud != 0) {
			info_add(rows, &count, "Size", "\xe2\x80\x94");
		} else {
			info_total_size(info, info->size_total, info->size_files, value, sizeof(value));
			info_add(rows, &count, "Size", value);
			info_size_notes(info, rows, &count);
		}
	}

	/* Its times; the file system keeps no time of creation. */
	info_add(rows, &count, "Created", "\xe2\x80\x94");
	info_date(info->modified, value, sizeof(value));
	info_add(rows, &count, "Modified", value);
	info_date(info->changed, value, sizeof(value));
	info_add(rows, &count, "Changed", value);
	info_date(info->accessed, value, sizeof(value));
	info_add(rows, &count, "Accessed", value);

	/* Who owns it and what each may do with it. */
	info_person(app, owner, sizeof(owner), group, sizeof(group));
	info_add(rows, &count, "Owner", owner);
	info_add(rows, &count, "Group", group);
	fm_mode_text(info->mode, value, sizeof(value));
	info_add(rows, &count, "Permissions", value);
	snprintf(value, sizeof(value), "%ld", info->links);
	info_add(rows, &count, "Links", value);

	/* A link's target. */
	is_link = S_ISLNK(info->mode);
	if (is_link != 0)
		info_add(rows, &count, "Link to", info->target);

	/* Its extended attributes' names, one a row. */
	if (info->attribute_count == 0)
		info_add(rows, &count, "Attributes", kl_tr("None"));
	for (index = 0; index < info->attribute_count; index++) {
		snprintf(value, sizeof(value), "%s", info->attributes[index].name);
		info_add(rows, &count, "", value);
		if (index == 0)
			rows[count - 1].label = "Attributes";
	}

	/* More than the card lists. */
	if (info->attributes_more != 0)
		info_add(rows, &count, "", "\xe2\x80\xa6");

	/* Reports how many rows there are. */
	return count;
}

/* Adds a row to the card's table, when there is room. */
static void
info_add(
	struct info_row *rows,
	int *count,
	const char *label,
	const char *value)
{
	/* The table is full. */
	if (*count >= INFO_ROWS)
		return;

	/* The row. */
	rows[*count].label = kl_tr(label);
	snprintf(rows[*count].value, sizeof(rows[*count].value), "%s", value);
	(*count)++;
}

/*
 * Has a folder's files added up, unless it is in cloud storage: reading it
 * all would fetch it, taking time and the network.
 */
static void
info_count_folder(
	struct fm_app *app,
	const char *path)
{
	int away;
	int cloud;

	/* A folder not on this computer, or inside a cloud folder, is left out. */
	away = fm_cloud_path_away(app, path);
	cloud = fm_mounts_is_cloud(path);
	if (away != 0 || cloud != 0) {
		app->info.size_cloud = 1;
		return;
	}

	/* A link to a folder is refused there and counts for nothing. */
	(void)fm_info_size_add(&app->info, path);
}

/*
 * Writes the size of what was added up: the running total while it is
 * counted, then the bytes and the number of files.
 */
static void
info_total_size(
	const struct fm_info *info,
	uint64_t bytes,
	uint64_t files,
	char *text,
	size_t size)
{
	char total[128];
	char number[24];

	/* The walk could not be kept. */
	if (info->size_state == FM_SIZE_FAILED) {
		snprintf(text, size, "%s", kl_tr("Can't calculate the size"));
		return;
	}

	/* Still counting: the total so far. */
	if (info->size_state == FM_SIZE_RUNNING) {
		fm_dir_size_text(bytes, total, sizeof(total));
		(void)kl_tr_format(text, size, kl_tr("Calculating... {1}"), total, (const char *)NULL);
		return;
	}

	/* The bytes and the number of files. */
	info_bytes(bytes, total, sizeof(total));
	snprintf(number, sizeof(number), "%llu", (unsigned long long)files);
	(void)kl_tr_format(text, size, kl_trn("{2}, {1} file", "{2}, {1} files", (unsigned long)files), number, total, (const char *)NULL);
}

/*
 * Says under the finished size what was left out of it, on lines of their
 * own so that the card shows them whole.
 */
static void
info_size_notes(
	const struct fm_info *info,
	struct info_row *rows,
	int *count)
{
	/* Nothing is said while the total still grows. */
	if (info->size_state == FM_SIZE_RUNNING || info->size_state == FM_SIZE_FAILED)
		return;

	/* Each thing left out. */
	if (info->size_unread != 0)
		info_add(rows, count, "", kl_tr("Some folders could not be read"));
	if (info->size_cloud != 0)
		info_add(rows, count, "", kl_tr("Cloud folders not included"));
}

/* Writes a time in full, in local time: "2026-09-27 16:20:05". */
static void
info_date(
	time_t when,
	char *text,
	size_t size)
{
	struct tm *moment;

	/* The local time. */
	moment = localtime(&when);
	if (moment == NULL) {
		snprintf(text, size, "\xe2\x80\x94");
		return;
	}

	/* Written out. */
	snprintf(text, size, "%04d-%02d-%02d %02d:%02d:%02d", moment->tm_year + 1900, moment->tm_mon + 1, moment->tm_mday, moment->tm_hour, moment->tm_min, moment->tm_sec);
}

/* Writes a size shortly and in bytes with thousands separated: "122.9 KB (122,895 bytes)". */
static void
info_bytes(
	uint64_t bytes,
	char *text,
	size_t size)
{
	char digits[32];
	char grouped[48];
	char shortly[32];
	size_t length;
	size_t done;
	size_t index;

	/* A size under a thousand bytes is said in bytes once. */
	if (bytes < 1000U) {
		fm_dir_size_text(bytes, text, size);
		return;
	}

	/* The digits, and a comma before each group of three from the right. */
	snprintf(digits, sizeof(digits), "%llu", (unsigned long long)bytes);
	length = strlen(digits);
	done = 0;
	for (index = 0; index < length; index++) {
		if (index != 0U && (length - index) % 3U == 0U) {
			grouped[done] = ',';
			done++;
		}

		/* The digit itself. */
		grouped[done] = digits[index];
		done++;
	}

	/* The grouped digits end there. */
	grouped[done] = '\0';

	/* The short size, and the bytes after it. */
	fm_dir_size_text(bytes, shortly, sizeof(shortly));
	(void)kl_tr_format(text, size, kl_tr("{1} ({2} bytes)"), shortly, grouped, (const char *)NULL);
}

/* Writes the owner and the group by name, each with its number: "awe (1000)". */
static void
info_person(
	struct fm_app *app,
	char *owner,
	size_t owner_size,
	char *group,
	size_t group_size)
{
	struct passwd *account;
	struct group *team;

	/* The owner's name when the accounts know it. */
	snprintf(owner, owner_size, "%lu", (unsigned long)app->info.uid);
	account = getpwuid(app->info.uid);
	if (account != NULL && account->pw_name != NULL)
		snprintf(owner, owner_size, "%s (%lu)", account->pw_name, (unsigned long)app->info.uid);

	/* The group's likewise. */
	snprintf(group, group_size, "%lu", (unsigned long)app->info.gid);
	team = getgrgid(app->info.gid);
	if (team != NULL && team->gr_name != NULL)
		snprintf(group, group_size, "%s (%lu)", team->gr_name, (unsigned long)app->info.gid);
}

/* Draws the card's header: the item's icon, name and kind, and the close button. */
static void
info_header(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *card)
{
	struct fm_entry entry;
	struct kl_rect close;
	char items[64];
	const char *name;

	/* The item's icon, as the listing draws it. */
	name = strrchr(app->info.path, '/');
	if (name == NULL || name[1] == '\0')
		name = app->info.path;
	else
		name++;
	memset(&entry, 0, sizeof(entry));
	entry.name = (char *)name;
	entry.path = app->info.path;
	entry.mime = app->info.mime;
	if (entry.mime == NULL)
		entry.mime = fm_mime_guess(name, app->info.mode);
	entry.modified = app->info.modified;
	entry.folder = app->info.folder;
	entry.known = 1;
	fm_grid_entry_icon(app, canvas, &entry, (float)(card->x + INFO_PADDING), (float)card->y + 16.0f, 44.0f);

	/* More than one item is named by how many there are. */
	if (app->info.several != 0) {
		fm_dir_items_text(app->info.several, items, sizeof(items));
		name = items;
	}

	/* Its name and kind beside it. */
	(void)kl_text_draw_fit(app->text, canvas, card->x + INFO_PADDING + 56, card->y + 36, name, INFO_TEXT_NAME, 1, card->width - 2 * INFO_PADDING - 100, FM_COLOR_TEXT);
	(void)kl_text_draw_fit(app->text, canvas, card->x + INFO_PADDING + 56, card->y + 56, kl_tr("Information"), 12U, 0, card->width - 2 * INFO_PADDING - 100, FM_COLOR_TEXT_SECONDARY);

	/* The close button at the right, lit under the pointer. */
	close.x = card->x + card->width - 44;
	close.y = card->y + 16;
	close.width = 28;
	close.height = 28;
	fm_icon_button(app, canvas, FM_WIDGET_ICON, FM_BUTTON_INFO_CLOSE, &close, KL_ICON_CLOSE, 16, KL_BUTTON_ROUND);
	fm_ui_hit(app, &close, FM_HIT_BUTTON, FM_BUTTON_INFO_CLOSE);

	/* A rule under the header. */
	kl_canvas_round(canvas, (float)(card->x + INFO_PADDING), (float)(card->y + INFO_HEADER - 8), (float)(card->width - 2 * INFO_PADDING), 1.0f, 0.0f, FM_COLOR_SEPARATOR);
}

/* Draws the checksum's two rows: a Compute button, its progress, or the digest in two halves; returns the next row's top. */
static int
info_checksum_row(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *card,
	int y)
{
	const struct fm_info *info;
	char text[512];
	int baseline;
	int x;
	int percent;

	/* The label. */
	info = &app->info;
	x = card->x + INFO_PADDING + info_label_column;
	baseline = kl_text_center(INFO_TEXT_ROW, y, INFO_ROW);
	(void)kl_text_draw(app->text, canvas, card->x + INFO_PADDING, baseline, "SHA-256", 7, INFO_TEXT_ROW, 0, FM_COLOR_TEXT_SECONDARY);

	/* Not asked for yet: the button that asks. */
	if (info->checksum_state == FM_CHECKSUM_NONE) {
		(void)info_pill(app, canvas, x, y - 2, kl_tr("Compute"), FM_BUTTON_INFO_CHECKSUM, 0, 1);
		return y + 2 * INFO_ROW;
	}

	/* Being computed: how far. */
	if (info->checksum_state == FM_CHECKSUM_RUNNING) {
		percent = 100;
		if (info->size != 0U)
			percent = (int)(info->checksum_done * 100U / info->size);
		snprintf(text, sizeof(text), "%s %d%%", kl_tr("Computing..."), percent);
		(void)kl_text_draw(app->text, canvas, x, baseline, text, strlen(text), INFO_TEXT_ROW, 0, FM_COLOR_TEXT_SECONDARY);
		return y + 2 * INFO_ROW;
	}

	/* Failed: why. */
	if (info->checksum_state == FM_CHECKSUM_FAILED) {
		(void)kl_tr_format(text, sizeof(text), kl_tr("Can't compute: {1}"), kl_tr(strerror(info->checksum_error)), (const char *)NULL);
		(void)kl_text_draw_fit(app->text, canvas, x, baseline, text, INFO_TEXT_ROW, 0, card->width - 2 * INFO_PADDING - info_label_column, FM_COLOR_TEXT_SECONDARY);
		return y + 2 * INFO_ROW;
	}

	/* Done: the digest's two halves, one a line. */
	(void)kl_text_draw(app->text, canvas, x, baseline, info->checksum, 32, INFO_TEXT_ROW, 0, FM_COLOR_TEXT);
	(void)kl_text_draw(app->text, canvas, x, baseline + INFO_ROW, info->checksum + 32, strlen(info->checksum + 32), INFO_TEXT_ROW, 0, FM_COLOR_TEXT);

	/* Reports where the next row starts. */
	return y + 2 * INFO_ROW;
}

/*
 * Draws the pills of the ways the file opens, the default first and lit,
 * wrapping onto more lines as needed (or only measures them when draw is
 * zero); returns their height.
 */
static int
info_openers(
	struct fm_app *app,
	struct kl_canvas *canvas,
	const struct kl_rect *card,
	int y,
	int draw)
{
	const char *label;
	int baseline;
	int right;
	int left;
	int width;
	int x;
	int top;
	int index;

	/* The label. */
	left = card->x + INFO_PADDING + info_label_column;
	right = card->x + card->width - INFO_PADDING;
	if (draw != 0) {
		baseline = kl_text_center(INFO_TEXT_ROW, y, INFO_ROW);
		label = kl_tr("Open With");
		(void)kl_text_draw(app->text, canvas, card->x + INFO_PADDING, baseline, label, strlen(label), INFO_TEXT_ROW, 0, FM_COLOR_TEXT_SECONDARY);
	}

	/* Each way's pill, a new line when one does not fit. */
	x = left;
	top = y;
	for (index = 0; index < app->info.opener_count; index++) {
		width = info_pill(app, canvas, x, top - 2, kl_tr(app->info.openers[index].name), FM_BUTTON_OPENER + index, index == 0, 0);
		if (x != left && x + width > right) {
			x = left;
			top += INFO_ROW + 8;
		}

		/* The pill where it fits. */
		(void)info_pill(app, canvas, x, top - 2, kl_tr(app->info.openers[index].name), FM_BUTTON_OPENER + index, index == 0, draw);
		x += width + 8;
	}

	/* Reports how tall the pills are. */
	return top + INFO_ROW + 4 - y;
}

/* Draws a pill button (the primary one in the accent) at a point, or only measures it; returns its width. */
static int
info_pill(
	struct fm_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	const char *label,
	int index,
	int primary,
	int draw)
{
	struct kl_rect rect;
	unsigned flags;
	int width;

	/* libkeiland's button fitting its label; measured only when not drawn. */
	width = fm_button_width(app, label);
	if (draw == 0)
		return width;

	/* The primary one in the accent. */
	rect.x = x;
	rect.y = y;
	rect.width = width;
	rect.height = INFO_ROW + 4;
	flags = 0U;
	if (primary != 0)
		flags = KL_BUTTON_PRIMARY;
	fm_button(app, canvas, &rect, label, index, flags);

	/* Reports its width. */
	return width;
}

/* Gives the labels' column its width: the usual one, or the widest label's and a gap when that is more. */
static int
info_column(
	struct fm_app *app,
	const struct info_row *rows,
	int count)
{
	const char *label;
	int column;
	int width;
	int index;

	/* The labels of the rows, then the checksum's and the ways' own. */
	column = INFO_LABEL_WIDTH;
	for (index = 0; index < count + 2; index++) {
		label = "SHA-256";
		if (index < count)
			label = rows[index].label;
		else if (index == count + 1)
			label = kl_tr("Open With");
		width = kl_text_width(app->text, label, strlen(label), INFO_TEXT_ROW, 0) + 12;
		if (width > column)
			column = width;
	}

	/* Succeeded: the column. */
	return column;
}
