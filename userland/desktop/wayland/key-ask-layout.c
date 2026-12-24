/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog's placement (key-ask-layout.h).
 *
 * The card holds what the person checks (the mark, the heading, the site,
 * where the page is, the program that asks, the warning, the account and the
 * model) and what the person does (what to do, then the PIN's field, its
 * status and keypad, or a picture of the key and a note, or the accounts),
 * with the buttons.  A wide output puts them side by side, the buttons under
 * the names; a tall one, or a narrow one, puts the names above what to do and
 * the buttons under it.  Which way it is, the shape, comes from the output
 * alone, so that what the state shows does not move the card, the names or
 * the buttons.
 *
 * What does not fit is made smaller or left out, in a fixed order.  Of the
 * names, the model, the heading, the account and the embedding page go, in
 * that order (in two columns only when the left column alone is too tall, and
 * before the embedding page goes, the page and then the site give up their
 * extra lines: they lose only their left, it would be lost whole).
 * In a PIN's card what to do takes a smaller size, then the status one line,
 * and at last the keypad goes (a keyboard types the PIN).  A picture too
 * small takes the note with it, then goes.  The site, the program, the
 * warning, what to do, the field, one line of status and the buttons are never
 * left out; a card still too tall starts at the output's top.  It uses no
 * compositor state, so the host tests run it alone.
 */

#include "userland/desktop/wayland/key-ask-layout.h"
#include "userland/desktop/wayland/lock-keypad.h"

#include <string.h>

/* The field, the arrow beside it and the gap between them. */
#define LAYOUT_FIELD		44
#define LAYOUT_ARROW		44
#define LAYOUT_ARROW_GAP	8

/* The widest the field and the keypad are. */
#define LAYOUT_COLUMN		332

/* The buttons, the accounts' rows, and their gaps. */
#define LAYOUT_BUTTON_WIDTH	150
#define LAYOUT_BUTTON_HEIGHT	40
#define LAYOUT_BUTTON_GAP	14
#define LAYOUT_ACCOUNT_HEIGHT	40
#define LAYOUT_ACCOUNT_GAP	6

/* The room above the picture, the note and the accounts, and between the names and what to do in one column. */
#define LAYOUT_PICTURE_GAP	10
#define LAYOUT_NOTE_GAP		8
#define LAYOUT_ACCOUNTS_GAP	8
#define LAYOUT_NAMES_GAP	14

/* The screen's height below which what to do is never at 36, and the picture's room below which the note goes. */
#define LAYOUT_BIG_HEIGHT	480
#define LAYOUT_PICTURE_NOTE	72

/* What a card of one column leaves above and below itself together, but for a PIN's. */
#define LAYOUT_TALL_ROOM	24

/* The place of what to do: the most in one column, and its bounds in two. */
#define LAYOUT_STAGE		332
#define LAYOUT_STAGE_WIDE_LEAST	308
#define LAYOUT_STAGE_WIDE_ROOM	64
#define LAYOUT_STAGE_LOW	278
#define LAYOUT_STAGE_LOW_ROOM	20

/* The narrowest output that takes two columns, and the least a WIDE card takes. */
#define LAYOUT_TWO_WIDTH	480
#define LAYOUT_WIDE_WIDTH	636
#define LAYOUT_WIDE_HEIGHT	348

/* The names that may be left out, as bits of their rows. */
#define LAYOUT_OMIT(row)	(1U << (row))

/* How many ways of leaving names out there are, and how many tries a PIN's and a picture's card have. */
#define LAYOUT_OMISSIONS	5U
#define LAYOUT_PIN_STEPS	8U
#define LAYOUT_PICTURE_STEPS	6U

/* One shape's measures. */
struct layout_metrics {
	int32_t pad_x;
	int32_t pad_y;
	int32_t gap;
	int32_t side_room;
	int32_t widest;
	int32_t entry;
	int32_t left;
	int32_t field_gap;
	int32_t status_gap;
	int32_t keypad_gap;
	int32_t big_row;
	int32_t body_row;
	int32_t sign_row;
};

/* In the order of enum kwl_key_shape: the margins, the column gap, the card's widest, the columns and the rows. */
static const struct layout_metrics layout_shapes[3] = {
	{ 24, 20, 0, 32, 480, 480, 0, 8, 4, 4, 44, 30, 26 },
	{ 24, 20, 24, 32, 816, 440, 220, 8, 4, 4, 44, 30, 26 },
	{ 16, 10, 16, 16, 640, 332, 176, 4, 2, 2, 44, 28, 26 }
};

