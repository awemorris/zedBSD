/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * About's Licenses view: the list of what is installed and its license,
 * and one license with its texts, inside the About page.
 *
 * About shows itself, the list or one text (app->licenses.view); Back, in
 * the page or in the titlebar, steps back one.  The list and the text are
 * read on a thread (licenses-load.h).  A text is cut into the lines of the
 * page's width a little at a time, on the window's thread (which alone
 * measures text), so that a long one does not hold the window; the line at
 * the top stays at the top when the width changes.  Only the rows and the
 * lines on screen are drawn and can be pressed.
 */

#include "settings.h"

#include "include/kern/os-name.h"

#include "userland/desktop/paths.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <truetype/truetype.h>

/* The text sizes: the heading, a row, the text of a license and the small lines. */
#define LICENSES_TEXT_HEADING	18U
#define LICENSES_TEXT_ROW	14U
#define LICENSES_TEXT_BODY	13U
#define LICENSES_TEXT_NOTE	13U

/* A card's title room, a row of the list, a row of the other files, and a button's height. */
#define LICENSES_CARD_TITLE	46
#define LICENSES_ROW		40
#define LICENSES_OTHER_ROW	32
#define LICENSES_BUTTON		32

/* The space between parts, and between a card's edge and its text. */
#define LICENSES_GAP		14
#define LICENSES_PAD		18

/* How far beyond the pane a long card is drawn. */
#define LICENSES_CARD_MARGIN	80

/* The most bytes of one line of a text: characters of no width would otherwise make a line without end. */
#define LICENSES_LINE_BYTES	1024U

/* The most bytes of source a frame cuts into lines, and the most milliseconds it spends at it. */
#define LICENSES_WRAP_BYTES	65536U
#define LICENSES_WRAP_MS	4U

/* How often the main loop looks for a reading that has ended, in milliseconds. */
#define LICENSES_POLL_MS	10

/* The lines the arrows scroll a text by. */
#define LICENSES_KEY_LINES	3

/* The room for a path as it is shown, and for a line of words. */
#define LICENSES_PATH_TEXT	1280
#define LICENSES_MESSAGE_TEXT	1600

static const char *licenses_root_path(const struct se_app *app, unsigned root);
static size_t licenses_row_count(const struct se_app *app);
static struct se_license_row *licenses_row(struct se_app *app, size_t index, struct se_license_group **group);
static void licenses_show_row(struct se_app *app, size_t index);
static size_t licenses_first_file(const struct se_license_row *row);
static void licenses_show_file(struct se_app *app, size_t file);
static void licenses_reset_text(struct se_app *app);
static void licenses_path(const struct se_license_group *group, const struct se_license_row *row, const struct se_license_file *file, char *out, size_t size);
static int licenses_draw_list(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int licenses_draw_group(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const struct se_license_group *group, const char *title, size_t first, int *moved);
static void licenses_draw_row(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const struct se_license_row *row, size_t index, int last);
static int licenses_draw_heading(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const char *title);
static int licenses_draw_text(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int licenses_draw_meta(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const struct se_license_row *row);
static int licenses_draw_wrapped(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const char *string, kl_color color);
static int licenses_draw_tabs(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const struct se_license_row *row);
static int licenses_draw_body(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const struct se_license_group *group, const struct se_license_row *row, int *moved);
static int licenses_draw_others(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const struct se_license_row *row);
static int licenses_message(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const char *pattern, const char *first, const char *second, kl_color color);
static void licenses_format(const char *pattern, const char *first, const char *second, char *out, size_t size);
static void licenses_fit_path(struct se_app *app, const char *pattern, const char *first, const char *second, int width, char *out, size_t size);
static void licenses_elide(const char *path, size_t count, size_t keep, char *out, size_t size);
static void licenses_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, int height, const char *title);
static int licenses_visible(const struct se_app *app, int top, int height);
static int licenses_wrap(struct se_app *app, int line_top, int width);
static void licenses_wrap_step(struct se_app *app, int width);
static void licenses_wrap_line(struct se_app *app, size_t from, int width, size_t *length, size_t *next);
static int licenses_add_line(struct se_app *app, size_t start, size_t length);
static uint64_t licenses_now_ms(void);

/*
 * Opens the list of licenses from About: About's scroll is kept, and the
 * list is read on a thread.
 */
void
se_licenses_open(
	struct se_app *app)
{
	struct se_licenses *licenses;
	const char *system_root;
	const char *added_root;
	int error;

	/* Whatever was open closes, and About's place is kept. */
	se_licenses_leave(app);
	licenses = &app->licenses;
	licenses->about_scroll = app->page_scroll;
	licenses->view = SE_LICENSES_LIST;
	licenses->selected = -1;
	licenses->reveal = 0;
	app->page_scroll = 0;
	app->logged_count = -1;
	app->dirty = 1;

	/* The list is read; a reading that cannot start leaves the list saying so. */
	system_root = licenses_root_path(app, SE_LICENSE_ROOT_SYSTEM);
	added_root = licenses_root_path(app, SE_LICENSE_ROOT_ADDED);
	error = se_license_list_start(system_root, added_root, &licenses->list_job);
	if (error != 0) {
		licenses->list_ready = 1;
		licenses->list.groups[SE_LICENSE_ROOT_SYSTEM].present = 1;
		licenses->list.groups[SE_LICENSE_ROOT_SYSTEM].unreadable = 1;
		licenses->list.groups[SE_LICENSE_ROOT_SYSTEM].path = strdup(system_root);
	}

	/* Said for the tests. */
	se_log("LICENSES view=list");
}

/*
 * Draws the list or the text in place of About's cards; returns the edge
 * below what was drawn.
 */
int
se_licenses_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	int bottom;

	/* The text of one license. */
	if (app->licenses.view == SE_LICENSES_TEXT) {
		bottom = licenses_draw_text(app, canvas, x, top, width);
		return bottom;
	}

	/* The list. */
	bottom = licenses_draw_list(app, canvas, x, top, width);

	/* Succeeded: the edge below the list. */
	return bottom;
}

/*
 * Carries out a press of one of the view's controls.
 */
void
se_licenses_press(
	struct se_app *app,
	int index)
{
	/* The Back of the page's heading. */
	if (index == SE_LICENSES_BACK) {
		(void)se_licenses_back(app);
		return;
	}

	/* A file of the shown license, a tab or one of the other files. */
	if (index >= SE_LICENSES_FILE_BASE) {
		if (app->licenses.view == SE_LICENSES_TEXT)
			licenses_show_file(app, (size_t)(index - SE_LICENSES_FILE_BASE));

		/* The press was of a file. */
		return;
	}

	/* A row of the list. */
	if (index >= SE_LICENSES_ROW_BASE && app->licenses.view == SE_LICENSES_LIST) {
		app->licenses.selected = index - SE_LICENSES_ROW_BASE;
		licenses_show_row(app, (size_t)(index - SE_LICENSES_ROW_BASE));
	}
}

