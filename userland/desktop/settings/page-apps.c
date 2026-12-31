/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Default Apps page: which application opens each kind of file.
 *
 * A card with a row for each kind (documents, pictures, videos, music, web
 * pages, text), each with a button for every application that opens the
 * row's sample type, the one in use in the accent.  A click chooses that
 * application for every type of the row it opens; where it is what the type
 * would open with anyway, the type goes back to the system's default.  Below
 * the card, every type can go back to the system's default.
 *
 * The choices are the ones Files' Always Open With reads and writes
 * (open-with.c); they are read when the page is entered or the window comes
 * forward, not at each frame.
 */

#include "settings.h"

#include <stdio.h>
#include <string.h>

/* The controls (hit indices): a row's button is FIRST + row * COLUMNS + column, and the reset. */
#define APPS_BUTTON_FIRST		2
#define APPS_COLUMNS			10
#define APPS_RESET			90

/* The card's margin, the name column, a row, a line of buttons, a button, the space between two, the gap after the card. */
#define APPS_PAD			20
#define APPS_NAME_WIDTH			200
#define APPS_NARROW			260
#define APPS_ROW			56
#define APPS_BUTTON_ROW			40
#define APPS_BUTTON			32
#define APPS_BUTTON_GAP			8
#define APPS_UNDER_NAME			28
#define APPS_NOTE			20
#define APPS_GAP			16
#define APPS_TEXT_ROW			14U
#define APPS_TEXT_SUB			12U

/* The most types a row holds, with the NULL that ends them. */
#define APPS_TYPES			10

/*
 * One row of the page: its title (drawn with the "file kind" context), the
 * types it covers, the first the sample whose applications the buttons are,
 * and whether it is the text row (where an application in a terminal is
 * worth offering).
 */
struct apps_kind {
	const char *title;
	const char *types[APPS_TYPES];
	int text;
};

/* The rows, in the order the page shows them. */
static const struct apps_kind apps_kinds[SE_APPS_KINDS] = {
	{ "Documents (PDF)", { "application/pdf", NULL }, 0 },
	{ "Pictures", { "image/png", "image/jpeg", "image/gif", "image/webp", "image/bmp", "image/svg+xml", NULL }, 0 },
	{ "Videos", { "video/mp4", "video/x-matroska", "video/quicktime", "video/webm", "video/x-msvideo", "video/mp2t", "video/ogg", NULL }, 0 },
	{ "Music", { "audio/mp4", "audio/mpeg", "audio/wav", "audio/flac", "audio/ogg", NULL }, 0 },
	{ "Web Pages", { "text/html", NULL }, 0 },
	{ "Text",
	  { "text/plain", "text/markdown", "text/csv", "application/json", "application/xml", "text/css", "text/x-c", "text/javascript", "text/x-python", NULL },
	  1 }
};

static void apps_load(struct se_app *app);
static void apps_load_row(struct se_app *app, int row);
static int apps_effective(const char *type, struct ow_way *way, int *chosen);
static int apps_same(const struct ow_way *first, const struct ow_way *second);
static int apps_offers_it(const char *type, const struct ow_way *way, int *first);
static void apps_choose(struct se_app *app, int row, int column);
static void apps_reset(struct se_app *app);
static int apps_row(struct se_app *app, struct kl_canvas *canvas, int x, int y, int width, int row, int draw);

/*
 * Draws the Default Apps page from a top edge; returns the edge below it.
 */
int
se_apps_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const char *label;
	int button_width;
	int height;
	int bottom;
	int row;
	int y;

	/* The choices, read when the page was entered. */
	if (app->apps.loaded == 0) {
		se_log("APPS open");
		apps_load(app);
	}

	/* The card's height: each row's. */
	height = se_card_height(0, 1) + 8;
	for (row = 0; row < SE_APPS_KINDS; row++)
		height += apps_row(app, canvas, x, 0, width, row, 0);

	/* The card and its rows. */
	y = se_card_begin(app, canvas, x, top, width, height, kl_tr("Open files with"), NULL);
	for (row = 0; row < SE_APPS_KINDS; row++)
		y += apps_row(app, canvas, x, y, width, row, 1);

	/* Every type back to the system's default, at the right below the card. */
	bottom = top + height + APPS_GAP;
	label = kl_tr("Use the System's Defaults");
	button_width = se_button_width(app, label);
	(void)se_button_draw(app, canvas, x + width - button_width, bottom, label, 0, app->apps.chosen, APPS_RESET);

	/* A change that could not be written is said. */
	if (app->apps.failed != 0)
		(void)kl_text_draw_fit(app->text, canvas, x + APPS_PAD, bottom + 21, kl_tr("The change could not be saved."), APPS_TEXT_ROW, 0,
		    width - button_width - 2 * APPS_PAD, SE_COLOR_BAD);

	/* The edge below the button. */
	return bottom + APPS_BUTTON + APPS_GAP;
}

/*
 * Carries out a click on one of the page's buttons.
 */
