/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The field of the title bar's box while it is edited, on a plain Wayland
 * compositor of Linux: the look and the editing of the library's fields
 * (ui/field.c), for a text longer than theirs holds (a URL of up to
 * KEIUI_CHROME_TEXT_MOST bytes).  It takes the keys, the input method's text
 * and the clipboard (edit-text.c does the editing), draws, and notes where
 * the input method's caret is.
 *
 * Where a character stands across is measured at the size the canvas's
 * scale draws it at, as the glyphs' rounded advances at another size do not
 * add up to the same over a long text.  The character nearest a point is
 * found by halving, as the widths grow from left to right; in a text with
 * right-to-left parts the point then goes only near it.
 *
 * The text may be secret and goes into no line.
 */

#include "apps/libkeiland/linux/chrome-private.h"

#include <string.h>

/* The text's size and its margin inside the field (units), as the library's fields have them. */
#define FIELD_TEXT		14U
#define FIELD_SIDE		12

/* The most pixels a size of text is drawn at (ui/text.c keeps its glyphs to it). */
#define FIELD_PIXELS_MOST	255U

/* Values referenced: evdev's key code (linux/input-event-codes.h) of A. */
#define FIELD_KEY_A		30U

static int field_wants(uint32_t code, unsigned modifiers);
static unsigned field_take(struct kl_ui *ui, uint32_t id, struct chrome_field *field, const struct keiui_input *input);
static unsigned field_command(struct kl_ui *ui, uint32_t id, struct chrome_field *field, unsigned command, unsigned modifiers);
static unsigned field_key(struct chrome_field *field, uint32_t code, unsigned modifiers);
static unsigned field_record(struct kl_ui *ui, uint32_t id, struct chrome_field *field, size_t length, size_t caret, size_t anchor);
static void field_pointer(struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *rect, struct chrome_field *field, unsigned state);
static size_t field_at(const struct kl_style *style, const struct chrome_field *field, int x);
static unsigned field_pixels(const struct kl_canvas *canvas);
static int field_units(const struct kl_canvas *canvas, int pixels);
static int field_place(const struct kl_style *style, const char *line, size_t length, size_t offset);
static void field_draw(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, struct chrome_field *field, const char *placeholder, int focused);
static void field_ground(const struct kl_style *style, const char *line, size_t length, int x, const struct kl_rect *rect, size_t from, size_t to, kl_color color);
static void field_composed(const struct kl_style *style, const char *line, size_t length, int x, int baseline, const struct kl_rect *rect, size_t from, size_t to, uint32_t ground, uint32_t ink);

/*
 * Draws the field in a rectangle and takes its input; reports what happened
 * (KL_FIELD_* bits, KL_FIELD_CHANGED only for a text that differs).
 * placeholder (may be NULL) shows while it is empty.
 */
unsigned
keiui_chrome_field(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	struct chrome_field *field,
	const char *placeholder)
{
	struct keiui_input input;
	unsigned changes;
	unsigned state;
	int focused;
	int taken;

	/* The record: it takes the keyboard and a drag that selects. */
	state = keiui_ui_widget(ui, id, 0U, rect, KEIUI_FOCUSABLE | KEIUI_DRAGGABLE | KEIUI_TEXT_WIDGET);
	focused = 0;
	if ((state & KL_HIT_FOCUSED) != 0U)
		focused = 1;

	/* The pointer puts the caret and selects. */
	field_pointer(ui, style, rect, field, state);

	/* The keys while it has the keyboard, and the text an input method sent for it, in the order they came. */
	changes = 0U;
	for (;;) {
		taken = keiui_ui_take_input(ui, id, 0U, field_wants, &input);
		if (!taken)
			break;
		changes |= field_take(ui, id, field, &input);
	}

	/* The field as it is now. */
	field_draw(ui, style, id, rect, field, placeholder, focused);

	/* Reports what happened. */
	return changes;
}