/*
 * Takes the keys of the view: Up, Down and Enter in the list, Up and Down
 * in the text.  Returns 1 when the key was taken; About itself takes none.
 */
int
se_licenses_key(
	struct se_app *app,
	const struct se_event *event)
{
	struct se_licenses *licenses;
	size_t count;
	int step;
	int limit;

	/* About's own keys are the interface's. */
	licenses = &app->licenses;
	if (licenses->view == SE_LICENSES_ABOUT)
		return 0;

	/* Keys held with Control, Alt or Super are commands. */
	if ((event->modifiers & (SE_MOD_CTRL | SE_MOD_ALT | SE_MOD_SUPER)) != 0U)
		return 0;

	/* In the text, the arrows scroll three lines. */
	if (licenses->view == SE_LICENSES_TEXT) {
		if (event->key != SE_KEY_UP && event->key != SE_KEY_DOWN)
			return 0;

		/* Takes the step of a few lines, upwards for Up. */
		step = LICENSES_KEY_LINES * licenses->line_height;
		if (event->key == SE_KEY_UP)
			step = -step;

		/* Finds how far the page can scroll. */
		limit = app->page_extent - app->layout.page.height;
		if (limit < 0)
			limit = 0;

		/* Scrolls the page by the step. */
		app->page_scroll += step;
		if (app->page_scroll > limit)
			app->page_scroll = limit;

		/* Keeps the scroll from going above the top. */
		if (app->page_scroll < 0)
			app->page_scroll = 0;

		/* Draws the page again. */
		app->dirty = 1;
		return 1;
	}

	/* Enter opens the chosen row. */
	count = licenses_row_count(app);
	if (event->key == SE_KEY_ENTER) {
		if (licenses->selected >= 0 && (size_t)licenses->selected < count)
			licenses_show_row(app, (size_t)licenses->selected);

		/* Succeeded: Enter was taken. */
		return 1;
	}

	/* The other keys of the list are the interface's. */
	if (event->key != SE_KEY_UP && event->key != SE_KEY_DOWN)
		return 0;

	/* The arrows choose a row, the first when none was chosen. */
	if (count == 0U)
		return 1;

	/* Chooses the first row, or moves the choice. */
	if (licenses->selected < 0) {
		licenses->selected = 0;
	} else if (event->key == SE_KEY_UP && licenses->selected > 0) {
		licenses->selected--;
	} else if (event->key == SE_KEY_DOWN && (size_t)licenses->selected + 1U < count) {
		licenses->selected++;
	}

	/* The next frame scrolls the chosen row into sight. */
	licenses->reveal = 1;
	app->dirty = 1;

	/* Succeeded: the key was the list's. */
	return 1;
}

/*
 * Steps back one view: from the text to the list, from the list to About.
 * Returns 1 when it stepped, 0 when About itself is shown.
 */
int
se_licenses_back(
	struct se_app *app)
{
	struct se_licenses *licenses;
	int about_scroll;

	/* About is where the view starts. */
	licenses = &app->licenses;
	if (licenses->view == SE_LICENSES_ABOUT)
		return 0;

	/* From the text, to the list as it was, scrolled where it was. */
	if (licenses->view == SE_LICENSES_TEXT) {
		licenses_reset_text(app);
		licenses->view = SE_LICENSES_LIST;
		app->page_scroll = licenses->list_scroll;
		app->logged_count = -1;
		app->dirty = 1;
		se_log("LICENSES view=list");
		return 1;
	}

	/* From the list, to About, scrolled where it was. */
	about_scroll = licenses->about_scroll;
	se_licenses_leave(app);
	app->page_scroll = about_scroll;
	app->dirty = 1;

	/* Succeeded: About is shown. */
	return 1;
}

/*
 * Leaves the view for About, forgetting the list and the text; a reading
 * under way is dropped without waiting for it.
 */
void
se_licenses_leave(
	struct se_app *app)
{
	struct se_licenses *licenses;

	/* Nothing is open. */
	licenses = &app->licenses;
	if (licenses->view == SE_LICENSES_ABOUT)
		return;

	/* The readings and what they gave go. */
	se_license_job_drop(licenses->list_job);
	licenses->list_job = NULL;
	licenses_reset_text(app);
	se_license_list_free(&licenses->list);
	licenses->list_ready = 0;

	/* About is shown again. */
	licenses->view = SE_LICENSES_ABOUT;
	licenses->selected = -1;
	licenses->reveal = 0;
	app->logged_count = -1;
	app->dirty = 1;
	se_log("LICENSES view=about");
}

/*
 * Takes the readings that have ended.
 */
void
se_licenses_poll(
	struct se_app *app)
{
	struct se_licenses *licenses;
	struct se_license_group *group;
	const char *system_root;
	int done;
	int error;

	/* The list. */
	licenses = &app->licenses;
	if (licenses->list_job != NULL) {
		done = se_license_job_done(licenses->list_job);
		if (done) {
			error = se_license_list_take(licenses->list_job, &licenses->list);
			licenses->list_job = NULL;
			licenses->list_ready = 1;

			/* A reading that failed leaves the system's root said unreadable. */
			if (error != 0) {
				system_root = licenses_root_path(app, SE_LICENSE_ROOT_SYSTEM);
				group = &licenses->list.groups[SE_LICENSE_ROOT_SYSTEM];
				group->present = 1;
				group->unreadable = 1;
				group->path = strdup(system_root);
			}

			/* The rows are drawn. */
			app->dirty = 1;
			se_log("LICENSES list system=%lu added=%lu error=%d", (unsigned long)licenses->list.groups[SE_LICENSE_ROOT_SYSTEM].row_count, (unsigned long)licenses->list.groups[SE_LICENSE_ROOT_ADDED].row_count, error);
		}
	}

	/* The text. */
	if (licenses->text_job != NULL) {
		done = se_license_job_done(licenses->text_job);
		if (done) {
			se_license_text_take(licenses->text_job, &licenses->text);
			licenses->text_job = NULL;
			licenses->text_ready = 1;
			app->dirty = 1;
			se_log("LICENSES read length=%lu truncated=%d error=%d", (unsigned long)licenses->text.length, licenses->text.truncated, licenses->text.error);
		}
	}
}

/*
 * Reports how long the main loop may sleep: a short while a reading is
 * under way, else for ever (-1).
 */
int
se_licenses_wait(
	const struct se_app *app)
{
	/* A reading to look for. */
	if (app->licenses.list_job != NULL || app->licenses.text_job != NULL)
		return LICENSES_POLL_MS;

	/* Nothing to wait for. */
	return -1;
}

/*
 * Ends the view with the program: the readings are stopped and waited for.
 */
void
se_licenses_close(
	struct se_app *app)
{
	struct se_licenses *licenses;

	/* The readings end before their memory goes. */
	licenses = &app->licenses;
	se_license_job_end(licenses->list_job);
	licenses->list_job = NULL;
	se_license_job_end(licenses->text_job);
	licenses->text_job = NULL;
	se_licenses_leave(app);
}

