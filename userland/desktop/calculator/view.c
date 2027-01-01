/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window as drawn: on the upper card the expression, broken into lines
 * (view-lines.c), with the caret, and under it the answer; the lower card
 * holds the keys (view-keys.c).  The history's card (history-view.c) stands
 * beside them or in the keys' place, and the question before it is cleared
 * over everything.  The edge of the history's pane is drawn and taken after
 * the cards.  A press on the expression puts the caret at the nearest
 * edge between two items.
 */

#include "view.h"
#include "view-keys.h"
#include "view-lines.h"
#include "view-text.h"

#include "userland/desktop/panes/panes.h"

#include <keiland/keiland_text.h>
#include <keiland/keiland_theme.h>
#include <keiland/keiland_tr.h>

#include <errno.h>
#include <string.h>

/* The margins inside the upper card, and the gap between the expression and the line under it. */
#define VIEW_SIDE		16
#define VIEW_FOOT		14
#define VIEW_STACK_GAP		6

/* The height of the line under the expression, after "=" and while typing. */
#define VIEW_BOTTOM_TALL	56
#define VIEW_BOTTOM_SHORT	34

/* The most lines of the expression shown, and the height of one and its text size. */
#define VIEW_LINES_SHOWN	2
#define VIEW_LINE_TYPING	38
#define VIEW_LINE_ANSWERED	26
#define VIEW_TEXT_TYPING	30U
#define VIEW_TEXT_ANSWERED	20U

/* The text sizes of the answer so far, of why there is none, and of the angle's unit. */
#define VIEW_TEXT_LIVE		26U
#define VIEW_TEXT_ERROR		18U
#define VIEW_TEXT_UNIT		13U

/* How far the unit's baseline is above the card's foot, and the message's bottom. */
#define VIEW_UNIT_RISE		9
#define VIEW_MESSAGE_RISE	8

/* How long a message shows. */
#define VIEW_MESSAGE_US		2000000U

/* The caret's width. */
#define VIEW_CARET_WIDTH	2

/*
 * The gap between the cards and their corner: on an opaque window, and on glass.
 */
static const struct {
	int gap;
	float radius;
} view_looks[2] = {
	{10, 16.0f},
	{8, 16.0f}
};

/*
 * The sizes an answer is tried in, the largest first, and the one an answer so
 * far takes.
 */
static const unsigned view_answer_sizes[] = {44U, 34U, 26U};
static const unsigned view_live_sizes[] = {VIEW_TEXT_LIVE};

static void view_ground(const struct kl_style *style);
static void view_place(const struct calc_view *view, const struct calc_engine *engine, struct calc_view_frame *frame);
static void view_scroll_lines(struct calc_view *view, const struct calc_engine *engine, struct calc_view_frame *frame, uint64_t now_us);
static void view_input(struct calc_view *view, struct kl_ui *ui, struct calc_engine *engine, const struct calc_view_frame *frame);
static void view_press(struct calc_view *view, struct kl_ui *ui, struct calc_engine *engine, const struct calc_view_frame *frame);
static void view_draw_expression(const struct calc_view *view, const struct kl_style *style, const struct calc_engine *engine, const struct calc_view_frame *frame);
static void view_draw_answer(const struct calc_view *view, const struct kl_style *style, const struct calc_engine *engine, const struct calc_view_frame *frame);
static unsigned view_fit(const struct calc_view *view, const struct kl_style *style, const struct number *number, const unsigned *sizes, int size_count, int bold, int room, char *text, size_t size);
static void view_draw_right(const struct kl_style *style, const struct calc_view_frame *frame, const char *text, unsigned pixels, int bold, kl_color color);
static const char *view_failure_words(enum calc_status status);
static void view_draw_unit(const struct calc_view *view, const struct kl_style *style, const struct calc_engine *engine);
static void view_draw_message(struct calc_view *view, const struct kl_style *style, uint64_t now_us);
static void view_draw_history(struct calc_view *view, struct kl_ui *ui, const struct kl_style *style, uint64_t now_us);
static void view_draw_edge(struct calc_view *view, struct kl_ui *ui, const struct kl_style *style);

/*
 * Starts a view in the English signs, with nothing shown yet.
 */
int
calc_view_init(
	struct calc_view *view)
{
	int error;