/* The names left out, from none to all. */
static const unsigned layout_omissions[LAYOUT_OMISSIONS] = {
	0U,
	LAYOUT_OMIT(KWL_KEY_ROW_MODEL),
	LAYOUT_OMIT(KWL_KEY_ROW_MODEL) | LAYOUT_OMIT(KWL_KEY_ROW_HEADING),
	LAYOUT_OMIT(KWL_KEY_ROW_MODEL) | LAYOUT_OMIT(KWL_KEY_ROW_HEADING) | LAYOUT_OMIT(KWL_KEY_ROW_USER),
	LAYOUT_OMIT(KWL_KEY_ROW_MODEL) | LAYOUT_OMIT(KWL_KEY_ROW_HEADING) | LAYOUT_OMIT(KWL_KEY_ROW_USER) |
		LAYOUT_OMIT(KWL_KEY_ROW_TOP)
};

/* One step of a PIN's card: whether the keypad stays, the size of what to do and the lines of the status. */
struct layout_pin_step {
	unsigned keypad;
	unsigned size;
	unsigned status_lines;
};

/* The steps of a PIN's card, the fullest first. */
static const struct layout_pin_step layout_pin_steps[LAYOUT_PIN_STEPS] = {
	{ 1U, 24U, 2U },
	{ 1U, 24U, 1U },
	{ 1U, 20U, 1U },
	{ 1U, 15U, 1U },
	{ 0U, 24U, 2U },
	{ 0U, 24U, 1U },
	{ 0U, 20U, 1U },
	{ 0U, 15U, 1U }
};

/* One step of a picture's card in one column: the names left out (of layout_omissions) and whether the note stays. */
struct layout_picture_step {
	unsigned omission;
	unsigned note;
};

/* The steps of a picture's card, the fullest first. */
static const struct layout_picture_step layout_picture_steps[LAYOUT_PICTURE_STEPS] = {
	{ 0U, 1U },
	{ 1U, 1U },
	{ 2U, 1U },
	{ 2U, 0U },
	{ 3U, 0U },
	{ 4U, 0U }
};

/* One try: what is kept (the first five) and what that takes. */
struct layout_try {
	unsigned omit;
	unsigned note;
	unsigned keypad;
	unsigned size;
	unsigned status_lines;

	/* The names' height, the row of what to do, and the least the place of what to do takes. */
	int32_t names;
	int32_t body;
	int32_t need;

	/* The lines under the picture, the place of what to do, the card's height and the picture's room. */
	unsigned note_lines;
	int32_t stage;
	int32_t total;
	int32_t picture;
};

static int32_t layout_card_width(const struct layout_metrics *metrics, int32_t width);
static void layout_fit_names(struct kwl_key_ask_wants *wants, enum kwl_key_shape shape);
static int32_t layout_column(const struct kwl_key_ask_wants *wants, enum kwl_key_shape shape, unsigned omit);
static int32_t layout_names(const struct kwl_key_ask_wants *wants, unsigned omit);
static int32_t layout_name_height(const struct kwl_key_ask_wants *wants, unsigned row);
static int32_t layout_accounts_height(const struct kwl_key_ask_wants *wants);
static int layout_measure(const struct kwl_key_ask_wants *wants, enum kwl_key_shape shape, struct layout_try *try);
static int layout_pin_step(const struct kwl_key_ask_wants *wants, enum kwl_key_shape shape, unsigned omit, unsigned step,
    struct layout_try *try);
static void layout_picture_step(const struct kwl_key_ask_wants *wants, enum kwl_key_shape shape, unsigned omit, unsigned note,
    struct layout_try *try);
static void layout_choose_two(const struct kwl_key_ask_wants *wants, enum kwl_key_shape shape, struct layout_try *try);
static void layout_choose_one(const struct kwl_key_ask_wants *wants, enum kwl_key_shape shape, struct layout_try *try);
static void layout_grow(enum kwl_key_shape shape, struct layout_try *try);
static void layout_place_stage(const struct kwl_key_ask_wants *wants, const struct layout_try *try, struct kwl_key_ask_layout *layout);
static void layout_field(struct kwl_key_ask_layout *layout, int32_t top);
static void layout_accounts(struct kwl_key_ask_layout *layout, unsigned accounts, int32_t top);
static void layout_buttons(struct kwl_key_ask_layout *layout, unsigned buttons, int32_t top);

/*
 * Gives the side, the shape and the columns' widths of a card on an output.
 * A side shown before is kept until the other one is a tenth longer.
 */
void
kwl_key_ask_shape(
	int32_t width,
	int32_t height,
	enum kwl_key_side before,
	struct kwl_key_ask_space *space)
{
	const struct layout_metrics *metrics;
	int32_t inner;
	int32_t entry;
	int tall;