/* Reports where a root of licenses is: the one set on the interface, else the installed one (NULL: none). */
static const char *
licenses_root_path(
	const struct se_app *app,
	unsigned root)
{
	/* A system root set on the interface comes with its added root (or none). */
	if (app->licenses.roots[SE_LICENSE_ROOT_SYSTEM] != NULL)
		return app->licenses.roots[root];

	/* The desktop's own. */
	if (root == SE_LICENSE_ROOT_SYSTEM)
		return KEILAND_DATADIR "/licenses";

	/* The added packages of zedBSD's ports. */
#if defined(__ZEDBSD__)
	return "/usr/local/share/licenses";
#else
	return NULL;
#endif
}

/* Reports how many rows the list has, both roots together. */
static size_t
licenses_row_count(
	const struct se_app *app)
{
	const struct se_license_list *list;

	/* The system's rows, then the added packages'. */
	list = &app->licenses.list;
	return list->groups[SE_LICENSE_ROOT_SYSTEM].row_count + list->groups[SE_LICENSE_ROOT_ADDED].row_count;
}

/* Reports the row at an index of the whole list and its group, NULL past the end. */
static struct se_license_row *
licenses_row(
	struct se_app *app,
	size_t index,
	struct se_license_group **group)
{
	struct se_license_group *found;
	unsigned root;

	/* The roots in turn. */
	for (root = 0; root < SE_LICENSE_ROOTS; root++) {
		found = &app->licenses.list.groups[root];
		if (index < found->row_count) {
			*group = found;
			return &found->rows[index];
		}

		/* Passes the rows of this root. */
		index -= found->row_count;
	}

	/* No such row. */
	*group = NULL;
	return NULL;
}

/* Shows the license of a row, from its top; the list's scroll is kept. */
static void
licenses_show_row(
	struct se_app *app,
	size_t index)
{
	struct se_license_group *group;
	struct se_license_row *row;
	size_t file;

	/* The row chosen. */
	row = licenses_row(app, index, &group);
	if (row == NULL)
		return;

	/* The list's place is kept, and the text starts at its top. */
	app->licenses.list_scroll = app->page_scroll;
	app->licenses.view = SE_LICENSES_TEXT;
	app->licenses.row = index;
	se_log("LICENSES view=text name=%s", row->name);

	/* The first text of the row. */
	file = licenses_first_file(row);
	licenses_show_file(app, file);
}

/*
 * Reports which file of a row is shown first: its first text; for a row
 * that no index describes (it has no license), the first readable file
 * that is not the index.  file_count when the row has none to show.
 */
static size_t
licenses_first_file(
	const struct se_license_row *row)
{
	const struct se_license_file *file;
	size_t count;
	size_t index;
	int compared;

	/* The first text the index names. */
	count = se_license_row_file_count(row);
	for (index = 0; index < count; index++) {
		file = se_license_row_file(row, index);
		if (!file->other)
			return index;
	}

	/* A license the index gives has no text to show. */
	if (row->license[0] != '\0')
		return count;

	/* A row without an index shows the first file that can be read and is not the index. */
	for (index = 0; index < count; index++) {
		file = se_license_row_file(row, index);
		compared = strcmp(file->name, SE_LICENSE_INDEX_NAME);
		if (file->kind == SE_LICENSE_FILE && compared != 0)
			return index;
	}

	/* Else the first file, which says that it cannot be read or is the index. */
	if (count != 0U)
		return 0;

	/* Succeeded: nothing to show. */
	return count;
}

/* Shows one file of the shown row, from its top, reading it on a thread. */
static void
licenses_show_file(
	struct se_app *app,
	size_t file)
{
	struct se_licenses *licenses;
	struct se_license_group *group;
	struct se_license_row *row;
	const struct se_license_file *shown;
	size_t count;
	int error;

	/* The row shown. */
	licenses = &app->licenses;
	row = licenses_row(app, licenses->row, &group);
	if (row == NULL)
		return;

	/* The text before goes; the view starts at its top. */
	licenses_reset_text(app);
	licenses->file = file;
	app->page_scroll = 0;
	app->logged_count = -1;
	app->dirty = 1;

	/* A row may have no file at that place. */
	count = se_license_row_file_count(row);
	if (file >= count)
		return;

	/* Only a plain file is read. */
	shown = se_license_row_file(row, file);
	if (shown->kind != SE_LICENSE_FILE)
		return;

	/* The reading; one that cannot start is said at once. */
	se_log("LICENSES file=%s", shown->shown);
	error = se_license_text_start(group->path, row->directory, shown->name, &licenses->text_job);
	if (error != 0) {
		licenses->text.error = error;
		licenses->text_ready = 1;
	}
}

/* Forgets the shown text and its lines, dropping a reading under way. */
static void
licenses_reset_text(
	struct se_app *app)
{
	struct se_licenses *licenses;

	/* The reading and what it gave. */
	licenses = &app->licenses;
	se_license_job_drop(licenses->text_job);
	licenses->text_job = NULL;
	se_license_text_free(&licenses->text);
	licenses->text_ready = 0;

	/* The lines cut from it. */
	free(licenses->lines);
	licenses->lines = NULL;
	licenses->line_count = 0;
	licenses->line_room = 0;
	licenses->wrap_next = 0;
	licenses->wrap_width = 0;
	licenses->wrap_done = 0;
	licenses->wrap_reserve = 0;
	licenses->anchored = 0;
	licenses->body_top = 0;
}

/* Writes the path of a row's directory (file NULL) or of a file of it, as it is shown. */
static void
licenses_path(
	const struct se_license_group *group,
	const struct se_license_row *row,
	const struct se_license_file *file,
	char *out,
	size_t size)
{
	char path[LICENSES_PATH_TEXT];
	char *cleaned;
	const char *directory;
	const char *separator;
	const char *name;
	const char *root;

	/* The root's path, "" when there was no memory to keep it. */
	root = group->path;
	if (root == NULL)
		root = "";

	/* The root, the directory when the row has one, and the file when one is given. */
	directory = "";
	separator = "";
	if (row != NULL && row->directory != NULL) {
		directory = row->directory;
		separator = "/";
	}

	/* Takes the file's name when one is given. */
	name = "";
	if (file != NULL)
		name = file->name;

	/* A file in the root has no directory; a directory has no file. */
	if (row != NULL && file != NULL) {
		(void)snprintf(path, sizeof(path), "%s/%s%s%s", root, directory, separator, name);
	} else if (row != NULL) {
		(void)snprintf(path, sizeof(path), "%s/%s", root, directory);
	} else {
		(void)snprintf(path, sizeof(path), "%s", root);
	}

	/* Made safe to draw. */
	cleaned = se_license_clean_line(path, LICENSES_PATH_TEXT);
	out[0] = '\0';
	if (cleaned != NULL)
		(void)snprintf(out, size, "%s", cleaned);

	/* Copies the safe path for the caller. */
	free(cleaned);
}