/* Tells whether the field takes a key: a character, its editing keys, Enter and Esc (with Control, A and the editing commands). */
static int
field_wants(
	uint32_t code,
	unsigned modifiers)
{
	uint32_t character;
	unsigned command;

	/* Alt's and Super's keys are the program's. */
	if ((modifiers & (KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return 0;

	/* Control's keys are A (select all) and the editing commands. */
	if ((modifiers & KL_MOD_CTRL) != 0U) {
		if (code == FIELD_KEY_A)
			return 1;
		command = keiui_edit_command(code, modifiers);
		if (command != KEIUI_EDIT_NONE)
			return 1;
		return 0;
	}

	/* The editing keys. */
	switch (code) {
	case KL_KEY_LEFT:
	case KL_KEY_RIGHT:
	case KL_KEY_HOME:
	case KL_KEY_END:
	case KL_KEY_BACKSPACE:
	case KL_KEY_DELETE:
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
	case KL_KEY_ESC:
		return 1;
	default:
		break;
	}

	/* A key that types a character. */
	character = kl_key_character(code, modifiers);
	if (character != 0U)
		return 1;

	/* Nothing to do with it. */
	return 0;
}

/* Carries out one input: an editing command, a key, a text to commit or bytes to delete; reports what happened (KL_FIELD_* bits). */
static unsigned
field_take(
	struct kl_ui *ui,
	uint32_t id,
	struct chrome_field *field,
	const struct keiui_input *input)
{
	unsigned command;
	unsigned changes;
	unsigned changed;
	size_t length;
	size_t caret;
	size_t anchor;

	/* An editing command has its own way into the history. */
	command = KEIUI_EDIT_NONE;
	if (input->kind == KEIUI_INPUT_KEY)
		command = keiui_edit_command(input->code, input->modifiers);
	if (command != KEIUI_EDIT_NONE) {
		changes = field_command(ui, id, field, command, input->modifiers);
		return changes;
	}

	/* The text before the input, for the history. */
	length = field->text.length;
	caret = field->text.caret;
	anchor = field->text.anchor;
	memcpy(field->before, field->text.text, length + 1U);

	/* Each kind of input. */
	changes = 0U;
	switch (input->kind) {
	case KEIUI_INPUT_KEY:
		changes = field_key(field, input->code, input->modifiers);
		break;
	case KEIUI_INPUT_COMMIT:
		(void)keiui_chrome_text_insert(&field->text, input->text);
		break;
	case KEIUI_INPUT_DELETE:
		(void)keiui_chrome_text_delete_around(&field->text, (size_t)input->before, (size_t)input->after);
		break;
	default:
		break;
	}

	/* A change goes in the history. */
	changed = field_record(ui, id, field, length, caret, anchor);

	/* Succeeded: what the input did. */
	return changes | changed;
}

/* Carries out an editing command: undo and redo, copy, cut and paste through the window's clipboard, a word left or right. */
static unsigned
field_command(
	struct kl_ui *ui,
	uint32_t id,
	struct chrome_field *field,
	unsigned command,
	unsigned modifiers)
{
	enum keiui_chrome_motion motion;
	struct chrome_text *text;
	unsigned changed;
	size_t length;
	size_t caret;
	size_t anchor;
	size_t start;
	size_t end;
	size_t pasted;
	int extend;
	int redo;
	int done;

	/* What the field had, for the history of a cut or a paste. */
	text = &field->text;
	length = text->length;
	caret = text->caret;
	anchor = text->anchor;
	memcpy(field->before, text->text, length + 1U);
	keiui_chrome_text_selection(text, &start, &end);

	/* Each command. */
	switch (command) {
	case KEIUI_EDIT_UNDO:
	case KEIUI_EDIT_REDO:
		/* The history's change, within the text's room. */
		redo = 0;
		if (command == KEIUI_EDIT_REDO)
			redo = 1;
		done = keiui_edit_undo(ui, id, redo, text->text, &text->length, sizeof(text->text), &text->caret, &text->anchor);
		if (!done)
			return 0U;
		return KL_FIELD_CHANGED;
	case KEIUI_EDIT_COPY:
		/* The selection. */
		if (end > start)
			keiui_edit_copy(ui, text->text + start, end - start);
		return 0U;
	case KEIUI_EDIT_CUT:
		/* The selection copied and erased. */
		if (end == start)
			return 0U;
		keiui_edit_copy(ui, text->text + start, end - start);
		(void)keiui_chrome_text_erase(text);
		break;
	case KEIUI_EDIT_PASTE:
		/* The clipboard's text in place of the selection, as much as fits. */
		pasted = keiui_edit_paste(ui, field->pasted, sizeof(field->pasted));
		if (pasted == 0U)
			return 0U;
		(void)keiui_chrome_text_insert(text, field->pasted);
		break;
	case KEIUI_EDIT_WORD_LEFT:
	case KEIUI_EDIT_WORD_RIGHT:
		/* The caret a word on; Shift keeps the selection's other end. */
		motion = KEIUI_CHROME_WORD_LEFT;
		if (command == KEIUI_EDIT_WORD_RIGHT)
			motion = KEIUI_CHROME_WORD_RIGHT;
		extend = 0;
		if ((modifiers & KL_MOD_SHIFT) != 0U)
			extend = 1;
		keiui_chrome_text_move(text, motion, extend);
		return 0U;
	default:
		return 0U;
	}

	/* A cut or a paste goes in the history. */
	changed = field_record(ui, id, field, length, caret, anchor);
	return changed;
}

/* Carries out one key that is no editing command; reports an end (KL_FIELD_SUBMITTED or _CANCELLED). */
static unsigned
field_key(
	struct chrome_field *field,
	uint32_t code,
	unsigned modifiers)
{
	struct chrome_text *text;
	uint32_t character;
	char typed[2];
	int extend;

	/* Shift keeps the other end of the selection where it is. */
	text = &field->text;
	extend = 0;
	if ((modifiers & KL_MOD_SHIFT) != 0U)
		extend = 1;

	/* The keys that move, erase, submit and cancel. */
	switch (code) {
	case KL_KEY_LEFT:
		keiui_chrome_text_move(text, KEIUI_CHROME_LEFT, extend);
		return 0U;
	case KL_KEY_RIGHT:
		keiui_chrome_text_move(text, KEIUI_CHROME_RIGHT, extend);
		return 0U;
	case KL_KEY_HOME:
		keiui_chrome_text_move(text, KEIUI_CHROME_HOME, extend);
		return 0U;
	case KL_KEY_END:
		keiui_chrome_text_move(text, KEIUI_CHROME_END, extend);
		return 0U;
	case KL_KEY_BACKSPACE:
		(void)keiui_chrome_text_backspace(text);
		return 0U;
	case KL_KEY_DELETE:
		(void)keiui_chrome_text_delete(text);
		return 0U;
	case KL_KEY_ENTER:
	case KL_KEY_KPENTER:
		return KL_FIELD_SUBMITTED;
	case KL_KEY_ESC:
		return KL_FIELD_CANCELLED;
	default:
		break;
	}

	/* Ctrl+A selects the whole text. */
	if ((modifiers & KL_MOD_CTRL) != 0U) {
		keiui_chrome_text_select_all(text);
		return 0U;
	}

	/* A character replaces the selection. */
	character = kl_key_character(code, modifiers);
	if (character == 0U)
		return 0U;
	typed[0] = (char)character;
	typed[1] = '\0';
	(void)keiui_chrome_text_insert(text, typed);

	/* Succeeded: the field goes on. */
	return 0U;
}

/* Records a change from the text kept before an input, with the caret and the anchor it had; KL_FIELD_CHANGED when there is one. */
static unsigned
field_record(
	struct kl_ui *ui,
	uint32_t id,
	struct chrome_field *field,
	size_t length,
	size_t caret,
	size_t anchor)
{
	int differ;

	/* Whether the text is another. */
	differ = 1;
	if (field->text.length == length)
		differ = memcmp(field->before, field->text.text, length);
	if (differ == 0)
		return 0U;

	keiui_edit_record(ui, id, field->before, length, caret, anchor, field->text.text, field->text.length);

	/* Succeeded: the text changed. */
	return KL_FIELD_CHANGED;
}

/*
 * Follows the pointer: a press puts the caret at the character nearest
 * where it went down, a drag selects from there, and a double click selects
 * the whole text.  The press is marked when the button goes down, as a
 * press may come right after a release, with no frame in between that
 * shows the field let go.
 */
static void
field_pointer(
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_rect *rect,
	struct chrome_field *field,
	unsigned state)
{
	double pointer_x;
	double pointer_y;
	size_t at;
	int origin;

	/* A press held on the field. */
	if ((state & KL_HIT_ACTIVE) != 0U) {
		/* Where the text starts, as last drawn. */
		origin = rect->x + FIELD_SIDE - field->scroll;

		/* Its first frame starts the selection where the button went down. */
		if (field->pressed) {
			at = field_at(style, field, (int)field->press_x - origin);
			field->text.anchor = at;
		}

		/* The caret follows the pointer. */
		kl_ui_pointer(ui, &pointer_x, &pointer_y);
		field->text.caret = field_at(style, field, (int)pointer_x - origin);
	}

	/* The press is taken. */
	field->pressed = 0;

	/* The second click of two selects everything. */
	if ((state & KL_HIT_CLICKED) != 0U && (state & KL_HIT_DOUBLE) != 0U)
		keiui_chrome_text_select_all(&field->text);
}

/* Reports the offset of the character boundary nearest a place (units from the text's start). */
static size_t
field_at(
	const struct kl_style *style,
	const struct chrome_field *field,
	int x)
{
	const struct chrome_text *text;
	size_t low;
	size_t high;
	size_t next;
	size_t middle;
	int place;
	int left;
	int right;

	/* Halves the boundaries until the place lies between two neighbours. */
	text = &field->text;
	low = 0U;
	high = text->length;
	for (;;) {
		next = keiui_chrome_text_next(text, low);
		if (next >= high)
			break;

		/* The boundary at or before the middle, the next one when that is the low one. */
		middle = keiui_chrome_text_next(text, low + (high - low) / 2U);
		middle = keiui_chrome_text_previous(text, middle);
		if (middle <= low)
			middle = next;

		/* The side of it the place is on. */
		place = field_place(style, text->text, text->length, middle);
		if (place <= x) {
			low = middle;
		} else {
			high = middle;
		}
	}

	/* The nearer of the two. */
	left = x - field_place(style, text->text, text->length, low);
	right = field_place(style, text->text, text->length, high) - x;
	if (right < left)
		return high;

	/* The one at or before the place. */
	return low;
}

/* Reports the size in pixels the field's text is drawn at on a canvas, as ui/text.c rounds it. */
static unsigned
field_pixels(
	const struct kl_canvas *canvas)
{
	unsigned size;

	/* A canvas of the plain scale. */
	if (canvas->scale == 0U || canvas->scale == KL_SCALE_BASE)
		return FIELD_TEXT;

	/* The size at the scale, to the nearest, within what is drawn. */
	size = (FIELD_TEXT * canvas->scale + KL_SCALE_BASE / 2U) / KL_SCALE_BASE;
	if (size == 0U)
		size = 1U;
	if (size > FIELD_PIXELS_MOST)
		size = FIELD_PIXELS_MOST;

	/* The size. */
	return size;
}

/* Gives a distance of a canvas's pixels (0 or more) in its units, to the nearest. */
static int
field_units(
	const struct kl_canvas *canvas,
	int pixels)
{
	int scale;

	/* A canvas of the plain scale. */
	if (canvas->scale == 0U || canvas->scale == KL_SCALE_BASE)
		return pixels;

	/* Over the scale. */
	scale = (int)canvas->scale;
	return (pixels * (int)KL_SCALE_BASE + scale / 2) / scale;
}

/* Reports where an offset of a line stands across, in units from the line's start, as it is drawn. */
static int
field_place(
	const struct kl_style *style,
	const char *line,
	size_t length,
	size_t offset)
{
	unsigned size;
	int pixels;
	int units;

	/* Measured at the size the glyphs are drawn at. */
	size = field_pixels(style->canvas);
	pixels = kl_text_place(style->text, line, length, offset, size, 0);

	/* Back in the canvas's units. */
	units = field_units(style->canvas, pixels);
	return units;
}

/*
 * Draws the field: its ground and edge, the selection, the text (with what
 * the input method composes in place of the selection) or the placeholder,
 * and the caret, scrolled across so that the caret shows.
 */
static void
field_draw(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	struct chrome_field *field,
	const char *placeholder,
	int focused)
{
	const struct kl_theme *theme;
	const struct ka_compose_colors *colors;
	const struct chrome_text *text;
	struct ka_compose_range range;
	struct kl_rect inside;
	struct kl_rect caret;
	const char *preedit;
	const char *line;
	size_t length;
	size_t preedit_length;
	size_t start;
	size_t end;
	size_t from;
	size_t to;
	size_t offset;
	uint32_t bar;
	float across;
	int caret_shown;
	int caret_x;
	int focus_x;
	int line_width;
	int baseline;
	int width;
	int light;
	int x;

	/* The text, its selection and its caret. */
	theme = style->theme;
	text = &field->text;
	keiui_chrome_text_selection(text, &start, &end);
	line = text->text;
	length = text->length;
	offset = text->caret;
	from = start;
	to = end;
	caret_shown = focused;

	/*
	 * What the input method composes stands in place of the selection, which
	 * is hidden and not changed, so that a composing given up leaves it.  The
	 * caret is at the method's cursor or the start of the segment converted.
	 */
	memset(&range, 0, sizeof(range));
	preedit = keiui_ui_preedit(ui, id, 0U, focused, &range);
	preedit_length = 0U;
	if (preedit != NULL) {
		preedit_length = strlen(preedit);
		memcpy(field->shown, text->text, start);
		memcpy(field->shown + start, preedit, preedit_length);
		memcpy(field->shown + start + preedit_length, text->text + end, text->length - end + 1U);
		line = field->shown;
		length = text->length - (end - start) + preedit_length;
		offset = start + range.begin;
		from = start;
		to = start;
		if (!range.caret)
			caret_shown = 0;
	}

	/* A segment being converted is kept in sight: its end first, then its start. */
	width = rect->width - 2 * FIELD_SIDE;
	if (preedit != NULL && range.focused) {
		focus_x = field_place(style, line, length, start + range.end);
		if (focus_x - field->scroll > width)
			field->scroll = focus_x - width;
		if (focus_x < field->scroll)
			field->scroll = focus_x;
	}

	/* Then the caret, at the right and at the left. */
	caret_x = field_place(style, line, length, offset);
	if (caret_x - field->scroll > width)
		field->scroll = caret_x - width;
	if (caret_x < field->scroll)
		field->scroll = caret_x;

	/* No further than the text's end, so that a text made shorter shows from where it can. */
	line_width = field_place(style, line, length, length);
	if (field->scroll > line_width - width)
		field->scroll = line_width - width;
	if (field->scroll < 0)
		field->scroll = 0;

	/* The ground, with the accent's edge while it has the keyboard. */
	kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, theme->panel);
	if (focused) {
		kl_canvas_round_border(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, 1.5f, theme->accent);
	} else {
		kl_canvas_round_border(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, 1.0f, theme->control_edge);
	}

	/* Inside the field, the text starting a margin in, scrolled. */
	inside.x = rect->x + FIELD_SIDE / 2;
	inside.y = rect->y;
	inside.width = rect->width - FIELD_SIDE;
	inside.height = rect->height;
	kl_canvas_clip_push(style->canvas, &inside);
	x = rect->x + FIELD_SIDE - field->scroll;
	baseline = kl_text_center(FIELD_TEXT, rect->y, rect->height);

	/* The selection's ground, then the text or the placeholder. */
	if (from != to && focused)
		field_ground(style, line, length, x, rect, from, to, theme->selection);
	if (length == 0U && placeholder != NULL) {
		(void)kl_text_draw(style->text, style->canvas, rect->x + FIELD_SIDE, baseline, placeholder, strlen(placeholder), FIELD_TEXT, 0, theme->text_faint);
	} else {
		(void)kl_text_draw(style->text, style->canvas, x, baseline, line, length, FIELD_TEXT, 0, theme->text);
	}

	/* The composed text on its ground, and the segment converted on a deeper one. */
	light = ka_compose_light(theme->text);
	colors = ka_compose_colors_of(light);
	if (preedit != NULL && !range.bare) {
		field_composed(style, line, length, x, baseline, rect, start, start + preedit_length, colors->ground, colors->ink);
		if (range.focused)
			field_composed(style, line, length, x, baseline, rect, start + range.begin, start + range.end, colors->focus_ground, colors->focus_ink);
	}

	/* The caret, in the composed text's ink over its ground. */
	bar = theme->accent;
	if (preedit != NULL && !range.bare)
		bar = colors->ink;
	across = (float)(x + caret_x) + 0.75f;
	if (caret_shown)
		kl_canvas_line(style->canvas, across, (float)rect->y + 8.0f, across, (float)(rect->y + rect->height) - 8.0f, 1.5f, bar);

	/* The text's clip ends. */
	kl_canvas_clip_pop(style->canvas);

	/* With the keyboard, the input method is told where the caret is and the text around it. */
	if (!focused)
		return;
	caret.x = x + caret_x;
	caret.y = rect->y + 8;
	caret.width = 2;
	caret.height = rect->height - 16;
	keiui_ui_text_caret(ui, &caret, 0, text->text, text->caret, text->anchor);
}

/* Draws the selection's ground behind the bytes from one offset to another; x is where the line is drawn from. */
static void
field_ground(
	const struct kl_style *style,
	const char *line,
	size_t length,
	int x,
	const struct kl_rect *rect,
	size_t from,
	size_t to,
	kl_color color)
{
	struct kl_text_span spans[KL_TEXT_SPANS];
	unsigned size;
	unsigned count;
	unsigned index;
	int left;
	int right;

	/* The parts the bytes are drawn in, at the size drawn. */
	size = field_pixels(style->canvas);
	count = kl_text_spans(style->text, line, length, from, to, size, 0, spans);

	/* A ground for each. */
	for (index = 0U; index < count; index++) {
		left = field_units(style->canvas, spans[index].left);
		right = field_units(style->canvas, spans[index].right);
		kl_canvas_round(style->canvas, (float)(x + left), (float)rect->y + 7.0f, (float)(right - left), (float)rect->height - 14.0f, 2.0f, color);
	}
}

/* Draws part of the line over a ground of composed text, clipped to the part, in its ink. */
static void
field_composed(
	const struct kl_style *style,
	const char *line,
	size_t length,
	int x,
	int baseline,
	const struct kl_rect *rect,
	size_t from,
	size_t to,
	uint32_t ground,
	uint32_t ink)
{
	struct kl_text_span spans[KL_TEXT_SPANS];
	struct kl_rect part;
	unsigned size;
	unsigned count;
	unsigned index;
	int left;
	int right;

	/* Where the part stands across, at the size drawn. */
	size = field_pixels(style->canvas);
	count = kl_text_spans(style->text, line, length, from, to, size, 0, spans);

	/* The ground, then the line over it, only within each. */
	for (index = 0U; index < count; index++) {
		left = field_units(style->canvas, spans[index].left);
		right = field_units(style->canvas, spans[index].right);
		part.x = x + left;
		part.y = rect->y + 7;
		part.width = right - left;
		part.height = rect->height - 14;
		kl_canvas_clip_push(style->canvas, &part);
		kl_canvas_fill(style->canvas, &part, ground);
		(void)kl_text_draw(style->text, style->canvas, x, baseline, line, length, FIELD_TEXT, 0, ink);
		kl_canvas_clip_pop(style->canvas);
	}
}