	/* Taller than wide, unless a side shown before is kept. */
	tall = height > width;
	if (before == KWL_KEY_SIDE_WIDE)
		tall = 10 * height > 11 * width;
	if (before == KWL_KEY_SIDE_TALL)
		tall = !(10 * width > 11 * height);

	/* The side it takes. */
	space->side = KWL_KEY_SIDE_WIDE;
	if (tall)
		space->side = KWL_KEY_SIDE_TALL;

	/* Two columns where both are wide enough to read, the roomier one where the output allows it. */
	space->shape = KWL_KEY_SHAPE_LOW;
	if (width >= LAYOUT_WIDE_WIDTH && height >= LAYOUT_WIDE_HEIGHT)
		space->shape = KWL_KEY_SHAPE_WIDE;
	if (tall || width < LAYOUT_TWO_WIDTH)
		space->shape = KWL_KEY_SHAPE_TALL;

	/* The card's inside, never less than nothing. */
	metrics = &layout_shapes[space->shape];
	inner = layout_card_width(metrics, width) - 2 * metrics->pad_x;
	if (inner < 0)
		inner = 0;

	/* One column is the whole inside. */
	space->text = inner;
	space->entry = inner;
	if (space->shape == KWL_KEY_SHAPE_TALL)
		return;

	/* The right column takes up to its widest, leaving the left its least; the left has the rest. */
	entry = inner - metrics->gap - metrics->left;
	if (entry > metrics->entry)
		entry = metrics->entry;
	space->entry = entry;
	space->text = inner - metrics->gap - entry;
}

/* Lays out what the card is to hold on the output. */
void
kwl_key_ask_layout(
	const struct kwl_key_ask_wants *wants,
	struct kwl_key_ask_layout *layout)
{
	const struct layout_metrics *metrics;
	struct kwl_key_ask_wants kept;
	struct layout_try try;
	int32_t height;
	int32_t y;
	unsigned row;

	/* The shape the output gives. */
	memset(layout, 0, sizeof(*layout));
	kwl_key_ask_shape(wants->width, wants->height, wants->before, &layout->space);
	metrics = &layout_shapes[layout->space.shape];

	/* The lines the names' column can hold. */
	kept = *wants;
	if (layout->space.shape != KWL_KEY_SHAPE_TALL)
		layout_fit_names(&kept, layout->space.shape);
	wants = &kept;
	layout->site_lines = kept.lines[KWL_KEY_ROW_SITE];
	layout->origin_lines = kept.lines[KWL_KEY_ROW_ORIGIN];

	/* What is kept of it, and how tall it is then. */
	if (layout->space.shape == KWL_KEY_SHAPE_TALL)
		layout_choose_one(wants, layout->space.shape, &try);
	else
		layout_choose_two(wants, layout->space.shape, &try);

	/* The card in the middle, or from the top when it still does not fit. */
	layout->columns = 1U;
	if (layout->space.shape != KWL_KEY_SHAPE_TALL)
		layout->columns = 2U;
	layout->card[2] = layout_card_width(metrics, wants->width);
	layout->card[3] = try.total;
	layout->card[0] = (wants->width - layout->card[2]) / 2;
	layout->card[1] = (wants->height - try.total) / 2;
	if (layout->card[1] < 0)
		layout->card[1] = 0;

	/* The two columns, which are the same one in a card of one. */
	layout->text[0] = layout->card[0] + metrics->pad_x;
	layout->text[1] = layout->space.text;
	layout->entry[0] = layout->text[0];
	layout->entry[1] = layout->space.entry;
	if (layout->columns == 2U)
		layout->entry[0] = layout->text[0] + layout->text[1] + metrics->gap;

	/* The names, one under another from the top. */
	for (row = 0U; row < KWL_KEY_ROW_COUNT; row++)
		layout->top[row] = -1;
	y = layout->card[1] + metrics->pad_y;
	for (row = KWL_KEY_ROW_MARK; row < KWL_KEY_ROW_BODY; row++) {
		height = layout_name_height(wants, row);
		if (height == 0 || (try.omit & LAYOUT_OMIT(row)) != 0U)
			continue;

		/* Places the row below the last. */
		layout->top[row] = y;
		y += height;
	}

	/* The place of what to do: beside the names, or below them. */
	layout->stage[0] = layout->entry[0];
	layout->stage[1] = layout->card[1] + metrics->pad_y;
	if (layout->columns == 1U)
		layout->stage[1] = y + LAYOUT_NAMES_GAP;
	layout->stage[2] = layout->entry[1];
	layout->stage[3] = try.stage;
	layout_place_stage(wants, &try, layout);