/* Draws the list: the heading, a card of rows for each root, and what was wrong. */
static int
licenses_draw_list(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const struct se_license_group *group;
	const char *title;
	size_t first;
	unsigned root;
	int errors;
	int moved;
	int y;

	/* The heading with its Back. */
	y = licenses_draw_heading(app, canvas, x, top, width, kl_tr("Licenses"));
	y += LICENSES_GAP;

	/* Nothing more until the list is read. */
	if (!app->licenses.list_ready)
		return y;

	/* A card for each root there is: the system's, then the added packages'. */
	first = 0;
	errors = 0;
	moved = 0;
	for (root = 0; root < SE_LICENSE_ROOTS; root++) {
		group = &app->licenses.list.groups[root];
		title = ZEDBSD_OS_NAME;
		if (root == SE_LICENSE_ROOT_ADDED)
			title = kl_tr("Added packages");

		/* Draws the card of a root that is there. */
		if (group->present)
			y = licenses_draw_group(app, canvas, x, y, width, group, title, first, &moved);

		/* Remembers a wrong item of an index. */
		if (group->errors)
			errors = 1;

		/* Counts the rows drawn before the next root. */
		first += group->row_count;
	}

	/* An index with a wrong item is said once. */
	if (errors)
		y = licenses_message(app, canvas, x, y, width, kl_tr("The license index has errors."), NULL, NULL, SE_COLOR_BAD);

	/* The chosen row has been brought into sight. */
	app->licenses.reveal = 0;

	/* A scroll that moved for the chosen row is taken off the height, so that it is not clipped. */
	return y - moved;
}

/* Draws the card of one root; *moved adds what the chosen row's reveal scrolled by. */
static int
licenses_draw_group(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const struct se_license_group *group,
	const char *title,
	size_t first,
	int *moved)
{
	const struct kl_rect *pane;
	char path[LICENSES_PATH_TEXT];
	char count[32];
	size_t index;
	int lines;
	int height;
	int row_top;
	int before;
	int shown;
	int last;

	/* A root with nothing to show has no card. */
	lines = (int)group->row_count;
	if (group->unreadable)
		lines++;

	/* A line says that part could not be read. */
	if (group->partial)
		lines++;

	/* A line counts what was beyond the limits. */
	if (group->more != 0U)
		lines++;

	/* A card with no line is not drawn. */
	if (lines == 0)
		return top;

	/* The card as tall as its lines. */
	height = se_card_height(lines, 1);
	licenses_card(app, canvas, x, top, width, height, title);

	/* The chosen row is brought into the pane when the keys chose it. */
	pane = &app->layout.page;
	row_top = top + LICENSES_CARD_TITLE;
	if (app->licenses.reveal &&
	    app->licenses.selected >= 0 &&
	    (size_t)app->licenses.selected >= first &&
	    (size_t)app->licenses.selected < first + group->row_count) {
		before = app->page_scroll;
		shown = row_top + (int)((size_t)app->licenses.selected - first) * LICENSES_ROW;
		if (shown < pane->y + 8)
			app->page_scroll -= pane->y + 8 - shown;

		/* Scrolls down to a row below the pane. */
		if (shown + LICENSES_ROW > pane->y + pane->height - 8)
			app->page_scroll += shown + LICENSES_ROW - (pane->y + pane->height - 8);

		/* Keeps the scroll from going above the top. */
		if (app->page_scroll < 0)
			app->page_scroll = 0;

		/* Takes account of the scroll the choice caused. */
		if (app->page_scroll != before) {
			*moved += app->page_scroll - before;
			app->dirty = 1;
		}
	}

	/* The rows on screen. */
	for (index = 0; index < group->row_count; index++) {
		shown = licenses_visible(app, row_top, LICENSES_ROW);
		last = 0;
		if (index + 1U == group->row_count &&
		    group->more == 0U &&
		    !group->partial)
			last = 1;
		if (shown)
			licenses_draw_row(app, canvas, x, row_top, width, &group->rows[index], first + index, last);

		/* Goes to the place of the next row. */
		row_top += LICENSES_ROW;
	}

	/* A root that cannot be read says so with its path. */
	if (group->unreadable) {
		licenses_path(group, NULL, NULL, path, sizeof(path));
		(void)licenses_message(app, canvas, x + LICENSES_PAD, row_top + 10, width - 2 * LICENSES_PAD, kl_tr("{1} cannot be read."), path, NULL, SE_COLOR_TEXT_SECONDARY);
		row_top += LICENSES_ROW;
	}

	/* Names that could not all be read are said so, with the root's path. */
	if (group->partial) {
		licenses_path(group, NULL, NULL, path, sizeof(path));
		(void)licenses_message(app, canvas, x + LICENSES_PAD, row_top + 10, width - 2 * LICENSES_PAD, kl_tr("Part of {1} could not be read."), path, NULL, SE_COLOR_BAD);
		row_top += LICENSES_ROW;
	}

	/* What was beyond the limits is counted, with the root's path. */
	if (group->more != 0U) {
		licenses_path(group, NULL, NULL, path, sizeof(path));
		(void)snprintf(count, sizeof(count), "%lu", (unsigned long)group->more);
		(void)licenses_message(app, canvas, x + LICENSES_PAD, row_top + 10, width - 2 * LICENSES_PAD, kl_tr("{1} more are in {2}."), count, path, SE_COLOR_TEXT_SECONDARY);
	}

	/* The edge below the card, and the space before the next. */
	return top + height + LICENSES_GAP;
}