void
se_apps_press(
	struct se_app *app,
	int index)
{
	int row;
	int column;

	/* Every type back to the system's default. */
	if (index == APPS_RESET) {
		apps_reset(app);
		return;
	}

	/* A row's button. */
	if (index < APPS_BUTTON_FIRST)
		return;
	row = (index - APPS_BUTTON_FIRST) / APPS_COLUMNS;
	column = (index - APPS_BUTTON_FIRST) % APPS_COLUMNS;
	if (row >= SE_APPS_KINDS || column >= app->apps.rows[row].count)
		return;
	apps_choose(app, row, column);
}

/* Reads every row's applications and the choices in use. */
static void
apps_load(
	struct se_app *app)
{
	struct ow_way way;
	int row;
	int type;
	int error;

	/* Each row's buttons. */
	app->apps.chosen = 0;
	for (row = 0; row < SE_APPS_KINDS; row++)
		apps_load_row(app, row);

	/* Whether any type has a choice, which the reset button gives back. */
	for (row = 0; row < SE_APPS_KINDS; row++) {
		for (type = 0; apps_kinds[row].types[type] != NULL; type++) {
			error = ow_choice(apps_kinds[row].types[type], &way);
			if (error == 0)
				app->apps.chosen = 1;
		}
	}

	/* Read until the page is entered or the window comes forward again. */
	app->apps.loaded = 1;
}

/* Reads one row: its sample type's applications, the one in use, and whether the row's types disagree. */
static void
apps_load_row(
	struct se_app *app,
	int row)
{
	const struct apps_kind *kind;
	struct se_apps_row *state;
	struct ow_way offers[OW_WAYS];
	struct ow_way choice;
	struct ow_way effective;
	int has_choice;
	int terminal;
	int chosen;
	int found;
	int count;
	int index;
	int error;
	int type;

	/* The sample's offers and choice. */
	kind = &apps_kinds[row];
	state = &app->apps.rows[row];
	count = ow_offers(kind->types[0], offers, OW_WAYS);
	error = ow_choice(kind->types[0], &choice);
	has_choice = 0;
	if (error == 0)
		has_choice = 1;

	/* A button for each, in the lists' order; one in a terminal only in the text row or when it is the choice. */
	state->count = 0;
	state->current = -1;
	state->differs = 0;
	for (index = 0; index < count; index++) {
		found = 0;
		if (has_choice != 0)
			found = apps_same(&offers[index], &choice);
		terminal = strncmp(offers[index].command, OW_TERMINAL_WORD, strlen(OW_TERMINAL_WORD)) == 0;
		if (terminal && kind->text == 0 && found == 0)
			continue;

		/* In use: the choice, or with none the first of the lists. */
		if (found != 0 || (has_choice == 0 && index == 0))
			state->current = state->count;
		state->ways[state->count] = offers[index];
		state->count++;
	}

	/* A choice that no list has is added at the end. */
	if (has_choice != 0 && state->current < 0) {
		state->ways[state->count] = choice;
		state->current = state->count;
		state->count++;
	}

	/* Without an application in use there is nothing to disagree with. */
	if (state->current < 0)
		return;

	/* The row's other types: one that would open with another that could open with this one, or was chosen so. */
	for (type = 1; kind->types[type] != NULL; type++) {
		found = apps_effective(kind->types[type], &effective, &chosen);
		if (found == 0)
			continue;
		found = apps_same(&effective, &state->ways[state->current]);
		if (found != 0)
			continue;
		if (chosen == 0) {
			found = apps_offers_it(kind->types[type], &state->ways[state->current], NULL);
			if (found == 0)
				continue;
		}

		/* The row says so. */
		state->differs = 1;
	}
}

/* Gives what a type opens with: the choice (chosen then 1), else the first offered; 0 when nothing opens it. */
static int
apps_effective(
	const char *type,
	struct ow_way *way,
	int *chosen)
{
	struct ow_way offers[OW_WAYS];
	int count;
	int error;

	/* The choice. */
	*chosen = 0;
	error = ow_choice(type, way);
	if (error == 0) {
		*chosen = 1;
		return 1;
	}

	/* Otherwise the system's default, when there is one. */
	count = ow_offers(type, offers, OW_WAYS);
	if (count == 0)
		return 0;
	*way = offers[0];

	/* One opens it. */
	return 1;
}

/* Tells whether two ways are one: the same name and command. */
static int
apps_same(
	const struct ow_way *first,
	const struct ow_way *second)
{
	int differs;

	/* The name. */
	differs = strcmp(first->name, second->name);
	if (differs != 0)
		return 0;

	/* The command. */
	differs = strcmp(first->command, second->command);
	if (differs != 0)
		return 0;

	/* One way. */
	return 1;
}

/* Tells whether a type is offered a way, and in first whether it is the first one offered. */
static int
apps_offers_it(
	const char *type,
	const struct ow_way *way,
	int *first)
{
	struct ow_way offers[OW_WAYS];
	int count;
	int index;
	int same;

	/* Each of the type's offers. */
	if (first != NULL)
		*first = 0;
	count = ow_offers(type, offers, OW_WAYS);
	for (index = 0; index < count; index++) {
		same = apps_same(&offers[index], way);
		if (same == 0)
			continue;
		if (first != NULL && index == 0)
			*first = 1;
		return 1;
	}

	/* Not offered. */
	return 0;
}