	/* The buttons at the card's foot, in the names' column. */
	if (wants->buttons != 0U) {
		layout->top[KWL_KEY_ROW_BUTTONS] = layout->card[1] + layout->card[3] - metrics->pad_y - LAYOUT_BUTTON_HEIGHT;
		layout_buttons(layout, wants->buttons, layout->top[KWL_KEY_ROW_BUTTONS]);
	}
}

/* Gives the card's width on an output of this width. */
static int32_t
layout_card_width(
	const struct layout_metrics *metrics,
	int32_t width)
{
	int32_t card;

	/* The card is narrower than the screen. */
	card = width - metrics->side_room;
	if (card > metrics->widest)
		card = metrics->widest;

	/* A screen too narrow gives no card. */
	if (card < 0)
		card = 0;

	/* Succeeded: the width of the card. */
	return card;
}

/*
 * Takes back the page's and then the site's extra lines, one at a time, where
 * the names' column is too tall to keep the embedding page with every other
 * name left out.  (Where even one line each leaves no room for it, the column
 * without it needs one line each too.)
 */
static void
layout_fit_names(
	struct kwl_key_ask_wants *wants,
	enum kwl_key_shape shape)
{
	int32_t column;
	unsigned omit;

	/* All but the embedding page left out. */
	omit = layout_omissions[LAYOUT_OMISSIONS - 2U];

	/* The page's lines first. */
	column = layout_column(wants, shape, omit);
	while (column > wants->height && wants->lines[KWL_KEY_ROW_ORIGIN] > 1U) {
		wants->lines[KWL_KEY_ROW_ORIGIN]--;
		column = layout_column(wants, shape, omit);
	}

	/* Then the site's. */
	while (column > wants->height && wants->lines[KWL_KEY_ROW_SITE] > 1U) {
		wants->lines[KWL_KEY_ROW_SITE]--;
		column = layout_column(wants, shape, omit);
	}
}

/* Gives the height of the names' column of two with these names left out: its margins, the names, the gap and the buttons. */
static int32_t
layout_column(
	const struct kwl_key_ask_wants *wants,
	enum kwl_key_shape shape,
	unsigned omit)
{
	int32_t names;

	/* The names kept. */
	names = layout_names(wants, omit);

	/* Succeeded: the column's height. */
	return 2 * layout_shapes[shape].pad_y + names + LAYOUT_NAMES_GAP + LAYOUT_BUTTON_HEIGHT;
}

/* Gives the height of the names kept. */
static int32_t
layout_names(
	const struct kwl_key_ask_wants *wants,
	unsigned omit)
{
	int32_t total;
	unsigned row;

	/* Every name's row that is not left out. */
	total = 0;
	for (row = KWL_KEY_ROW_MARK; row < KWL_KEY_ROW_BODY; row++) {
		if ((omit & LAYOUT_OMIT(row)) != 0U)
			continue;

		/* A row the card does not hold takes nothing. */
		total += layout_name_height(wants, row);
	}

	/* Succeeded: their height. */
	return total;
}

/* Gives a name's row's height, 0 for a row the card does not hold. */
static int32_t
layout_name_height(
	const struct kwl_key_ask_wants *wants,
	unsigned row)
{
	int32_t lines;

	/* No line takes no height. */
	lines = (int32_t)wants->lines[row];
	if (lines == 0)
		return 0;

	/* The mark is one line of its own height; the heading and the site may take two. */
	switch (row) {
	case KWL_KEY_ROW_MARK:
		return 24;
	case KWL_KEY_ROW_HEADING:
		return 4 + 20 * lines;
	case KWL_KEY_ROW_SITE:
		return 32 + 24 * (lines - 1);
	default:
		break;
	}

	/* The rest are lines of 20. */
	return 20 * lines;
}

/* Gives the height of the accounts' rows with their gaps, 0 for none. */
static int32_t
layout_accounts_height(
	const struct kwl_key_ask_wants *wants)
{
	unsigned accounts;

	/* No more than the rows. */
	accounts = wants->accounts;
	if (accounts > KWL_KEY_ASK_ACCOUNT_ROWS)
		accounts = KWL_KEY_ASK_ACCOUNT_ROWS;

	/* None take no height. */
	if (accounts == 0U)
		return 0;

	/* Succeeded: the rows with their gaps. */
	return (int32_t)accounts * (LAYOUT_ACCOUNT_HEIGHT + LAYOUT_ACCOUNT_GAP) - LAYOUT_ACCOUNT_GAP;
}