/* Draws one row of the list: the name with its version, the license and a chevron. */
static void
licenses_draw_row(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const struct se_license_row *row,
	size_t index,
	int last)
{
	struct kl_rect rect;
	struct kl_rect line;
	char name[512];
	const char *separator;
	int control;
	int license_width;
	int license_x;
	int baseline;
	int lit;

	/* The row's region, chosen or under the pointer. */
	control = SE_LICENSES_ROW_BASE + (int)index;
	rect.x = x + 8;
	rect.y = top + 2;
	rect.width = width - 16;
	rect.height = LICENSES_ROW - 4;
	lit = se_ui_lit(app, SE_HIT_CONTROL, control);
	if (app->licenses.selected == (int)index) {
		kl_canvas_round(canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, 8.0f, SE_COLOR_SELECTION);
	} else if (lit) {
		kl_canvas_round(canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, 8.0f, SE_COLOR_HOVER);
	}

	/* The license at the right, before the chevron, two fifths of the row at most. */
	license_width = kl_text_width(app->text, row->license, strlen(row->license), LICENSES_TEXT_ROW, 0);
	if (license_width > width * 2 / 5)
		license_width = width * 2 / 5;

	/* Places the license at the right. */
	license_x = x + width - LICENSES_PAD - 18 - license_width;
	baseline = kl_text_center(LICENSES_TEXT_ROW, top, LICENSES_ROW);
	(void)kl_text_draw_fit(app->text, canvas, license_x, baseline, row->license, LICENSES_TEXT_ROW, 0, license_width, SE_COLOR_TEXT_SECONDARY);
	se_glyph_draw(canvas, SE_GLYPH_CHEVRON, (float)(x + width - LICENSES_PAD - 10), (float)(top + (LICENSES_ROW - 12) / 2), 12.0f, SE_COLOR_TEXT_FAINT);

	/* The name, with the version after it, in the room left. */
	separator = "";
	if (row->version[0] != '\0')
		separator = " ";

	/* Writes the name and the version as one. */
	(void)snprintf(name, sizeof(name), "%s%s%s", row->name, separator, row->version);
	(void)kl_text_draw_fit(app->text, canvas, x + LICENSES_PAD, baseline, name, LICENSES_TEXT_ROW, 0, license_x - 12 - (x + LICENSES_PAD), SE_COLOR_TEXT);

	/* The row is pressed as one. */
	se_ui_hit(app, &rect, SE_HIT_CONTROL, control);

	/* A thin line under it, unless it is the card's last. */
	if (last)
		return;

	/* Places the line under the row. */
	line.x = x + LICENSES_PAD;
	line.y = top + LICENSES_ROW - 1;
	line.width = width - 2 * LICENSES_PAD;
	line.height = 1;
	kl_canvas_fill(canvas, &line, SE_COLOR_SEPARATOR);
}

/* Draws the heading of a view: its Back and its title. */
static int
licenses_draw_heading(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const char *title)
{
	int button;
	int baseline;

	/* The Back, then the title beside it. */
	button = se_button_draw(app, canvas, x, top, kl_tr("Back"), 0, 1, SE_LICENSES_BACK);
	baseline = kl_text_center(LICENSES_TEXT_HEADING, top, LICENSES_BUTTON);
	(void)kl_text_draw_fit(app->text, canvas, x + button + LICENSES_GAP, baseline, title, LICENSES_TEXT_HEADING, 1, width - button - LICENSES_GAP, SE_COLOR_TITLE);

	/* Succeeded: the edge below the heading. */
	return top + LICENSES_BUTTON;
}

/* Draws one license: the heading, what the index says, the tabs, the text and the other files. */
static int
licenses_draw_text(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	struct se_license_group *group;
	struct se_license_row *row;
	char path[LICENSES_PATH_TEXT];
	int moved;
	int y;

	/* The row shown (it stays while the list does). */
	row = licenses_row(app, app->licenses.row, &group);
	if (row == NULL)
		return top;

	/* The heading, and what the index says of the license. */
	y = licenses_draw_heading(app, canvas, x, top, width, row->name);
	y = licenses_draw_meta(app, canvas, x, y + 8, width, row);

	/* A directory read in part says so. */
	if (row->partial) {
		licenses_path(group, row, NULL, path, sizeof(path));
		y = licenses_message(app, canvas, x, y + 4, width, kl_tr("Part of {1} could not be read."), path, NULL, SE_COLOR_BAD);
	}

	/* A directory that cannot be read has only its path to say. */
	if (row->unreadable) {
		licenses_path(group, row, NULL, path, sizeof(path));
		y = licenses_message(app, canvas, x, y + LICENSES_GAP, width, kl_tr("{1} cannot be read."), path, NULL, SE_COLOR_TEXT);
		return y;
	}

	/* The tabs of the texts, the text and the other files. */
	moved = 0;
	y = licenses_draw_tabs(app, canvas, x, y + LICENSES_GAP, width, row);
	y = licenses_draw_body(app, canvas, x, y, width, group, row, &moved);
	y = licenses_draw_others(app, canvas, x, y, width, row);

	/* A scroll that moved to keep the top line is taken off the height, so that it is not clipped. */
	return y - moved;
}

/* Draws the version, license and page of a row, its note, and whether its index was wrong. */
static int
licenses_draw_meta(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const struct se_license_row *row)
{
	const char *parts[3];
	const char *separator;
	char meta[1024];
	size_t used;
	unsigned part;
	int written;
	int baseline;
	int y;

	/* The values given, with a dot between. */
	parts[0] = row->version;
	parts[1] = row->license;
	parts[2] = row->www;
	meta[0] = '\0';
	used = 0;
	for (part = 0; part < 3U; part++) {
		if (parts[part][0] == '\0')
			continue;

		/* A dot stands between two values. */
		separator = "";
		if (used != 0U)
			separator = " \xc2\xb7 ";

		/* Appends the value. */
		written = snprintf(&meta[used], sizeof(meta) - used, "%s%s", separator, parts[part]);
		if (written < 0 || (size_t)written >= sizeof(meta) - used)
			break;

		/* Counts the bytes written. */
		used += (size_t)written;
	}

	/* The line of values. */
	y = top;
	if (meta[0] != '\0') {
		baseline = kl_text_center(LICENSES_TEXT_NOTE, y, 20);
		(void)kl_text_draw_fit(app->text, canvas, x, baseline, meta, LICENSES_TEXT_NOTE, 0, width, SE_COLOR_TEXT_SECONDARY);
		y += 24;
	}

	/* The sentence the license asks to be shown. */
	if (row->note[0] != '\0')
		y = licenses_draw_wrapped(app, canvas, x, y, width, row->note, SE_COLOR_TEXT);

	/* An index with a wrong item is said here too. */
	if (row->errors)
		y = licenses_message(app, canvas, x, y + 4, width, kl_tr("The license index has errors."), NULL, NULL, SE_COLOR_BAD);

	/* Succeeded: the edge below. */
	return y;
}

/* Draws a short string (at most a line of an index) over as many lines as it takes. */
static int
licenses_draw_wrapped(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const char *string,
	kl_color color)
{
	struct kl_text_line line;
	size_t length;
	size_t taken;
	int y;

	/* The height of a line. */
	kl_text_metrics(app->text, LICENSES_TEXT_NOTE, &line);

	/* Line by line until the string ends. */
	y = top;
	length = strlen(string);
	while (length != 0U) {
		taken = kl_text_break(app->text, string, LICENSES_TEXT_NOTE, 0, width);
		if (taken == 0U || taken > length)
			taken = length;

		/* Draws this line. */
		(void)kl_text_draw(app->text, canvas, x, y + line.ascent, string, taken, LICENSES_TEXT_NOTE, 0, color);
		string += taken;
		length -= taken;
		y += line.height + 2;

		/* The spaces at the break are not drawn again. */
		while (length != 0U && *string == ' ') {
			string++;
			length--;
		}
	}

	/* Succeeded: the edge below the last line. */
	return y;
}