	/* Nothing held, nothing focused. */
	memset(view, 0, sizeof(*view));
	view->locale = calc_locale_of("en");
	view->gap = view_looks[0].gap;
	view->shown_caret = -1;
	view->shown_count = -1;
	view->answer = -1;

	/* The expression scrolls up and down, and so does the history. */
	error = kl_scroll_init(&view->scroll, KL_SCROLL_Y);
	if (error != 0)
		return error;

	/* The history's view; the lines' scroll is let go if it fails. */
	error = calc_history_view_init(&view->history_view);
	if (error != 0) {
		kl_scroll_release(&view->scroll);
		return error;
	}

	/* Succeeded: the view is ready. */
	return 0;
}

/*
 * Lets go what the view holds.
 */
void
calc_view_release(
	struct calc_view *view)
{
	/* Each scroll holds a finger's scroller. */
	calc_history_view_release(&view->history_view);
	kl_scroll_release(&view->scroll);
}

/*
 * Gives the gap between the cards in a style's look.
 */
int
calc_view_gap(
	const struct kl_style *style)
{
	/* On glass the cards stand closer. */
	if (style->glass != 0)
		return view_looks[1].gap;

	/* Succeeded: an opaque window's. */
	return view_looks[0].gap;
}

/*
 * Lays the window out for a size in units, with the gaps of its look.
 */
void
calc_view_layout(
	struct calc_view *view,
	const struct kl_style *style,
	int width,
	int height)
{
	view->gap = calc_view_gap(style);
	view->area.x = 0;
	view->area.y = 0;
	view->area.width = width;
	view->area.height = height;
	calc_layout_make(&view->layout, width, height, view->gap, &view->wish);
}

/*
 * Draws one frame of the window, and takes a press on the expression.  What
 * was chosen in the history and on the question is left in view->choice and
 * view->answer.
 */
void
calc_view_draw(
	struct calc_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	struct calc_engine *engine,
	uint64_t now_us)
{
	struct calc_view_frame frame;
	int moving;
	int over;

	/* A new frame: nothing changed, moving or chosen yet. */
	view->changed = 0;
	view->moving = 0;
	view->choice = CALC_HISTORY_NOTHING;
	view->answer = -1;
	view->unit = engine->unit;
	over = view->wish.history_over;
	kl_ui_begin(ui, now_us);

	/* The ground and the cards; over the keys, the history's card is the lower one. */
	view_ground(style);
	kl_panel(style, &view->layout.display, 0);
	if (over == 0)
		kl_panel(style, &view->layout.keypad, 0);

	/* The expression's lines, where they are scrolled to, and a press on them. */
	view_place(view, engine, &frame);
	calc_view_measure(view, style, &engine->expression, &frame);
	calc_view_break(view, &engine->expression, &frame);
	view_scroll_lines(view, engine, &frame, now_us);
	view_input(view, ui, engine, &frame);

	/* What the upper card shows, and the keys. */
	view_draw_expression(view, style, engine, &frame);
	view_draw_answer(view, style, engine, &frame);
	view_draw_unit(view, style, engine);
	view_draw_message(view, style, now_us);
	calc_view_draw_keys(view, style);

	/* The history, and over everything the question before clearing it. */
	view_draw_history(view, ui, style, now_us);
	view_draw_edge(view, ui, style);
	if (view->confirming != 0)
		view->answer = calc_history_view_confirm(ui, style, &view->area);

	/* The frame ends; what still moves asks for another. */
	moving = kl_ui_end(ui, now_us);
	if (moving != 0)
		view->moving = 1;
}

/*
 * Shows words in English, translated when drawn, over the display for a while.
 */
void
calc_view_message(
	struct calc_view *view,
	const char *words,
	uint64_t now_us)
{
	/* The words are a constant of the program's. */
	view->message = words;
	view->message_until_us = now_us + VIEW_MESSAGE_US;
	view->moving = 1;
}

/*
 * Tells how long until the message goes, in ms; -1 when nothing changes by
 * itself.
 */
int
calc_view_wait(
	const struct calc_view *view,
	uint64_t now_us)
{
	uint64_t left;

	/* Without a message nothing changes by itself. */
	if (view->message == NULL)
		return -1;

	/* A message whose time is up is taken down at once. */
	if (now_us >= view->message_until_us)
		return 0;

	/* Rounded up, so that the wait does not end early. */
	left = (view->message_until_us - now_us + 999U) / 1000U;

	/* Succeeded: the message's time left. */
	return (int)left;
}