/*
 * Measures what a try takes: the names, what to do at the try's size, the
 * least the place of what to do needs, that place, the card and the picture's
 * room.  A size of 24 becomes 36 where the text fits one line at it.  Returns
 * 0 when the try cannot be made (20 asked for a text that does not fit one
 * line at it), 1 otherwise.
 */
static int
layout_measure(
	const struct kwl_key_ask_wants *wants,
	enum kwl_key_shape shape,
	struct layout_try *try)
{
	const struct layout_metrics *metrics;
	int32_t accounts;
	int32_t column;
	int32_t full;
	int32_t lines;

	/* What to do: a long text stays at 15, another takes 36 or 24, or the try's smaller size. */
	metrics = &layout_shapes[shape];
	try->body = 0;
	if (wants->lines[KWL_KEY_ROW_BODY] == 0U) {
		try->size = 0U;
	} else if (wants->plain) {
		try->size = 15U;
		try->body = 20 * (int32_t)wants->lines[KWL_KEY_ROW_BODY];
	} else if (try->size == 24U && wants->body_big && wants->height >= LAYOUT_BIG_HEIGHT) {
		try->size = 36U;
		try->body = metrics->big_row;
	} else if (try->size == 24U) {
		lines = (int32_t)wants->body_lines;
		if (lines == 0)
			lines = 1;
		try->body = metrics->body_row * lines;
	} else if (try->size == 20U) {
		if (!wants->body_sign)
			return 0;
		try->body = metrics->sign_row;
	} else {
		try->body = 20;
	}

	/* The lines under the picture: the note's while it stays, and the one that says the time is nearly over. */
	try->note_lines = 0U;
	if (try->note)
		try->note_lines = wants->lines[KWL_KEY_ROW_NOTE];
	if (wants->note_late)
		try->note_lines++;

	/* The least the place takes: the field and what goes with it, a note below a picture, the accounts. */
	try->need = try->body;
	if (wants->lines[KWL_KEY_ROW_FIELD] != 0U) {
		try->need += metrics->field_gap + LAYOUT_FIELD + metrics->status_gap + 20 * (int32_t)try->status_lines;
		if (try->keypad)
			try->need += metrics->keypad_gap + kwl_keypad_height();
	}

	/* A picture may take nothing at all; a note without one comes after its gap. */
	if (wants->lines[KWL_KEY_ROW_PICTURE] != 0U)
		try->need += LAYOUT_PICTURE_GAP + LAYOUT_NOTE_GAP + 20 * (int32_t)try->note_lines;
	else if (try->note_lines != 0U)
		try->need += LAYOUT_NOTE_GAP + 20 * (int32_t)try->note_lines;

	/* The accounts come after their gap. */
	accounts = layout_accounts_height(wants);
	if (accounts != 0)
		try->need += LAYOUT_ACCOUNTS_GAP + accounts;

	/* The names beside what to do, or above it. */
	try->names = layout_names(wants, try->omit);
	if (shape != KWL_KEY_SHAPE_TALL) {
		/* Two columns: the place has its own height after the output. */
		full = wants->height - LAYOUT_STAGE_WIDE_ROOM;
		if (full < LAYOUT_STAGE_WIDE_LEAST)
			full = LAYOUT_STAGE_WIDE_LEAST;
		if (full > LAYOUT_STAGE)
			full = LAYOUT_STAGE;
		if (shape == KWL_KEY_SHAPE_LOW) {
			full = wants->height - LAYOUT_STAGE_LOW_ROOM;
			if (full > LAYOUT_STAGE_LOW)
				full = LAYOUT_STAGE_LOW;
		}

		/* The card is as tall as the taller column: the left takes its names, the gap and the buttons. */
		column = try->names + LAYOUT_NAMES_GAP + LAYOUT_BUTTON_HEIGHT;
		try->stage = full;
		try->total = 2 * metrics->pad_y + full;
		if (column > full)
			try->total = 2 * metrics->pad_y + column;

		/* A taller left column makes the place taller as far as the output goes. */
		if (try->total <= wants->height)
			try->stage = try->total - 2 * metrics->pad_y;
		if (try->total < 2 * metrics->pad_y + try->need)
			try->total = 2 * metrics->pad_y + try->need;
	} else {
		/* One column: the place has what is left under the names, at most its full height. */
		try->stage = wants->height - try->names - 2 * metrics->pad_y - 2 * LAYOUT_NAMES_GAP - LAYOUT_BUTTON_HEIGHT;
		if (wants->lines[KWL_KEY_ROW_FIELD] == 0U)
			try->stage -= LAYOUT_TALL_ROOM;
		if (try->stage > LAYOUT_STAGE)
			try->stage = LAYOUT_STAGE;

		/* A card that shrinks is as tall as what it holds, and the accounts are never cut. */
		if (wants->shrinks)
			try->stage = try->need;
		else if (wants->accounts != 0U && try->stage < try->need)
			try->stage = try->need;
		if (try->stage < 0)
			try->stage = 0;

		/* The names, the place and the buttons with their gaps. */
		try->total = 2 * metrics->pad_y + try->names + LAYOUT_NAMES_GAP + try->stage + LAYOUT_NAMES_GAP + LAYOUT_BUTTON_HEIGHT;
	}