/* Draws a button for each text of the row, the shown one primary, when there are several. */
static int
licenses_draw_tabs(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const struct se_license_row *row)
{
	const struct se_license_file *file;
	size_t index;
	size_t files;
	size_t count;
	int left;
	int button;
	int y;
	int shown;

	/* One text needs no tabs. */
	files = se_license_row_file_count(row);
	count = 0;
	for (index = 0; index < files; index++) {
		file = se_license_row_file(row, index);
		if (!file->other)
			count++;
	}

	/* Counts no tab for a single text. */
	if (count < 2U)
		return top;

	/* The buttons, on a new line when one does not fit. */
	left = x;
	y = top;
	for (index = 0; index < files; index++) {
		file = se_license_row_file(row, index);
		if (file->other)
			continue;

		/* Measures the button. */
		button = se_button_width(app, file->shown);
		if (left != x && left + button > x + width) {
			left = x;
			y += LICENSES_BUTTON + 8;
		}

		/* Marks the button of the shown file as primary. */
		shown = 0;
		if (app->licenses.file == index)
			shown = 1;

		/* Draws the button. */
		(void)se_button_draw(app, canvas, left, y, file->shown, shown, 1, SE_LICENSES_FILE_BASE + (int)index);
		left += button + 8;
	}

	/* Succeeded: the edge below the last line of buttons. */
	return y + LICENSES_BUTTON + LICENSES_GAP;
}

/* Draws the shown file's text, or why there is none; *moved adds what keeping the top line scrolled by. */
static int
licenses_draw_body(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const struct se_license_group *group,
	const struct se_license_row *row,
	int *moved)
{
	const struct se_license_file *file;
	const struct se_license_line *line;
	const struct kl_rect *pane;
	struct se_licenses *licenses;
	struct kl_text_line metrics;
	char path[LICENSES_PATH_TEXT];
	size_t index;
	size_t count;
	int line_top;
	int text_width;
	int height;
	int y;

	/* A row without a file shows none. */
	licenses = &app->licenses;
	count = se_license_row_file_count(row);
	if (licenses->file >= count)
		return top;

	/* The file shown. */
	file = se_license_row_file(row, licenses->file);

	/* A file that is not one that can be read says so. */
	if (file->kind != SE_LICENSE_FILE ||
	    (licenses->text_ready &&
	     licenses->text.error != 0)) {
		licenses_path(group, row, file, path, sizeof(path));
		y = licenses_message(app, canvas, x, top, width, kl_tr("{1} cannot be read."), path, NULL, SE_COLOR_TEXT);
		return y;
	}

	/* Nothing to draw until it is read. */
	if (!licenses->text_ready)
		return top;

	/* The lines cut for this width, as far as they are. */
	kl_text_metrics(app->text, LICENSES_TEXT_BODY, &metrics);
	licenses->line_height = metrics.height + 2;
	line_top = top + 12;
	text_width = width - 2 * LICENSES_PAD;
	*moved += licenses_wrap(app, line_top, text_width);

	/* The page's height counts the lines there are, or those kept for while they are cut again. */
	count = licenses->line_count;
	if (!licenses->wrap_done && licenses->wrap_reserve > count)
		count = licenses->wrap_reserve;

	/* The card is as tall as its lines. */
	height = (int)count * licenses->line_height + 24;
	licenses_card(app, canvas, x, top, width, height, NULL);

	/* The lines on screen. */
	pane = &app->layout.page;
	index = 0;
	if (line_top < pane->y)
		index = (size_t)((pane->y - line_top) / licenses->line_height);

	/* Draws each line on screen. */
	for (;
	     index < licenses->line_count;
	     index++) {
		if (line_top + (int)index * licenses->line_height >= pane->y + pane->height)
			break;

		/* Draws the line at its place. */
		line = &licenses->lines[index];
		(void)kl_text_draw(app->text, canvas, x + LICENSES_PAD, line_top + (int)index * licenses->line_height + metrics.ascent, &licenses->text.text[line->start], line->length, LICENSES_TEXT_BODY, 0, SE_COLOR_TEXT);
	}

	/* A file longer than what was read says where the rest is. */
	y = top + height;
	if (licenses->text.truncated && licenses->wrap_done) {
		licenses_path(group, row, file, path, sizeof(path));
		y = licenses_message(app, canvas, x, y + 8, width, kl_tr("The rest is in {1}."), path, NULL, SE_COLOR_TEXT_SECONDARY);
	}

	/* Succeeded: the edge below the text. */
	return y;
}

/* Draws the files beside the texts and those no item names, each to be opened. */
static int
licenses_draw_others(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const struct se_license_row *row)
{
	const struct se_license_file *file;
	struct kl_rect rect;
	char name[256];
	const char *suffix;
	size_t index;
	size_t files;
	size_t count;
	int control;
	int row_top;
	int height;
	int baseline;
	int shown;
	int lit;

	/* A row with no other file has no card. */
	files = se_license_row_file_count(row);
	count = 0;
	for (index = 0; index < files; index++) {
		file = se_license_row_file(row, index);
		if (file->other)
			count++;
	}

	/* A row with no other file draws no card. */
	if (count == 0U)
		return top;

	/* The card. */
	top += LICENSES_GAP;
	height = LICENSES_CARD_TITLE + (int)count * LICENSES_OTHER_ROW + LICENSES_PAD;
	licenses_card(app, canvas, x, top, width, height, kl_tr("Other files"));

	/* Each file on screen; one that can be read is pressed to be shown. */
	row_top = top + LICENSES_CARD_TITLE;
	for (index = 0; index < files; index++) {
		file = se_license_row_file(row, index);
		if (!file->other)
			continue;

		/* Passes over a row off the screen. */
		shown = licenses_visible(app, row_top, LICENSES_OTHER_ROW);
		if (!shown) {
			row_top += LICENSES_OTHER_ROW;
			continue;
		}

		/* A sub directory is named with a slash. */
		suffix = "";
		if (file->kind == SE_LICENSE_DIRECTORY)
			suffix = "/";

		/* Writes the name with its suffix. */
		(void)snprintf(name, sizeof(name), "%s%s", file->shown, suffix);
		baseline = kl_text_center(LICENSES_TEXT_ROW, row_top, LICENSES_OTHER_ROW);

		/* What cannot be read is only named. */
		if (file->kind != SE_LICENSE_FILE) {
			(void)licenses_message(app, canvas, x + LICENSES_PAD, row_top + 6, width - 2 * LICENSES_PAD, kl_tr("{1} cannot be read."), name, NULL, SE_COLOR_TEXT_SECONDARY);
			row_top += LICENSES_OTHER_ROW;
			continue;
		}

		/* The shown file and the one under the pointer are lit. */
		control = SE_LICENSES_FILE_BASE + (int)index;
		rect.x = x + 8;
		rect.y = row_top + 1;
		rect.width = width - 16;
		rect.height = LICENSES_OTHER_ROW - 2;
		lit = se_ui_lit(app, SE_HIT_CONTROL, control);
		if (app->licenses.file == index) {
			kl_canvas_round(canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, 8.0f, SE_COLOR_SELECTION);
		} else if (lit) {
			kl_canvas_round(canvas, (float)rect.x, (float)rect.y, (float)rect.width, (float)rect.height, 8.0f, SE_COLOR_HOVER);
		}

		/* Draws the name and makes the row pressable. */
		(void)kl_text_draw_fit(app->text, canvas, x + LICENSES_PAD, baseline, name, LICENSES_TEXT_ROW, 0, width - 2 * LICENSES_PAD, SE_COLOR_TEXT);
		se_ui_hit(app, &rect, SE_HIT_CONTROL, control);
		row_top += LICENSES_OTHER_ROW;
	}

	/* Succeeded: the edge below the card. */
	return top + height;
}