/*
 * Lists the glass under the cards, in units.
 */
size_t
calc_view_panels(
	const struct calc_view *view,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	const struct kl_rect *cards[3];
	size_t number;
	size_t count;

	/* A history over the keys stands on the lower card's glass. */
	cards[0] = &view->layout.display;
	cards[1] = &view->layout.keypad;
	number = 2U;
	if (view->layout.history.width > 0 && view->wish.history_over == 0)
		cards[number++] = &view->layout.history;

	/* Each card while there is room. */
	for (count = 0U; count < number && count < capacity; count++) {
		panels[count].x = cards[count]->x;
		panels[count].y = cards[count]->y;
		panels[count].width = cards[count]->width;
		panels[count].height = cards[count]->height;
		panels[count].radius = (int)view_looks[1].radius;
		panels[count].kind = KL_GLASS_CARD;
	}

	/* Succeeded: tells how many. */
	return count;
}

/* Clears the window on glass, else paints the theme's ground. */
static void
view_ground(
	const struct kl_style *style)
{
	struct kl_rect pixels;
	struct kl_rect all;

	/* On glass, nothing is drawn under the cards. */
	if (style->glass != 0) {
		kl_canvas_clear(style->canvas);
		return;
	}

	/* The whole canvas, in the units it is drawn in. */
	pixels.x = 0;
	pixels.y = 0;
	pixels.width = style->canvas->width;
	pixels.height = style->canvas->height;
	kl_canvas_logical(style->canvas, &pixels, &all);
	kl_canvas_gradient(style->canvas, &all, style->theme->ground_top, style->theme->ground_bottom);
}

/* Works out where the expression and the line under it go. */
static void
view_place(
	const struct calc_view *view,
	const struct calc_engine *engine,
	struct calc_view_frame *frame)
{
	const struct kl_rect *card;
	int bottom_height;
	int bottom_top;
	int end;
	int lines;
	int height;

	/* After "=" the expression is smaller and the line under it taller. */
	frame->pixels = VIEW_TEXT_TYPING;
	frame->line_height = VIEW_LINE_TYPING;
	bottom_height = VIEW_BOTTOM_SHORT;
	if (engine->answered != 0) {
		frame->pixels = VIEW_TEXT_ANSWERED;
		frame->line_height = VIEW_LINE_ANSWERED;
		bottom_height = VIEW_BOTTOM_TALL;
	}

	/* A failure's words need the taller line. */
	if (engine->failure != CALC_OK)
		bottom_height = VIEW_BOTTOM_TALL;

	/* The line under the expression, on the card's foot. */
	card = &view->layout.display;
	bottom_top = card->y + card->height - VIEW_FOOT - bottom_height;
	frame->answer.x = card->x;
	frame->answer.y = bottom_top;
	frame->answer.width = card->width;
	frame->answer.height = bottom_height;

	/* One line or two, as fit above it. */
	end = bottom_top - VIEW_STACK_GAP;
	lines = (end - card->y) / frame->line_height;
	if (lines < 1)
		lines = 1;

	/* No more lines than are shown. */
	if (lines > VIEW_LINES_SHOWN)
		lines = VIEW_LINES_SHOWN;

	/* The lines' height, cut to the room on the card. */
	height = lines * frame->line_height;
	if (end - height < card->y)
		height = end - card->y;

	/* A card with no room shows none. */
	if (height < 0)
		height = 0;

	/* The viewport spans the card, so that the margins take what overhangs. */
	frame->expression.x = card->x;
	frame->expression.y = end - height;
	frame->expression.width = card->width;
	frame->expression.height = height;
	frame->right = card->x + card->width - VIEW_SIDE;
	frame->room = card->width - 2 * VIEW_SIDE;
	frame->origin = frame->expression.y;
}