/*
 * Chooses a row's button: every type of the row that offers the
 * application takes it, or goes back to the system's default where that is
 * what it would open with anyway.
 */
static void
apps_choose(
	struct se_app *app,
	int row,
	int column)
{
	const struct apps_kind *kind;
	const struct ow_way *chosen;
	struct ow_way way;
	int offered;
	int first;
	int failed;
	int error;
	int type;

	/* The way, kept apart from the rows the reading below replaces. */
	kind = &apps_kinds[row];
	way = app->apps.rows[row].ways[column];

	/* Each type that opens with it; a failure is said and the rest are still tried. */
	failed = 0;
	for (type = 0; kind->types[type] != NULL; type++) {
		offered = apps_offers_it(kind->types[type], &way, &first);
		if (offered == 0)
			continue;
		chosen = &way;
		if (first != 0)
			chosen = NULL;
		error = ow_choose(kind->types[type], chosen);
		if (error != 0)
			failed = error;
	}

	/* The log line the tests read, and the rows read again. */
	se_log("APPS set kind=%d app=%s error=%d", row, way.name, failed);
	app->apps.failed = failed;
	apps_load(app);
	app->dirty = 1;
}

/* Gives every type of the page back to the system's default. */
static void
apps_reset(
	struct se_app *app)
{
	int failed;
	int error;
	int row;
	int type;

	/* Each type of each row. */
	failed = 0;
	for (row = 0; row < SE_APPS_KINDS; row++) {
		for (type = 0; apps_kinds[row].types[type] != NULL; type++) {
			error = ow_choose(apps_kinds[row].types[type], NULL);
			if (error != 0)
				failed = error;
		}
	}

	/* The log line the tests read, and the rows read again. */
	se_log("APPS reset error=%d", failed);
	app->apps.failed = failed;
	apps_load(app);
	app->dirty = 1;
}

/*
 * Draws (with draw) a row: its title, its buttons, wrapping at the card's
 * margin (under the title in a narrow window), and below them what is to be
 * said of it.  Returns the row's height.
 */
static int
apps_row(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int y,
	int width,
	int row,
	int draw)
{
	const struct se_apps_row *state;
	const char *note;
	const char *label;
	int button_width;
	int left;
	int start;
	int limit;
	int lines;
	int under;
	int height;
	int index;
	int name_width;
	int title_y;
	int note_y;

	/* The buttons' room: beside the name, or under it when there is little. */
	state = &app->apps.rows[row];
	start = x + APPS_PAD + APPS_NAME_WIDTH;
	limit = x + width - APPS_PAD;
	under = 0;
	name_width = APPS_NAME_WIDTH - APPS_BUTTON_GAP;
	if (limit - start < APPS_NARROW) {
		start = x + APPS_PAD;
		under = APPS_UNDER_NAME;
		name_width = width - 2 * APPS_PAD;
	}

	/* The buttons, counted and drawn. */
	left = start;
	lines = 0;
	for (index = 0; index < state->count; index++) {
		label = kl_tr(state->ways[index].name);
		button_width = se_button_width(app, label);
		if (lines == 0 || (left + button_width > limit && left > start)) {
			left = start;
			lines++;
		}

		/* The one in use in the accent. */
		if (draw)
			(void)se_button_draw(app, canvas, left, y + under + (lines - 1) * APPS_BUTTON_ROW + (APPS_ROW - APPS_BUTTON) / 2, label,
			    index == state->current, 1, APPS_BUTTON_FIRST + row * APPS_COLUMNS + index);
		left += button_width + APPS_BUTTON_GAP;
	}

	/* What the row has to say. */
	note = NULL;
	if (state->count == 0)
		note = kl_tr("No app on this computer opens these");
	else if (state->differs != 0)
		note = kl_tr("Some kinds open with another app");

	/* The row's height: the lines of buttons, and the note below them. */
	height = APPS_ROW + under;
	if (lines > 1)
		height += (lines - 1) * APPS_BUTTON_ROW;
	note_y = y + 42;
	if (state->count == 0) {
		height = APPS_ROW;
	} else if (note != NULL) {
		note_y = y + under + lines * APPS_BUTTON_ROW + 22;
		height += APPS_NOTE;
	}

	/* Only the height was asked. */
	if (draw == 0)
		return height;

	/* The title, level with the buttons beside it, and the note. */
	title_y = y + 33;
	if (state->count == 0 || under != 0)
		title_y = y + 22;
	(void)kl_text_draw_fit(app->text, canvas, x + APPS_PAD, title_y, kl_trc("file kind", apps_kinds[row].title), APPS_TEXT_ROW, 1,
	    name_width, SE_COLOR_TEXT);
	if (note != NULL)
		(void)kl_text_draw_fit(app->text, canvas, x + APPS_PAD, note_y, note, APPS_TEXT_SUB, 0, width - 2 * APPS_PAD,
		    SE_COLOR_TEXT_SECONDARY);

	/* Succeeded: the row is drawn. */
	return height;
}