	/* What the picture has: the place less what is around it. */
	try->picture = 0;
	if (wants->lines[KWL_KEY_ROW_PICTURE] != 0U)
		try->picture = try->stage - try->body - LAYOUT_PICTURE_GAP - LAYOUT_NOTE_GAP - 20 * (int32_t)try->note_lines;

	/* Succeeded: measured. */
	return 1;
}

/* Measures a step of a PIN's card with these names left out; returns what layout_measure does. */
static int
layout_pin_step(
	const struct kwl_key_ask_wants *wants,
	enum kwl_key_shape shape,
	unsigned omit,
	unsigned step,
	struct layout_try *try)
{
	int measured;

	/* What the step keeps. */
	memset(try, 0, sizeof(*try));
	try->omit = omit;
	try->keypad = layout_pin_steps[step].keypad;
	try->size = layout_pin_steps[step].size;
	try->status_lines = layout_pin_steps[step].status_lines;

	/* Succeeded: what it takes, if it can be made. */
	measured = layout_measure(wants, shape, try);
	return measured;
}

/* Measures a picture's card with these names left out and the note kept or not. */
static void
layout_picture_step(
	const struct kwl_key_ask_wants *wants,
	enum kwl_key_shape shape,
	unsigned omit,
	unsigned note,
	struct layout_try *try)
{
	/* What the step keeps; what to do is at its usual size. */
	memset(try, 0, sizeof(*try));
	try->omit = omit;
	try->note = note;
	try->size = 24U;

	/* The usual size can always be made. */
	(void)layout_measure(wants, shape, try);
}

/*
 * Chooses for two columns: the names that fit the left one, then what fits the
 * right one's place.  A card whose place is still too small grows to hold it.
 */
static void
layout_choose_two(
	const struct kwl_key_ask_wants *wants,
	enum kwl_key_shape shape,
	struct layout_try *try)
{
	int32_t column;
	unsigned omit;
	unsigned place;
	unsigned step;
	int measured;

	/* The first way of leaving names out that fits the left column, else all of them. */
	omit = layout_omissions[LAYOUT_OMISSIONS - 1U];
	for (place = 0U; place < LAYOUT_OMISSIONS; place++) {
		column = layout_column(wants, shape, layout_omissions[place]);
		if (column <= wants->height) {
			omit = layout_omissions[place];
			break;
		}
	}

	/* A PIN's card takes the first step that fits the place (a LOW one's status is one line). */
	if (wants->lines[KWL_KEY_ROW_FIELD] != 0U) {
		for (step = 0U; step < LAYOUT_PIN_STEPS; step++) {
			if (shape == KWL_KEY_SHAPE_LOW && layout_pin_steps[step].status_lines == 2U)
				continue;

			/* The step's measures. */
			measured = layout_pin_step(wants, shape, omit, step, try);
			if (measured && try->need <= try->stage)
				return;
		}

		/* Nothing fits: the smallest step, in a card grown for it. */
		layout_grow(shape, try);
		return;
	}

	/* A picture's card keeps the note while the picture stays large enough with it. */
	layout_picture_step(wants, shape, omit, 1U, try);
	if (wants->lines[KWL_KEY_ROW_PICTURE] != 0U && try->picture < LAYOUT_PICTURE_NOTE)
		layout_picture_step(wants, shape, omit, 0U, try);

	/* A place too small for what it holds grows. */
	layout_grow(shape, try);
}

/*
 * Chooses for one column, where the names and what is below share the height.
 * A PIN's card tries each way of leaving names out with the keypad first and
 * then without it; a picture's card gives up names and then the note until the
 * picture is large enough; a card of text gives up names until it fits.
 */
static void
layout_choose_one(
	const struct kwl_key_ask_wants *wants,
	enum kwl_key_shape shape,
	struct layout_try *try)
{
	unsigned keypad;
	unsigned pass;
	unsigned place;
	unsigned step;
	int measured;