/* Scrolls the lines, bringing the caret's into sight when it or the expression changed. */
static void
view_scroll_lines(
	struct calc_view *view,
	const struct calc_engine *engine,
	struct calc_view_frame *frame,
	uint64_t now_us)
{
	struct kl_rect line;
	int content;
	int caret;
	int moving;

	/* The content is as tall as its lines. */
	content = view->line_count * frame->line_height;
	kl_scroll_set_size(&view->scroll, (double)frame->expression.width, (double)content,
	    (double)frame->expression.width, (double)frame->expression.height);

	/* The answer's coming or going counts as a change, as the lines' height changes. */
	caret = engine->expression.caret;
	if (engine->answered != 0)
		caret = -1;

	/* A moved caret or a changed count brings the caret's line into sight. */
	if (caret != view->shown_caret || engine->expression.count != view->shown_count) {
		view->shown_caret = caret;
		view->shown_count = engine->expression.count;
		line.x = 0;
		line.y = calc_view_caret_line(view, &engine->expression) * frame->line_height;
		line.width = frame->expression.width;
		line.height = frame->line_height;
		kl_scroll_reveal(&view->scroll, &line, now_us);
	}

	/* The scroll goes on while it has somewhere to go. */
	moving = kl_scroll_step(&view->scroll, now_us);
	if (moving != 0)
		view->moving = 1;

	/* Fewer lines than the viewport stand on its foot. */
	if (content <= frame->expression.height)
		frame->origin = frame->expression.y + frame->expression.height - content;
	else
		frame->origin = frame->expression.y - (int)view->scroll.y;
}

/* Registers the expression and the answer, and takes a press on the expression. */
static void
view_input(
	struct calc_view *view,
	struct kl_ui *ui,
	struct calc_engine *engine,
	const struct calc_view_frame *frame)
{
	unsigned state;

	/* The scroll below, the press over it. */
	kl_ui_scroll_region(ui, CALC_ID_EXPRESSION, &frame->expression, &view->scroll);
	state = kl_ui_hit_still(ui, CALC_ID_EXPRESSION, 0U, &frame->expression);

	/* The answer's place, for a long press to name it. */
	(void)kl_ui_hit_still(ui, CALC_ID_ANSWER, 0U, &frame->answer);

	/* A press released on the expression moves the caret. */
	if ((state & KL_HIT_CLICKED) != 0U)
		view_press(view, ui, engine, frame);
}

/* Puts the caret at the edge nearest a press. */
static void
view_press(
	struct calc_view *view,
	struct kl_ui *ui,
	struct calc_engine *engine,
	const struct calc_view_frame *frame)
{
	double x;
	double y;
	double distance;
	double nearest;
	int count;
	int line;
	int caret;
	int edge;
	int i;
	int moved;

	/* The line pressed, or the nearest. */
	kl_ui_pointer(ui, &x, &y);
	line = 0;
	if (y > (double)frame->origin)
		line = (int)((y - (double)frame->origin) / (double)frame->line_height);

	/* Not past the last line. */
	if (line > view->line_count - 1)
		line = view->line_count - 1;

	/* The nearest edge of that line. */
	count = engine->expression.count;
	caret = view->lines[line];
	nearest = -1.0;
	for (i = view->lines[line]; i <= view->lines[line + 1]; i++) {
		edge = calc_view_boundary_x(view, frame, count, line, i);
		distance = x - (double)edge;
		if (distance < 0.0)
			distance = -distance;

		/* The nearer edge is kept. */
		if (nearest < 0.0 || distance < nearest) {
			nearest = distance;
			caret = i;
		}
	}

	/* The view changed where the caret moved. */
	moved = calc_engine_set_caret(engine, caret);
	if (moved != 0)
		view->changed = 1;
}