/* Draws a line of words with up to two values in their places, and reports the edge below it. */
static int
licenses_message(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	const char *pattern,
	const char *first,
	const char *second,
	kl_color color)
{
	char text[LICENSES_MESSAGE_TEXT];
	int baseline;

	/* The words with the values in their places, the path shortened when they are too long. */
	licenses_fit_path(app, pattern, first, second, width, text, sizeof(text));

	/* One line, cut to the width. */
	baseline = kl_text_center(LICENSES_TEXT_NOTE, top, 20);
	(void)kl_text_draw_fit(app->text, canvas, x, baseline, text, LICENSES_TEXT_NOTE, 0, width, color);

	/* Succeeded: the edge below it. */
	return top + 20;
}

/* Writes a line of words with up to two values in their places. */
static void
licenses_format(
	const char *pattern,
	const char *first,
	const char *second,
	char *out,
	size_t size)
{
	/* The pattern alone, or with one or two values. */
	if (first == NULL) {
		(void)snprintf(out, size, "%s", pattern);
	} else if (second == NULL) {
		(void)kl_tr_format(out, size, pattern, first, (const char *)NULL);
	} else {
		(void)kl_tr_format(out, size, pattern, first, second, (const char *)NULL);
	}
}

/*
 * Writes the words like licenses_format; when they are wider than width, the
 * path (the last value) loses characters from its middle until they fit, so
 * that the words after it stay.
 */
static void
licenses_fit_path(
	struct se_app *app,
	const char *pattern,
	const char *first,
	const char *second,
	int width,
	char *out,
	size_t size)
{
	char shortened[LICENSES_PATH_TEXT + 8];
	const char *path;
	const char *left;
	const char *right;
	size_t length;
	size_t index;
	size_t count;
	size_t low;
	size_t high;
	size_t keep;
	size_t best;
	int wide;

	/* The words whole, when they fit or have no path to shorten. */
	licenses_format(pattern, first, second, out, size);
	if (first == NULL)
		return;

	/* Measures the words. */
	wide = kl_text_width(app->text, out, strlen(out), LICENSES_TEXT_NOTE, 0);
	if (wide <= width)
		return;

	/* The path is the last value given. */
	path = first;
	if (second != NULL)
		path = second;

	/* Takes the length of the path. */
	length = strlen(path);

	/* Its characters. */
	index = 0;
	for (count = 0;
	     index < length;
	     count++)
		(void)kl_utf8_next(path, length, &index);

	/* An empty path cannot be shortened. */
	if (count == 0U)
		return;

	/* The most characters of it that fit, found by halving. */
	low = 0;
	high = count - 1U;
	best = 0;
	while (low <= high) {
		keep = low + (high - low) / 2U;
		licenses_elide(path, count, keep, shortened, sizeof(shortened));
		left = shortened;
		right = NULL;
		if (second != NULL) {
			left = first;
			right = shortened;
		}

		/* Writes the words with the shortened path. */
		licenses_format(pattern, left, right, out, size);
		wide = kl_text_width(app->text, out, strlen(out), LICENSES_TEXT_NOTE, 0);
		if (wide <= width) {
			best = keep;
			low = keep + 1U;
		} else if (keep == 0U) {
			break;
		} else {
			high = keep - 1U;
		}
	}

	/* The words with that much of it. */
	licenses_elide(path, count, best, shortened, sizeof(shortened));
	left = shortened;
	right = NULL;
	if (second != NULL) {
		left = first;
		right = shortened;
	}

	/* Writes the words with the shortened path. */
	licenses_format(pattern, left, right, out, size);
}

/* Writes a path of count characters with only keep of them, half from each end around an ellipsis. */
static void
licenses_elide(
	const char *path,
	size_t count,
	size_t keep,
	char *out,
	size_t size)
{
	size_t length;
	size_t index;
	size_t character;
	size_t head_end;
	size_t tail_start;
	size_t head;
	size_t tail;

	/* How many characters of each end stay. */
	head = keep / 2U;
	tail = keep - head;

	/* The bytes where the head ends and the tail starts. */
	length = strlen(path);
	index = 0;
	head_end = 0;
	tail_start = length;
	for (character = 0; character <= count; character++) {
		if (character == head)
			head_end = index;

		/* Remembers where the tail starts. */
		if (character == count - tail)
			tail_start = index;

		/* Passes the character. */
		if (index < length)
			(void)kl_utf8_next(path, length, &index);
	}

	/* The two ends with the ellipsis between. */
	(void)snprintf(out, size, "%.*s\xe2\x80\xa6%s", (int)head_end, path, &path[tail_start]);
}

/*
 * Draws a card of any height: only its part near the pane, without its
 * title once its top is far above.
 */
static void
licenses_card(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width,
	int height,
	const char *title)
{
	const struct kl_rect *pane;
	int upper;
	int lower;
	int shown_top;
	int shown_bottom;

	/* The part of the card near the pane. */
	pane = &app->layout.page;
	upper = pane->y - LICENSES_CARD_MARGIN;
	lower = pane->y + pane->height + LICENSES_CARD_MARGIN;
	shown_top = top;
	shown_bottom = top + height;
	if (shown_top < upper) {
		shown_top = upper;
		title = NULL;
	}

	/* Cuts the card below the pane. */
	if (shown_bottom > lower)
		shown_bottom = lower;

	/* A card wholly off the pane is not drawn. */
	if (shown_bottom <= shown_top)
		return;

	/* Draws the part of the card near the pane. */
	(void)se_card_begin(app, canvas, x, shown_top, width, shown_bottom - shown_top, title, NULL);
}

/* Tells whether a line of a height at a place shows in the page's pane. */
static int
licenses_visible(
	const struct se_app *app,
	int top,
	int height)
{
	const struct kl_rect *pane;

	/* Below the pane's top and above its bottom. */
	pane = &app->layout.page;
	if (top + height <= pane->y)
		return 0;

	/* Refuses a line below the pane. */
	if (top >= pane->y + pane->height)
		return 0;

	/* Succeeded: on screen. */
	return 1;
}

/*
 * Cuts the text into lines of a width, a part a frame.  When the width
 * changed, the line at the top of the pane is remembered by its place in
 * the text, and the page is scrolled back to it once it is cut again.
 * Returns how far the page was scrolled by that.
 */