	/* A PIN's card. */
	if (wants->lines[KWL_KEY_ROW_FIELD] != 0U) {
		for (pass = 0U; pass < 2U; pass++) {
			keypad = 1U - pass;
			for (place = 0U; place < LAYOUT_OMISSIONS; place++) {
				for (step = 0U; step < LAYOUT_PIN_STEPS; step++) {
					if (layout_pin_steps[step].keypad != keypad)
						continue;

					/* The step's measures with these names left out. */
					measured = layout_pin_step(wants, shape, layout_omissions[place], step, try);
					if (measured && try->need <= try->stage && try->total <= wants->height)
						return;
				}
			}
		}

		/* Nothing fits: the smallest step, in a card grown for it. */
		layout_grow(shape, try);
		return;
	}

	/* A picture's card. */
	if (wants->lines[KWL_KEY_ROW_PICTURE] != 0U) {
		for (step = 0U; step < LAYOUT_PICTURE_STEPS; step++) {
			layout_picture_step(wants, shape, layout_omissions[layout_picture_steps[step].omission],
			    layout_picture_steps[step].note, try);
			if (try->picture >= LAYOUT_PICTURE_NOTE && try->total <= wants->height)
				return;
		}

		/* The smallest; the card grows when its note does not fit. */
		layout_grow(shape, try);
		return;
	}

	/* A card of text gives up names until it fits. */
	for (place = 0U; place < LAYOUT_OMISSIONS; place++) {
		layout_picture_step(wants, shape, layout_omissions[place], 0U, try);
		if (try->need <= try->stage && try->total <= wants->height)
			return;
	}

	/* Nothing fits: all of them left out, in a card grown for what it holds. */
	layout_grow(shape, try);
}

/* Makes the place hold what it needs, and the card with it; a place large enough is left as it is. */
static void
layout_grow(
	enum kwl_key_shape shape,
	struct layout_try *try)
{
	const struct layout_metrics *metrics;
	int32_t total;

	/* Already large enough. */
	if (try->stage >= try->need)
		return;

	/* The place takes its least. */
	metrics = &layout_shapes[shape];
	try->stage = try->need;

	/* The card holds it: with the names and the buttons around it in one column. */
	total = 2 * metrics->pad_y + try->stage;
	if (shape == KWL_KEY_SHAPE_TALL)
		total += try->names + 2 * LAYOUT_NAMES_GAP + LAYOUT_BUTTON_HEIGHT;
	if (try->total < total)
		try->total = total;
}

/* Places what the place of what to do holds, from its top (a long text of two columns in its middle). */
static void
layout_place_stage(
	const struct kwl_key_ask_wants *wants,
	const struct layout_try *try,
	struct kwl_key_ask_layout *layout)
{
	const struct layout_metrics *metrics;
	int32_t column;
	int32_t y;

	/* What is kept. */
	metrics = &layout_shapes[layout->space.shape];
	layout->body_size = try->size;
	if (try->note && wants->lines[KWL_KEY_ROW_NOTE] != 0U)
		layout->note = 1U;

	/* A long text of two columns is in the middle of its place; the rest start at its top. */
	y = layout->stage[1];
	if (layout->columns == 2U && wants->plain && wants->accounts == 0U && layout->stage[3] > try->need)
		y += (layout->stage[3] - try->need) / 2;

	/* What to do. */
	if (try->body != 0) {
		layout->top[KWL_KEY_ROW_BODY] = y;
		y += try->body;
	}

	/* The PIN's field, its status under it and the keypad under that. */
	if (wants->lines[KWL_KEY_ROW_FIELD] != 0U) {
		layout->status_lines = try->status_lines;
		y += metrics->field_gap;
		layout->top[KWL_KEY_ROW_FIELD] = y;
		layout_field(layout, y);
		y += LAYOUT_FIELD + metrics->status_gap;
		layout->top[KWL_KEY_ROW_STATUS] = y;
		y += 20 * (int32_t)try->status_lines;

		/* The keypad, when it stays, in the middle of its column. */
		if (try->keypad) {
			y += metrics->keypad_gap;
			column = layout->entry[1];
			if (column > LAYOUT_COLUMN)
				column = LAYOUT_COLUMN;

			/* Its rectangle. */
			layout->top[KWL_KEY_ROW_KEYPAD] = y;
			layout->keypad[0] = layout->entry[0] + (layout->entry[1] - column) / 2;
			layout->keypad[1] = y;
			layout->keypad[2] = column;
			layout->keypad[3] = kwl_keypad_height();
		}
	}