/* Draws the lines in sight and the caret. */
static void
view_draw_expression(
	const struct calc_view *view,
	const struct kl_style *style,
	const struct calc_engine *engine,
	const struct calc_view_frame *frame)
{
	char text[CALC_ANSWER_ROOM];
	const char *shown;
	kl_color color;
	size_t length;
	int caret_line;
	int count;
	int line;
	int top;
	int bottom;
	int baseline;
	int x;
	int i;

	/* Grey once answered. */
	color = style->theme->text;
	if (engine->answered != 0)
		color = style->theme->text_secondary;

	/* The lines in sight, clipped to their viewport. */
	count = engine->expression.count;
	caret_line = calc_view_caret_line(view, &engine->expression);
	bottom = frame->expression.y + frame->expression.height;
	kl_canvas_clip_push(style->canvas, &frame->expression);
	for (line = 0; line < view->line_count; line++) {
		top = frame->origin + line * frame->line_height;
		if (top + frame->line_height <= frame->expression.y || top >= bottom)
			continue;

		/* Item by item, so that the press finds the same edges. */
		baseline = kl_text_center(frame->pixels, top, frame->line_height);
		x = calc_view_boundary_x(view, frame, count, line, view->lines[line]);
		for (i = view->lines[line]; i < view->lines[line + 1]; i++) {
			length = calc_format_item(&engine->expression, i, view->locale, text, sizeof(text));
			shown = text;

			/* The first item's mark was drawn at the end of the line before. */
			if (i == view->lines[line] && frame->marks[i] != 0) {
				shown += strlen(view->locale->group);
				length -= strlen(view->locale->group);
			}

			/* Draws the item and moves past it. */
			(void)calc_view_text_draw(style, x, baseline, shown, length, frame->pixels, 0, color);
			x += calc_view_item_width(frame, view->lines[line], i);
		}

		/* The next line's first mark ends this one. */
		i = view->lines[line + 1];
		if (i < count && frame->marks[i] != 0) {
			length = strlen(view->locale->group);
			(void)calc_view_text_draw(style, x, baseline, view->locale->group, length, frame->pixels, 0, color);
		}

		/* The caret, while the window has the keyboard and no answer shows. */
		if (line != caret_line ||
		    view->active == 0 ||
		    engine->answered != 0)
			continue;

		/* The caret stands at its item's edge. */
		x = calc_view_boundary_x(view, frame, count, line, engine->expression.caret);
		kl_canvas_round(style->canvas, (float)(x - VIEW_CARET_WIDTH / 2), (float)(top + frame->line_height / 10),
		    (float)VIEW_CARET_WIDTH, (float)(frame->line_height * 8 / 10), 0.0f, style->theme->accent);
	}

	/* The clip ends with the lines. */
	kl_canvas_clip_pop(style->canvas);
}

/* Draws the line under the expression: the answer, the answer so far, or why there is none. */
static void
view_draw_answer(
	const struct calc_view *view,
	const struct kl_style *style,
	const struct calc_engine *engine,
	const struct calc_view_frame *frame)
{
	char text[CALC_ANSWER_ROOM];
	const char *words;
	unsigned pixels;

	/* An answer, in the largest of its sizes it fits. */
	if (engine->answered != 0) {
		pixels = view_fit(view, style, &engine->answer, view_answer_sizes, 3, 1, frame->room, text, sizeof(text));
		view_draw_right(style, frame, text, pixels, 1, style->theme->text);
		return;
	}

	/* Else why "=" gave none. */
	if (engine->failure != CALC_OK) {
		words = view_failure_words(engine->failure);
		view_draw_right(style, frame, kl_tr(words), VIEW_TEXT_ERROR, 0, style->theme->bad);
		return;
	}

	/* An empty expression shows a zero. */
	if (engine->expression.count == 0) {
		view_draw_right(style, frame, "0", VIEW_TEXT_LIVE, 0, style->theme->text_faint);
		return;
	}

	/* Else the answer so far, where there is one. */
	if (engine->has_live != 0) {
		pixels = view_fit(view, style, &engine->live, view_live_sizes, 1, 0, frame->room, text, sizeof(text));
		view_draw_right(style, frame, text, pixels, 0, style->theme->text_secondary);
	}
}

/*
 * Writes a number in the largest size it fits in; when it fits in none, in a
 * power of ten with fewer digits.  Returns the size.
 */
static unsigned
view_fit(
	const struct calc_view *view,
	const struct kl_style *style,
	const struct number *number,
	const unsigned *sizes,
	int size_count,
	int bold,
	int room,
	char *text,
	size_t size)
{
	enum calc_form form;
	size_t length;
	int digits;
	int width;
	int i;

	/* All the digits shown first, then a power of ten with one digit less each time. */
	form = CALC_FORM_SHOWN;
	digits = CALC_SHOWN_DIGITS;
	for (;;) {
		length = calc_format_answer(number, view->locale, form, digits, text, size);
		for (i = 0; i < size_count; i++) {
			width = calc_view_text_width(style, text, length, sizes[i], bold);
			if (width <= room)
				return sizes[i];
		}

		/* With one digit left there is nothing shorter. */
		if (form == CALC_FORM_SCIENTIFIC && digits == 1)
			break;

		/* Each later round has a digit less. */
		if (form == CALC_FORM_SCIENTIFIC)
			digits--;

		/* After the first round, a power of ten. */
		form = CALC_FORM_SCIENTIFIC;
	}

	/* Succeeded: the smallest size, clipped by the window. */
	return sizes[size_count - 1];
}