static int
licenses_wrap(
	struct se_app *app,
	int line_top,
	int width)
{
	struct se_licenses *licenses;
	const struct kl_rect *pane;
	size_t index;
	int current;
	int target;
	int before;
	int moved;

	/* A new width starts over, keeping the line at the top of the pane. */
	licenses = &app->licenses;
	pane = &app->layout.page;
	if (licenses->wrap_width != width) {
		if (!licenses->anchored &&
		    app->page_scroll > 0 &&
		    licenses->line_count != 0U &&
		    licenses->body_top < pane->y) {
			index = (size_t)((pane->y - licenses->body_top) / licenses->line_height);
			if (index >= licenses->line_count)
				index = licenses->line_count - 1U;

			/* Takes the line at the top of the pane as the one to keep. */
			licenses->anchor = licenses->lines[index].start;
			licenses->anchor_offset = licenses->body_top + (int)index * licenses->line_height - pane->y;
			licenses->anchored = 1;
			licenses->wrap_reserve = licenses->line_count;
		}

		/* Forgets the lines of the old width. */
		licenses->line_count = 0;
		licenses->wrap_next = 0;
		licenses->wrap_done = 0;
		licenses->wrap_width = width;
	}

	/* A page put back at its top (a search ended) keeps no line to go back to. */
	if (licenses->anchored && app->page_scroll == 0) {
		licenses->anchored = 0;
		licenses->wrap_reserve = 0;
	}

	/* A part more. */
	if (!licenses->wrap_done)
		licenses_wrap_step(app, width);

	/* The top line is back once the text is cut past it. */
	moved = 0;
	if (licenses->anchored &&
	    (licenses->wrap_done || licenses->wrap_next > licenses->anchor) &&
	    licenses->line_count != 0U) {
		index = licenses->line_count - 1U;
		while (index != 0U && licenses->lines[index].start > licenses->anchor)
			index--;

		/* Finds where that line is now and where it was. */
		current = line_top + (int)index * licenses->line_height;
		target = pane->y + licenses->anchor_offset;
		before = app->page_scroll;
		app->page_scroll += current - target;
		if (app->page_scroll < 0)
			app->page_scroll = 0;

		/* Counts how far the page moved. */
		moved = app->page_scroll - before;
		licenses->anchored = 0;
		licenses->wrap_reserve = index + (size_t)(pane->height / licenses->line_height) + 2U;
		app->dirty = 1;
	}

	/* Remembers where the text stands on the page. */
	licenses->body_top = line_top - moved;

	/* Succeeded: how far the page moved. */
	return moved;
}

/* Cuts more of the text into lines, up to a frame's share. */
static void
licenses_wrap_step(
	struct se_app *app,
	int width)
{
	struct se_licenses *licenses;
	size_t begin;
	size_t length;
	size_t next;
	uint64_t deadline;
	uint64_t now;
	int error;

	/* Until the text ends, or the frame's share of bytes or time is used. */
	licenses = &app->licenses;
	begin = licenses->wrap_next;
	now = licenses_now_ms();
	deadline = now + LICENSES_WRAP_MS;
	while (licenses->wrap_next < licenses->text.length) {
		licenses_wrap_line(app, licenses->wrap_next, width, &length, &next);
		error = licenses_add_line(app, licenses->wrap_next, length);
		if (error != 0) {
			/* Without memory the lines there are stay. */
			licenses->wrap_done = 1;
			return;
		}

		/* Goes on to the next line. */
		licenses->wrap_next = next;
		if (next - begin >= LICENSES_WRAP_BYTES)
			break;

		/* Stops when the frame's time is used. */
		now = licenses_now_ms();
		if (now >= deadline)
			break;
	}

	/* The end, or another frame for the rest. */
	if (licenses->wrap_next >= licenses->text.length) {
		licenses->wrap_done = 1;
		return;
	}

	/* Asks for another frame. */
	app->dirty = 1;
}

/*
 * Finds the line that begins at from: its length and where the next one
 * begins.  A line ends at a newline, or where the next character (with its
 * Devanagari or Bengali signs) would cross the width -- after a space when
 * one is near enough.
 */
static void
licenses_wrap_line(
	struct se_app *app,
	size_t from,
	int width,
	size_t *length,
	size_t *next)
{
	const char *text;
	size_t end;
	size_t index;
	size_t after;
	size_t space;
	int advance;
	int used;

	/* Character by character, adding their widths. */
	text = app->licenses.text.text;
	end = app->licenses.text.length;
	index = from;
	space = from;
	used = 0;
	while (index < end && text[index] != '\n') {
		after = index;
		(void)kl_utf8_next(text, end, &after);
		after = truetype_indic_signs(text, end, after);

		/* A line of too many bytes ends before the character that would pass the most. */
		if (after - from > LICENSES_LINE_BYTES && index > from) {
			*length = index - from;
			*next = index;
			return;
		}

		/* Measures the character. */
		advance = kl_text_width(app->text, &text[index], after - index, LICENSES_TEXT_BODY, 0);
		if (text[index] == ' ')
			space = index;

		/* A character past the width ends the line, unless it is the line's only one. */
		if (used + advance > width && index > from) {
			if (space > from && (space - from) * 2U >= index - from) {
				*length = space - from;
				after = space;
				while (after < end && text[after] == ' ')
					after++;

				/* Passes the newline that the break reached. */
				if (after < end && text[after] == '\n')
					after++;

				/* Says where the next line begins. */
				*next = after;
				return;
			}

			/* Else the line breaks before the character. */
			*length = index - from;
			*next = index;
			return;
		}

		/* Adds the character to the line. */
		used += advance;
		index = after;
	}

	/* The line ends at its newline or with the text. */
	*length = index - from;
	*next = index;
	if (index < end)
		*next = index + 1U;
}

/* Adds a line to those cut from the text; returns 0 or ENOMEM. */
static int
licenses_add_line(
	struct se_app *app,
	size_t start,
	size_t length)
{
	struct se_licenses *licenses;
	struct se_license_line *grown;
	size_t room;

	/* Room for one more. */
	licenses = &app->licenses;
	if (licenses->line_count == licenses->line_room) {
		room = licenses->line_room * 2U + 256U;
		grown = realloc(licenses->lines, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* Takes the longer array of lines. */
		licenses->lines = grown;
		licenses->line_room = room;
	}

	/* The line. */
	licenses->lines[licenses->line_count].start = start;
	licenses->lines[licenses->line_count].length = length;
	licenses->line_count++;

	/* Succeeded: the line is kept. */
	return 0;
}

/* The monotonic clock's milliseconds. */
static uint64_t
licenses_now_ms(void)
{
	struct timespec time;

	/* The clock that only goes forward. */
	(void)clock_gettime(CLOCK_MONOTONIC, &time);

	/* Succeeded: its milliseconds. */
	return (uint64_t)time.tv_sec * 1000U + (uint64_t)time.tv_nsec / 1000000U;
}