	/* The picture, when it is large enough, and the note below its room; a note without a picture under what to do. */
	if (wants->lines[KWL_KEY_ROW_PICTURE] != 0U) {
		y += LAYOUT_PICTURE_GAP;
		if (try->picture >= KWL_KEY_ASK_PICTURE_MIN) {
			layout->top[KWL_KEY_ROW_PICTURE] = y;
			layout->picture[0] = layout->entry[0];
			layout->picture[1] = y;
			layout->picture[2] = layout->entry[1];
			layout->picture[3] = try->picture;
		}

		/* The note's place follows the picture's room. */
		if (try->picture > 0)
			y += try->picture;
		y += LAYOUT_NOTE_GAP;
		if (try->note_lines != 0U)
			layout->top[KWL_KEY_ROW_NOTE] = y;
	}

	/* The accounts. */
	if (wants->accounts != 0U) {
		y += LAYOUT_ACCOUNTS_GAP;
		layout->top[KWL_KEY_ROW_ACCOUNTS] = y;
		layout_accounts(layout, wants->accounts, y);
		y += layout_accounts_height(wants);
	}

	/* Without a picture, the line under the accounts, so that they stay where they are when it comes. */
	if (wants->lines[KWL_KEY_ROW_PICTURE] == 0U && try->note_lines != 0U) {
		y += LAYOUT_NOTE_GAP;
		layout->top[KWL_KEY_ROW_NOTE] = y;
	}
}

/* The field and the arrow beside it, at the column's width. */
static void
layout_field(
	struct kwl_key_ask_layout *layout,
	int32_t top)
{
	int32_t column;

	/* At most the field's widest, in the middle of its column. */
	column = layout->entry[1];
	if (column > LAYOUT_COLUMN)
		column = LAYOUT_COLUMN;

	/* The field, then the arrow. */
	layout->field[0] = layout->entry[0] + (layout->entry[1] - column) / 2;
	layout->field[1] = top;
	layout->field[2] = column - LAYOUT_ARROW - LAYOUT_ARROW_GAP;
	layout->field[3] = LAYOUT_FIELD;
	layout->confirm[0] = layout->field[0] + column - LAYOUT_ARROW;
	layout->confirm[1] = top;
	layout->confirm[2] = LAYOUT_ARROW;
	layout->confirm[3] = LAYOUT_ARROW;
}

/* The accounts' rows, their column wide. */
static void
layout_accounts(
	struct kwl_key_ask_layout *layout,
	unsigned accounts,
	int32_t top)
{
	unsigned row;

	/* No more accounts than the rows. */
	if (accounts > KWL_KEY_ASK_ACCOUNT_ROWS)
		accounts = KWL_KEY_ASK_ACCOUNT_ROWS;

	/* Places each account's button. */
	for (row = 0U; row < accounts; row++) {
		layout->account[row][0] = layout->entry[0];
		layout->account[row][1] = top + (int32_t)row * (LAYOUT_ACCOUNT_HEIGHT + LAYOUT_ACCOUNT_GAP);
		layout->account[row][2] = layout->entry[1];
		layout->account[row][3] = LAYOUT_ACCOUNT_HEIGHT;
	}

	/* Remembers how many there are. */
	layout->accounts = accounts;
}

/* OK and Cancel side by side, or the one button in the middle; narrower in a column too narrow for them. */
static void
layout_buttons(
	struct kwl_key_ask_layout *layout,
	unsigned buttons,
	int32_t top)
{
	int32_t inner;
	int32_t width;
	int32_t left;

	/* Their width, in the names' column. */
	inner = layout->text[1];
	width = LAYOUT_BUTTON_WIDTH;
	if (buttons >= 2U && 2 * width + LAYOUT_BUTTON_GAP > inner)
		width = (inner - LAYOUT_BUTTON_GAP) / 2;

	/* No wider than the column. */
	if (width > inner)
		width = inner;

	/* One alone is Cancel or Close, in the middle. */
	layout->buttons = 1U;
	left = layout->text[0] + (layout->text[1] - width) / 2;
	if (buttons >= 2U) {
		layout->buttons = 2U;
		left = layout->text[0] + (layout->text[1] - 2 * width - LAYOUT_BUTTON_GAP) / 2;
		layout->button[0][0] = left;
		layout->button[0][1] = top;
		layout->button[0][2] = width;
		layout->button[0][3] = LAYOUT_BUTTON_HEIGHT;
		left += width + LAYOUT_BUTTON_GAP;
	}

	/* Cancel is on the right, or in the middle when alone. */
	layout->button[1][0] = left;
	layout->button[1][1] = top;
	layout->button[1][2] = width;
	layout->button[1][3] = LAYOUT_BUTTON_HEIGHT;
}