/* Draws a text on the line under the expression, ending at the right margin. */
static void
view_draw_right(
	const struct kl_style *style,
	const struct calc_view_frame *frame,
	const char *text,
	unsigned pixels,
	int bold,
	kl_color color)
{
	size_t length;
	int width;
	int baseline;

	/* The text ends at the margin, so its width places it. */
	length = strlen(text);
	width = calc_view_text_width(style, text, length, pixels, bold);
	baseline = kl_text_center(pixels, frame->answer.y, frame->answer.height);
	(void)calc_view_text_draw(style, frame->right - width, baseline, text, length, pixels, bold, color);
}

/* Words for why "=" gave no answer, translated when drawn. */
static const char *
view_failure_words(
	enum calc_status status)
{
	switch (status) {
	case CALC_DIVIDE_BY_ZERO:
		return "Cannot divide by zero";
	case CALC_NOT_REAL:
		return "Not a real number";
	case CALC_TOO_LARGE:
		return "Too large";
	case CALC_UNFINISHED:
		return "Unfinished";
	default:
		break;
	}

	/* Succeeded: an angle or a value without an answer. */
	return "Not defined";
}

/* Draws the angle's unit at the upper card's lower left. */
static void
view_draw_unit(
	const struct calc_view *view,
	const struct kl_style *style,
	const struct calc_engine *engine)
{
	const struct kl_rect *card;
	const char *words;

	/* The unit the engine counts angles in. */
	words = "deg";
	if (engine->unit == NUMBER_RADIANS)
		words = "rad";

	/* At the card's lower left. */
	card = &view->layout.display;
	(void)kl_text_draw(style->text, style->canvas, card->x + VIEW_SIDE, card->y + card->height - VIEW_UNIT_RISE,
	    words, strlen(words), VIEW_TEXT_UNIT, 0, style->theme->text_secondary);
}

/* Draws the message while its time lasts. */
static void
view_draw_message(
	struct calc_view *view,
	const struct kl_style *style,
	uint64_t now_us)
{
	const struct kl_rect *card;

	/* Without a message nothing is drawn. */
	if (view->message == NULL)
		return;

	/* A message past its time goes. */
	if (now_us >= view->message_until_us) {
		view->message = NULL;
		return;
	}

	/* A chip at the foot of the upper card. */
	card = &view->layout.display;
	kl_chip(style, card->x + card->width / 2, card->y + card->height - VIEW_MESSAGE_RISE, kl_tr(view->message));
}

/* Draws the history's card where the layout has one. */
static void
view_draw_history(
	struct calc_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	uint64_t now_us)
{
	/* Only with a history to show and a place for it. */
	if (view->history == NULL || view->layout.history.width <= 0)
		return;

	/* The card, the history on it, and whether that still moves. */
	kl_panel(style, &view->layout.history, 0);
	view->choice = calc_history_view_draw(&view->history_view, ui, style, &view->layout.history, view->history,
	    view->locale, view->wish.history_over, view->now, now_us);
	if (view->history_view.moving != 0)
		view->moving = 1;
}

/* Takes and draws the edge of the history's pane, between the cards and it. */
static void
view_draw_edge(
	struct calc_view *view,
	struct kl_ui *ui,
	const struct kl_style *style)
{
	struct kl_rect between;
	const struct kl_rect *card;

	/* Only a window with a pane has an edge to draw. */
	if (view->panes == NULL)
		return;

	/* The edge is the gap left of the pane. */
	if (view->layout.history.width > 0 && view->wish.history_over == 0) {
		card = &view->layout.display;
		between.x = card->x + card->width;
		between.y = view->layout.history.y;
		between.width = view->layout.history.x - between.x;
		between.height = view->layout.history.height;
		pn_handle(view->panes, ui, style, 0U, &between);
	}

	/* What the pane draws over the frame goes last. */
	pn_over(view->panes, style);
}
