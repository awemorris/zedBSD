/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The one-line text field of the library (ws090-p005), in Settings' look
 * (settings/page-network.c: white with 8-pixel corners, the accent's edge
 * while it has the keyboard, a thin caret) and with the editing of the
 * file chooser's and Files' fields: characters of the US layout, Left and
 * Right (with Shift, the selection), Home and End, Backspace and Delete,
 * Ctrl+A; Enter submits and Esc cancels.  A click or a tap takes the
 * keyboard and puts the caret at the character nearest the point.  A
 * secret field shows its characters as dots.
 *
 * A field that is not secret also takes the text an input method or the
 * on-screen keyboard sends (kl_ui_text): a commit goes in place of the
 * selection, the bytes around the caret are deleted, and the text being
 * composed shows at the caret on a tinted ground, the segment being
 * converted on a deeper one, until it is committed (artwork/compose.h).
 * A plain field (KL_VERSION 47: an address, a key shown as typed) shows
 * its characters but takes no input method, as a secret one.  A field's
 * limit (KL_VERSION 64, ws177-p004) is the most bytes its text holds: a
 * key or a commit past it puts in nothing more, or what fits.
 *
 * In kana input (KL_VERSION 132) the caret of an ordinary field with nothing
 * selected or composed is a block over the next character, one full-width
 * character at the end; the character shows reversed in it.
 *
 * KL_VERSION 67 (ws177-p013): Ctrl+Z takes the last change back and
 * Ctrl+Shift+Z or Ctrl+Y does it again (one change a key or a commit,
 * the window's input keeping the history), Ctrl+C, Ctrl+X and Ctrl+V copy,
 * cut and paste through the window's clipboard (a secret field copies
 * nothing), and Ctrl+Left and Ctrl+Right move a word (with Shift, the
 * selection).
 *
 * KL_VERSION 74 (ws190-p002, plan/ws190/phase001/phase.md section 2.3): a
 * finger's double tap on the text selects the word there and puts the
 * field in the fingers' selection (kl_ui's): a handle at each end of the
 * selection, which a finger drags, and the bar of editing buttons, whose
 * commands come back as the keys they stand for.  A tap elsewhere, a key, a
 * text an input method sends or composes, or a text the program sets ends
 * it.  A mouse's double click still selects the whole text.
 */

#include "internal.h"

#include <string.h>

/* The text's size and its margin inside the field. */
#define FIELD_TEXT		14U
#define FIELD_SIDE		12

/* The dot a secret field shows for each character, in UTF-8. */
#define FIELD_DOT		"\xe2\x80\xa2"

static int field_wants(uint32_t code, unsigned modifiers);
static unsigned field_key(struct kl_field *field, uint32_t code, unsigned modifiers);
static void field_erase(struct kl_field *field);
static size_t field_prev(const struct kl_field *field, size_t at);
static size_t field_next(const struct kl_field *field, size_t at);
static size_t field_shown(const struct kl_field *field, char *out, size_t size, size_t through);
static int field_caret_block(struct kl_ui *ui, const struct kl_style *style, const struct kl_field *field, const char *preedit, const char *shown, size_t length, size_t caret_offset, int caret_x);
static size_t field_at(const struct kl_style *style, const struct kl_field *field, int x);
static unsigned field_input(struct kl_field *field, const struct keiui_input *input);
static unsigned field_take(struct kl_ui *ui, uint32_t id, struct kl_field *field, const struct keiui_input *input);
static unsigned field_edit(struct kl_ui *ui, uint32_t id, struct kl_field *field, unsigned command, unsigned modifiers);
static void field_insert(struct kl_field *field, const char *text);
static void field_delete_around(struct kl_field *field, size_t before, size_t after);
static size_t field_room(const struct kl_field *field);
static size_t field_boundary(const char *text, size_t at);
static void field_select_click(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, struct kl_field *field, unsigned state);
static void field_select_long_press(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, struct kl_field *field, double lx, double ly);
static void field_select_after(struct kl_ui *ui, uint32_t id, struct kl_field *field, const struct keiui_input *input);
static int field_select_check(struct kl_ui *ui, uint32_t id, struct kl_field *field);
static void field_select_drawn(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, const struct kl_field *field, const char *shown, size_t length);
static size_t field_view_position(void *data, double x, double y);
static void field_view_caret(void *data, size_t position, struct kl_rect *rect);
static void field_view_word(void *data, size_t position, size_t *start, size_t *end);

/* The answers of a field's view to the fingers' selection, from its copy in kl_ui (ws190-p002). */
static const struct kl_text_view field_view = {
	field_view_position,
	field_view_caret,
	field_view_word
};

/*
 * Sets a field's text, with the caret at its end and nothing selected.
 */
void
kl_field_set(
	struct kl_field *field,
	const char *text)
{
	size_t room;
	size_t length;

	/* The text, cut to the field's limit at a character's start. */
	room = field_room(field);
	length = strlen(text);
	if (length > room)
		length = field_boundary(text, room);
	memcpy(field->text, text, length);
	field->text[length] = '\0';
	field->length = length;

	/* The caret at the end. */
	field->caret = field->length;
	field->anchor = field->length;
	field->scroll = 0;
}

/*
 * Sets the most bytes a field's text may hold (0: the field's room); a
 * text longer than that now is cut at a character's start, with the caret
 * at its end.
 */
void
kl_field_set_limit(
	struct kl_field *field,
	size_t limit)
{
	size_t room;

	/* The limit, no more than the field's room. */
	if (limit > sizeof(field->text) - 1U)
		limit = sizeof(field->text) - 1U;
	field->limit = limit;

	/* A text that fits stays as it is. */
	room = field_room(field);
	if (field->length <= room)
		return;

	/* A longer one is cut, and the caret goes to its end. */
	field->length = field_boundary(field->text, room);
	field->text[field->length] = '\0';
	field->caret = field->length;
	field->anchor = field->length;
	field->scroll = 0;
}

/*
 * Draws a text field in a rectangle and takes its input; reports what
 * happened (KL_FIELD_* bits).  placeholder (may be NULL) shows while it
 * is empty.
 */
unsigned
kl_field(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	struct kl_field *field,
	const char *placeholder)
{
	const struct kl_theme *theme;
	const struct ka_compose_colors *colors;
	const char *preedit;
	struct ka_compose_range range;
	struct keiui_input input;
	struct kl_rect inside;
	struct kl_rect caret;
	struct kl_rect block;
	char shown[KL_FIELD_MAX * 3U + KL_WINDOW_PREEDIT_MAX];
	unsigned changes;
	unsigned state;
	size_t length;
	size_t preedit_length;
	size_t caret_offset;
	size_t start;
	size_t end;
	uint32_t bar;
	int caret_x;
	int caret_shown;
	int left_x;
	int right_x;
	int focus_x;
	int baseline;
	int cell;
	int light;
	int width;
	int taken;
	int focused;
	int holding;
	int owned;

	double lx;
	double ly;

	/* The record: it takes the keyboard and touch long-presses. */
	theme = style->theme;
	state = keiui_ui_widget(ui, id, 0U, rect, KEIUI_FOCUSABLE | KEIUI_TEXT_WIDGET);
	focused = 0;
	if ((state & KL_HIT_FOCUSED) != 0U)
		focused = 1;

	/*
	 * A click or a tap puts the caret at the point (twice: the whole text
	 * selected); a finger's double tap, or its tap in the fingers'
	 * selection, is the selection's (ws190-p002).
	 */
	changes = 0;
	if ((state & KL_HIT_CLICKED) != 0U)
		field_select_click(ui, style, id, rect, field, state);
	if (keiui_ui_long_pressed(ui, id, 0U, &lx, &ly))
		field_select_long_press(ui, style, id, rect, field, lx, ly);

	/* The keys while it has the keyboard, and the text an input method sent for it, in the order they came. */
	for (;;) {
		taken = keiui_ui_take_input(ui, id, 0U, field_wants, &input);
		if (!taken)
			break;
		changes |= field_take(ui, id, field, &input);
		field_select_after(ui, id, field, &input);
	}

	/* The fingers' selection's ends, as the field shows them (another text the program set ends it). */
	holding = field_select_check(ui, id, field);

	/* The text an input method is composing for it (a secret field's characters do not show, so neither does it). */
	memset(&range, 0, sizeof(range));
	preedit = keiui_ui_preedit(ui, id, 0U, focused, &range);
	if (field->secret || field->plain)
		preedit = NULL;

	/* A text being composed ends the fingers' selection (its handles would stand off the composed text). */
	if (preedit != NULL) {
		owned = keiui_ui_select_owned(ui, id, 0U);
		if (owned)
			keiui_ui_select_end(ui);
		holding = 0;
	}

	/* The ground: white, with the accent's edge while it has the keyboard. */
	kl_canvas_round(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, theme->panel);
	if (focused)
		kl_canvas_round_border(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, 1.5f, theme->accent);
	else
		kl_canvas_round_border(style->canvas, (float)rect->x, (float)rect->y, (float)rect->width, (float)rect->height, theme->control_radius, 1.0f, theme->control_edge);

	/* The text as shown (dots for a secret one), and where the caret and the selection's ends are in it. */
	length = field_shown(field, shown, sizeof(shown), field->length);
	start = field->anchor;
	end = field->caret;
	if (start > end) {
		start = field->caret;
		end = field->anchor;
	}

	/*
	 * The text being composed shows at the caret, inside the text as shown
	 * (a field that is not secret shows its own bytes, so the caret's
	 * offset is the same in both); no selection shows meanwhile, since the
	 * commit replaces it.
	 */
	preedit_length = 0;
	if (preedit != NULL) {
		preedit_length = strlen(preedit);
		memmove(shown + field->caret + preedit_length, shown + field->caret, length - field->caret + 1U);
		memcpy(shown + field->caret, preedit, preedit_length);
		length += preedit_length;
		start = field->caret;
		end = field->caret;
	}

	/*
	 * The caret's offset in the text as shown: while one is composed, at its
	 * cursor or the start of the segment being converted (where the input
	 * method's list opens), or at the composed text's end.  A bar is drawn
	 * only where the input method has a cursor.
	 */
	caret_offset = field_shown(field, NULL, 0U, field->caret);
	caret_shown = focused;
	if (preedit != NULL) {
		caret_offset += range.begin;
		if (!range.caret)
			caret_shown = 0;
	}

	/* Where the caret and the selection's ends stand across. */
	caret_x = kl_text_width(style->text, shown, caret_offset, FIELD_TEXT, 0);
	left_x = kl_text_width(style->text, shown, field_shown(field, NULL, 0U, start), FIELD_TEXT, 0);
	right_x = kl_text_width(style->text, shown, field_shown(field, NULL, 0U, end), FIELD_TEXT, 0);

	/* In kana input the caret is a block over the next character (0: a bar), also while a text is composed and the input method shows a cursor. */
	cell = 0;
	if (focused &&
	    (preedit == NULL || range.caret))
		cell = field_caret_block(ui, style, field, preedit, shown, length, caret_offset, caret_x);

	/* The text scrolls across just enough to keep the caret inside (a finger dragging a handle scrolls it itself); a block needs its own width at the right. */
	width = rect->width - 2 * FIELD_SIDE;
	if (cell > 0)
		width -= cell - FIELD_SIDE / 2;

	/* A segment being converted is kept in sight: its end first, then its start, which wins when it is wider than the field. */
	if (!holding &&
	    preedit != NULL &&
	    range.focused) {
		focus_x = kl_text_width(style->text, shown, field->caret + range.end, FIELD_TEXT, 0);
		if (focus_x - field->scroll > width)
			field->scroll = focus_x - width;

		/* Or back, when it starts left of the field. */
		if (focus_x < field->scroll)
			field->scroll = focus_x;
	}

	/* Then the caret, at the right and at the left. */
	if (!holding && caret_x - field->scroll > width)
		field->scroll = caret_x - width;
	if (!holding && caret_x < field->scroll)
		field->scroll = caret_x;

	/* Inside the field: the selection, the text or the placeholder, and the caret while it has the keyboard. */
	inside.x = rect->x + FIELD_SIDE / 2;
	inside.y = rect->y;
	inside.width = rect->width - FIELD_SIDE;
	inside.height = rect->height;
	kl_canvas_clip_push(style->canvas, &inside);
	baseline = kl_text_center(FIELD_TEXT, rect->y, rect->height);
	if (start != end && focused)
		kl_canvas_round(style->canvas, (float)(rect->x + FIELD_SIDE + left_x - field->scroll), (float)rect->y + 7.0f, (float)(right_x - left_x), (float)rect->height - 14.0f, 2.0f, theme->selection);
	if (field->length == 0 && preedit == NULL && placeholder != NULL)
		(void)kl_text_draw(style->text, style->canvas, rect->x + FIELD_SIDE, baseline, placeholder, strlen(placeholder), FIELD_TEXT, 0, theme->text_faint);
	else
		(void)kl_text_draw(style->text, style->canvas, rect->x + FIELD_SIDE - field->scroll, baseline, shown, length, FIELD_TEXT, 0, theme->text);

	/*
	 * The text being composed stands on its ground, and the segment being
	 * converted on the deeper one, so that it reads as not yet written; one
	 * on no ground (SKK's) reads by its own marks, in the text's colour.
	 */
	light = ka_compose_light(theme->text);
	colors = ka_compose_colors_of(light);
	if (preedit != NULL && !range.bare) {
		keiui_compose_draw(style, shown, length, rect->x + FIELD_SIDE - field->scroll, baseline, rect->y + 7, rect->height - 14, field->caret, field->caret + preedit_length, colors->ground, colors->ink, FIELD_TEXT);
		if (range.focused)
			keiui_compose_draw(style, shown, length, rect->x + FIELD_SIDE - field->scroll, baseline, rect->y + 7, rect->height - 14, field->caret + range.begin, field->caret + range.end, colors->focus_ground, colors->focus_ink, FIELD_TEXT);
	}

	/* In kana input, the block over the next character, over the placeholder while the field is empty. */
	if (cell > 0) {
		block.x = rect->x + FIELD_SIDE + caret_x - field->scroll;
		block.y = rect->y + 8;
		block.width = cell;
		block.height = rect->height - 16;
		if (field->length == 0 &&
		    preedit == NULL &&
		    placeholder != NULL)
			keiui_caret_block_draw(style, &block, placeholder, strlen(placeholder), rect->x + FIELD_SIDE, baseline, FIELD_TEXT, theme->accent, theme->panel);
		else
			keiui_caret_block_draw(style, &block, shown, length, rect->x + FIELD_SIDE - field->scroll, baseline, FIELD_TEXT, theme->accent, theme->panel);
	}

	/* The bar, while it has the keyboard and the input method does not hide it (in the composed text's ink over its ground). */
	bar = theme->accent;
	if (preedit != NULL && !range.bare)
		bar = colors->ink;

	/* Draws it. */
	if (caret_shown && cell == 0)
		kl_canvas_line(style->canvas, (float)(rect->x + FIELD_SIDE + caret_x - field->scroll) + 0.75f, (float)rect->y + 8.0f, (float)(rect->x + FIELD_SIDE + caret_x - field->scroll) + 0.75f, (float)(rect->y + rect->height) - 8.0f, 1.5f, bar);

	/* The text's clip ends. */
	kl_canvas_clip_pop(style->canvas);

	/*
	 * With the keyboard, a field that is not plain takes an input method's
	 * text at its caret (kl_ui_text_wanted), and a secret one is told apart
	 * (kl_ui_text_secret).
	 */
	if (focused && !field->plain) {
		caret.x = rect->x + FIELD_SIDE + caret_x - field->scroll;
		caret.y = rect->y + 8;
		caret.width = 2;
		caret.height = rect->height - 16;

		/* Its text without the composed one, for the input method (a secret one's is not kept). */
		keiui_ui_text_caret(ui, &caret, field->secret, field->text, field->caret, field->anchor);
	}

	/* The fingers' selection's copy of the field, drawn in this frame. */
	field_select_drawn(ui, style, id, rect, field, shown, length);

	/* Reports what happened. */
	return changes;
}

/* Tells whether a field takes a key: its characters, its editing keys, Enter and Esc (with Control, A and the editing commands). */
static int
field_wants(
	uint32_t code,
	unsigned modifiers)
{
	uint32_t character;
	unsigned command;

	/* Control's keys are A (select all) and the editing commands (ws177-p013); Alt and Super are commands. */
	if ((modifiers & (KL_MOD_ALT | KL_MOD_SUPER)) != 0U)
		return 0;
	if ((modifiers & KL_MOD_CTRL) != 0U) {
		if (code == 30U)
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
	return 0;
}

/* Carries out one key in a field; reports what happened (KL_FIELD_* bits). */
static unsigned
field_key(
	struct kl_field *field,
	uint32_t code,
	unsigned modifiers)
{
	uint32_t character;
	unsigned shift;
	size_t room;
	size_t at;

	/* Shift keeps the other end of the selection where it is. */
	shift = modifiers & KL_MOD_SHIFT;

	/* The keys that move, erase, submit and cancel. */
	switch (code) {
	case KL_KEY_LEFT:
		at = field_prev(field, field->caret);
		if (field->caret != field->anchor && shift == 0U && field->anchor < field->caret)
			at = field->anchor;
		field->caret = at;
		if (shift == 0U)
			field->anchor = at;
		return 0;
	case KL_KEY_RIGHT:
		at = field_next(field, field->caret);
		if (field->caret != field->anchor && shift == 0U && field->anchor > field->caret)
			at = field->anchor;
		field->caret = at;
		if (shift == 0U)
			field->anchor = at;
		return 0;
	case KL_KEY_HOME:
		field->caret = 0;
		if (shift == 0U)
			field->anchor = 0;
		return 0;
	case KL_KEY_END:
		field->caret = field->length;
		if (shift == 0U)
			field->anchor = field->length;
		return 0;
	case KL_KEY_BACKSPACE:
		if (field->caret == field->anchor)
			field->anchor = field_prev(field, field->caret);
		field_erase(field);
		return KL_FIELD_CHANGED;
	case KL_KEY_DELETE:
		if (field->caret == field->anchor)
			field->anchor = field_next(field, field->caret);
		field_erase(field);
		return KL_FIELD_CHANGED;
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
		field->anchor = 0;
		field->caret = field->length;
		return 0;
	}

	/* A character replaces the selection (a field at its limit takes no more). */
	character = kl_key_character(code, modifiers);
	if (character == 0U)
		return 0;
	field_erase(field);
	room = field_room(field);
	if (field->length + 1U > room)
		return KL_FIELD_CHANGED;
	memmove(field->text + field->caret + 1U, field->text + field->caret, field->length - field->caret + 1U);
	field->text[field->caret] = (char)character;
	field->length++;
	field->caret++;
	field->anchor = field->caret;

	/* Succeeded: the text changed. */
	return KL_FIELD_CHANGED;
}

/*
 * Gives the width of the block that covers the next character in kana input,
 * or 0 where the caret stays a bar.  shown is the field's text as shown and
 * caret_x the caret's place in it; no composed text is in it.
 */
static int
field_caret_block(
	struct kl_ui *ui,
	const struct kl_style *style,
	const struct kl_field *field,
	const char *preedit,
	const char *shown,
	size_t length,
	size_t caret_offset,
	int caret_x)
{
	size_t next;
	int kana;
	int cell;

	/* A field that takes no input method keeps its bar. */
	if (field->secret || field->plain)
		return 0;

	/* So does a selection, unless a text is composed (it takes the selection's place then). */
	if (preedit == NULL && field->caret != field->anchor)
		return 0;

	/* Only kana input shows a block. */
	kana = keiui_ui_kana(ui);
	if (!kana)
		return 0;

	/* At the end of the text shown, and in an empty field, one full-width character. */
	if (caret_offset >= length)
		return (int)FIELD_TEXT;

	/* Else the next character's width in the text shown (with the composed one); one of none (a combining mark) keeps the bar. */
	next = caret_offset + 1U;
	while (next < length && ((unsigned char)shown[next] & 0xc0U) == 0x80U)
		next++;

	/* Its width, from the caret to the character after it. */
	cell = kl_text_width(style->text, shown, next, FIELD_TEXT, 0) - caret_x;
	if (cell < 1)
		return 0;

	/* Reports the block's width. */
	return cell;
}

/* Erases the selection (nothing when the caret and the anchor meet). */
static void
field_erase(
	struct kl_field *field)
{
	size_t start;
	size_t end;

	/* The selection's ends in order. */
	start = field->anchor;
	end = field->caret;
	if (start > end) {
		start = field->caret;
		end = field->anchor;
	}

	/* The bytes after it close up. */
	memmove(field->text + start, field->text + end, field->length - end + 1U);
	field->length -= end - start;
	field->caret = start;
	field->anchor = start;
}

/* Reports the start of the character before an offset. */
static size_t
field_prev(
	const struct kl_field *field,
	size_t at)
{
	/* Nothing before the start. */
	if (at == 0U)
		return 0U;

	/* Back over the continuation bytes. */
	at--;
	while (at > 0U && ((unsigned char)field->text[at] & 0xc0U) == 0x80U)
		at--;

	/* Reports the character's start. */
	return at;
}

/* Reports the offset after the character at an offset. */
static size_t
field_next(
	const struct kl_field *field,
	size_t at)
{
	/* Nothing after the end. */
	if (at >= field->length)
		return field->length;

	/* On over the continuation bytes. */
	at++;
	while (at < field->length && ((unsigned char)field->text[at] & 0xc0U) == 0x80U)
		at++;

	/* Reports the next character's start. */
	return at;
}

/*
 * Writes the text as shown (a dot for each character of a secret field)
 * into out (when not NULL), up to the byte offset through of the text, and
 * reports the length shown up to there.
 */
static size_t
field_shown(
	const struct kl_field *field,
	char *out,
	size_t size,
	size_t through)
{
	size_t length;
	size_t at;

	/* A plain field shows its bytes. */
	if (!field->secret) {
		if (out != NULL) {
			memcpy(out, field->text, field->length + 1U);
			return field->length;
		}

		/* Without an output: the offset itself. */
		return through;
	}

	/* A secret one a dot for each character up to the offset. */
	length = 0;
	at = 0;
	while (at < through && at < field->length) {
		at = field_next(field, at);
		if (out != NULL && length + sizeof(FIELD_DOT) < size)
			memcpy(out + length, FIELD_DOT, sizeof(FIELD_DOT));
		length += sizeof(FIELD_DOT) - 1U;
	}

	/* Reports the shown length. */
	return length;
}

/* Reports the byte offset of the character boundary nearest a place (pixels from the text's start). */
static size_t
field_at(
	const struct kl_style *style,
	const struct kl_field *field,
	int x)
{
	char shown[KL_FIELD_MAX * 3U];
	size_t best;
	size_t at;
	int width;
	int distance;
	int nearest;

	/* The text as shown. */
	(void)field_shown(field, shown, sizeof(shown), field->length);

	/* Each boundary, the nearest one kept. */
	best = 0;
	nearest = -1;
	at = 0;
	for (;;) {
		width = kl_text_width(style->text, shown, field_shown(field, NULL, 0U, at), FIELD_TEXT, 0);
		distance = width - x;
		if (distance < 0)
			distance = -distance;
		if (nearest < 0 || distance < nearest) {
			nearest = distance;
			best = at;
		}

		/* Stops at the end, else the next character. */
		if (at >= field->length)
			break;
		at = field_next(field, at);
	}

	/* Reports the nearest boundary. */
	return best;
}

/*
 * Takes one input in a field: an editing command of the window's input
 * (field_edit), or a key, a text or a deletion, each change recorded in
 * the history.  A secret field has no history, as that would keep its text
 * after the field is emptied.  Reports what happened (KL_FIELD_* bits).
 */
static unsigned
field_take(
	struct kl_ui *ui,
	uint32_t id,
	struct kl_field *field,
	const struct keiui_input *input)
{
	char before[KL_FIELD_MAX];
	size_t before_length;
	size_t caret;
	size_t anchor;
	unsigned command;
	unsigned changes;

	/* An editing command (ws177-p013). */
	command = KEIUI_EDIT_NONE;
	if (input->kind == KEIUI_INPUT_KEY)
		command = keiui_edit_command(input->code, input->modifiers);
	if (command != KEIUI_EDIT_NONE) {
		changes = field_edit(ui, id, field, command, input->modifiers);
		return changes;
	}

	/* A secret field's text is copied nowhere. */
	if (field->secret) {
		changes = field_input(field, input);
		return changes;
	}

	/* The text before the input, for the history. */
	memcpy(before, field->text, field->length + 1U);
	before_length = field->length;
	caret = field->caret;
	anchor = field->anchor;

	/* The input; a change goes in the history. */
	changes = field_input(field, input);
	if ((changes & KL_FIELD_CHANGED) != 0U)
		keiui_edit_record(ui, id, before, before_length, caret, anchor, field->text, field->length);

	/* Reports what the input did. */
	return changes;
}

/*
 * Carries out an editing command in a field (ws177-p013): undo and redo
 * through the history, copy, cut and paste through the window's
 * clipboard, a word left or right.  Reports what happened (KL_FIELD_*
 * bits).
 */
static unsigned
field_edit(
	struct kl_ui *ui,
	uint32_t id,
	struct kl_field *field,
	unsigned command,
	unsigned modifiers)
{
	char before[KL_FIELD_MAX];
	char pasted[KL_FIELD_MAX];
	size_t before_length;
	size_t caret;
	size_t anchor;
	size_t start;
	size_t end;
	size_t length;
	int forward;
	int redo;
	int done;

	/* The selection's ends in order. */
	start = field->anchor;
	end = field->caret;
	if (start > end) {
		start = field->caret;
		end = field->anchor;
	}

	/* What the field had, for the history of a cut or a paste; a secret field has none. */
	before_length = 0U;
	if (!field->secret) {
		memcpy(before, field->text, field->length + 1U);
		before_length = field->length;
	}
	caret = field->caret;
	anchor = field->anchor;

	/* Each command. */
	switch (command) {
	case KEIUI_EDIT_UNDO:
	case KEIUI_EDIT_REDO:
		/* The history's change, within the field's room; a secret field has no history. */
		if (field->secret)
			return 0;
		redo = 0;
		if (command == KEIUI_EDIT_REDO)
			redo = 1;
		done = keiui_edit_undo(ui, id, redo, field->text, &field->length, field_room(field) + 1U, &field->caret, &field->anchor);
		if (!done)
			return 0;
		return KL_FIELD_CHANGED;
	case KEIUI_EDIT_COPY:
		/* The selection, never a secret field's. */
		if (!field->secret && end > start)
			keiui_edit_copy(ui, field->text + start, end - start);
		return 0;
	case KEIUI_EDIT_CUT:
		/* The selection copied and erased, never a secret field's. */
		if (field->secret || end == start)
			return 0;
		keiui_edit_copy(ui, field->text + start, end - start);
		field_erase(field);
		break;
	case KEIUI_EDIT_PASTE:
		/* The clipboard's text in place of the selection, as much as fits. */
		length = keiui_edit_paste(ui, pasted, sizeof(pasted));
		if (length == 0U)
			return 0;
		field_insert(field, pasted);
		break;
	case KEIUI_EDIT_WORD_LEFT:
	case KEIUI_EDIT_WORD_RIGHT:
		/* The caret to the word's start or end; Shift keeps the selection's other end. */
		forward = 0;
		if (command == KEIUI_EDIT_WORD_RIGHT)
			forward = 1;
		field->caret = keiui_edit_word(field->text, field->length, field->caret, forward);
		if ((modifiers & KL_MOD_SHIFT) == 0U)
			field->anchor = field->caret;
		return 0;
	default:
		return 0;
	}

	/* A cut or a paste goes in the history, never a secret field's. */
	if (!field->secret)
		keiui_edit_record(ui, id, before, before_length, caret, anchor, field->text, field->length);

	/* Succeeded: the text changed. */
	return KL_FIELD_CHANGED;
}

/* Carries out one input in a field: a key, a text to commit, or bytes to delete; reports what happened (KL_FIELD_* bits). */
static unsigned
field_input(
	struct kl_field *field,
	const struct keiui_input *input)
{
	unsigned changes;

	/* Each kind of input. */
	switch (input->kind) {
	case KEIUI_INPUT_KEY:
		changes = field_key(field, input->code, input->modifiers);
		break;
	case KEIUI_INPUT_COMMIT:
		field_insert(field, input->text);
		changes = KL_FIELD_CHANGED;
		break;
	case KEIUI_INPUT_DELETE:
		field_delete_around(field, (size_t)input->before, (size_t)input->after);
		changes = KL_FIELD_CHANGED;
		break;
	default:
		changes = 0;
		break;
	}

	/* Reports what the input did. */
	return changes;
}

/* Puts a text an input method committed in place of the selection, as much of it as the field has room for. */
static void
field_insert(
	struct kl_field *field,
	const char *text)
{
	char clean[KL_WINDOW_TEXT_MAX];
	size_t length;
	size_t room;
	size_t at;
	unsigned char byte;

	/* The text without control characters, which a one-line field does not hold. */
	length = 0;
	for (at = 0; text[at] != '\0' && length + 1U < sizeof(clean); at++) {
		byte = (unsigned char)text[at];
		if (byte < 0x20U || byte == 0x7fU)
			continue;
		clean[length] = (char)byte;
		length++;
	}

	/* Null-terminates the cleaned string. */
	clean[length] = '\0';

	/* The selection goes first. */
	field_erase(field);

	/* As much of the text as the limit has room for, cut at a character's start. */
	room = field_room(field) - field->length;
	if (length > room)
		length = field_boundary(clean, room);

	/* The bytes after the caret move on, and the text goes in before them; the caret follows it. */
	memmove(field->text + field->caret + length, field->text + field->caret, field->length - field->caret + 1U);
	memcpy(field->text + field->caret, clean, length);
	field->length += length;
	field->caret += length;
	field->anchor = field->caret;
}

/* Deletes bytes before and after the selection (whole characters), as an input method asks; the selection stays. */
static void
field_delete_around(
	struct kl_field *field,
	size_t before,
	size_t after)
{
	size_t start;
	size_t end;
	size_t low;
	size_t high;

	/* The selection's ends in order: the bytes are counted out from them. */
	start = field->anchor;
	end = field->caret;
	if (start > end) {
		start = field->caret;
		end = field->anchor;
	}

	/* The first byte deleted before it, back to a character's start. */
	low = 0;
	if (before < start)
		low = start - before;
	while (low > 0U && ((unsigned char)field->text[low] & 0xc0U) == 0x80U)
		low--;

	/* The first byte kept after it, on to a character's start. */
	high = field->length;
	if (after < field->length - end)
		high = end + after;
	while (high < field->length && ((unsigned char)field->text[high] & 0xc0U) == 0x80U)
		high++;

	/* The bytes after the selection close up first, then those before it. */
	memmove(field->text + end, field->text + high, field->length - high + 1U);
	field->length -= high - end;
	memmove(field->text + low, field->text + start, field->length - start + 1U);
	field->length -= start - low;

	/* The selection moves back by what went before it. */
	field->caret -= start - low;
	field->anchor -= start - low;
}

/* Gives the most bytes a field's text may hold: its limit, or its room when it has none. */
static size_t
field_room(
	const struct kl_field *field)
{
	/* No limit, or one past the room: the room. */
	if (field->limit == 0U)
		return sizeof(field->text) - 1U;
	if (field->limit > sizeof(field->text) - 1U)
		return sizeof(field->text) - 1U;

	/* Succeeded: the limit. */
	return field->limit;
}

/* Gives the start of the character at or before a byte offset of a text: where it may be cut. */
static size_t
field_boundary(
	const char *text,
	size_t at)
{
	/* Back over the continuation bytes. */
	while (at > 0U && ((unsigned char)text[at] & 0xc0U) == 0x80U)
		at--;

	/* Succeeded: a character's start. */
	return at;
}

/*
 * Carries out a click or a tap on a field: the caret at the point (a
 * double click: the whole text), or for a finger (ws190-p002) the word
 * there with the fingers' selection on a double tap, the bar shown or
 * hidden by a tap within the selection, and the selection's end by a tap
 * elsewhere or a click.
 */
static void
field_select_click(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	struct kl_field *field,
	unsigned state)
{
	struct keiui_select *select;
	double pointer_x;
	double pointer_y;
	double x;
	size_t position;
	size_t start;
	size_t end;
	int owned;
	int enabled;

	/* Where the click is in the text. */
	kl_ui_pointer(ui, &pointer_x, &pointer_y);
	position = field_at(style, field, (int)pointer_x - rect->x - FIELD_SIDE + field->scroll);
	select = keiui_ui_select(ui);
	owned = keiui_ui_select_owned(ui, id, 0U);
	enabled = keiui_ui_select_enabled(ui);

	/* A finger's double tap: the word there, in the fingers' selection. */
	if ((state & KL_HIT_TOUCHED) != 0U &&
	    (state & KL_HIT_DOUBLE) != 0U &&
	    enabled) {
		select->field = *field;
		select->style = *style;
		select->rect = *rect;
		keiui_ui_select_begin(ui, id, 0U, KEIUI_SELECT_FIELD, &field_view, field, &keiui_text_bar_calls);
		x = pointer_x - (double)(rect->x + FIELD_SIDE) + (double)field->scroll;
		kl_text_touch_tap(&select->touch, x, pointer_y - (double)rect->y, 1);
		(void)kl_text_touch_take(&select->touch);
		field->anchor = select->touch.anchor;
		field->caret = select->touch.caret;
		return;
	}

	/* The selection's ends in order. */
	start = field->anchor;
	end = field->caret;
	if (start > end) {
		start = field->caret;
		end = field->anchor;
	}

	/* A finger's tap within the fingers' selection shows or hides the bar. */
	if ((state & KL_HIT_TOUCHED) != 0U &&
	    owned &&
	    start != end &&
	    position >= start &&
	    position <= end) {
		kl_text_touch_toggle_bar(&select->touch);
		return;
	}

	/* Anything else ends the fingers' selection and puts the caret at the point (twice: the whole text). */
	if (owned)
		keiui_ui_select_end(ui);
	field->caret = position;
	field->anchor = position;
	if ((state & KL_HIT_DOUBLE) != 0U) {
		field->anchor = 0;
		field->caret = field->length;
	}
}

/*
 * Follows a finger's long press on the field: on text it selects the word
 * and shows the editing bar; on an empty area it puts the caret there and
 * shows the bar with Paste.
 */
static void
field_select_long_press(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	struct kl_field *field,
	double lx,
	double ly)
{
	struct keiui_select *select;
	unsigned changes;
	double x;

	if (!keiui_ui_select_enabled(ui))
		return;
	select = keiui_ui_select(ui);
	select->field = *field;
	select->style = *style;
	select->rect = *rect;
	keiui_ui_select_begin(ui, id, 0U, KEIUI_SELECT_FIELD, &field_view, field, &keiui_text_bar_calls);
	x = lx - (double)(rect->x + FIELD_SIDE) + (double)field->scroll;
	keiui_text_touch_long_press(&select->touch, x, ly - (double)rect->y, lx, ly);
	changes = kl_text_touch_take(&select->touch);
	field->anchor = select->touch.anchor;
	field->caret = select->touch.caret;
	if ((changes & KL_TEXT_TOUCH_MENU) != 0U) {
		kl_text_touch_select(&select->touch, field->caret, field->caret);
		(void)kl_text_touch_take(&select->touch);
	}
}

/*
 * Follows an input the field took with the fingers' selection
 * (ws190-p002): the bar's Copy hides the bar, its Select All selects the
 * whole text with handles and the bar, and its Cut and Paste, and any key
 * or text of the keyboard's, end the selection.
 */
static void
field_select_after(
	struct kl_ui *ui,
	uint32_t id,
	struct kl_field *field,
	const struct keiui_input *input)
{
	struct keiui_select *select;
	int owned;

	/* Only a field in the fingers' selection. */
	owned = keiui_ui_select_owned(ui, id, 0U);
	if (!owned)
		return;

	/* The keyboard's input ends it. */
	select = keiui_ui_select(ui);
	if (!input->from_bar) {
		keiui_ui_select_end(ui);
		return;
	}

	/* Copy keeps the selection; the bar goes. */
	if (input->code == 46U) {
		kl_text_touch_hide_bar(&select->touch);
		return;
	}

	/* Select All: the whole text, as the fingers' selection. */
	if (input->code == 30U) {
		kl_text_touch_select(&select->touch, 0, field->length);
		(void)kl_text_touch_take(&select->touch);
		field->anchor = 0;
		field->caret = field->length;
		return;
	}

	/* Cut and Paste end it at the caret. */
	keiui_ui_select_end(ui);
}

/*
 * Brings the fingers' selection to the field before it is drawn: a text
 * the program set (other than the copy kept) or another field ends it;
 * otherwise the selection's ends the fingers moved become the field's,
 * and while a finger drags a handle the field shows the selection's scroll.
 * Reports whether a finger holds the field's scroll.
 */
static int
field_select_check(
	struct kl_ui *ui,
	uint32_t id,
	struct kl_field *field)
{
	struct keiui_select *select;
	int owned;
	int same;
	int difference;

	/* Only a field in the fingers' selection. */
	owned = keiui_ui_select_owned(ui, id, 0U);
	if (!owned)
		return 0;

	/* Whether it is the field the copy was made of, with the same text. */
	select = keiui_ui_select(ui);
	same = 0;
	if (select->widget == field && select->field.length == field->length && select->field.secret == field->secret) {
		difference = memcmp(select->field.text, field->text, field->length);
		if (difference == 0)
			same = 1;
	}

	/* Another widget under the id, or a text the program set: the selection ends. */
	if (!same) {
		keiui_ui_select_end(ui);
		return 0;
	}

	/* The ends the fingers moved, within the text. */
	if (select->touch.anchor > field->length)
		select->touch.anchor = field->length;
	if (select->touch.caret > field->length)
		select->touch.caret = field->length;
	field->anchor = select->touch.anchor;
	field->caret = select->touch.caret;
	(void)kl_text_touch_take(&select->touch);

	/* No finger on a handle: the field keeps its own scroll. */
	if (!select->touch.selecting)
		return 0;

	/* Succeeded: the finger's scroll is the field's. */
	field->scroll = (int)select->scroll.x;
	return 1;
}

/*
 * Gives the fingers' selection the field as it was drawn (ws190-p002): its
 * copy, its rectangle and text box, its style and the scroll its content
 * is shown at, so that the handles and the bar are placed and its view
 * answers from it until the next frame.
 */
static void
field_select_drawn(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	const struct kl_field *field,
	const char *shown,
	size_t length)
{
	struct keiui_select *select;
	struct kl_rect box;
	int owned;
	int content;

	/* Only a field in the fingers' selection. */
	owned = keiui_ui_select_owned(ui, id, 0U);
	if (!owned)
		return;

	/* The copy, and where the text is. */
	select = keiui_ui_select(ui);
	select->field = *field;
	box.x = rect->x + FIELD_SIDE;
	box.y = rect->y;
	box.width = rect->width - 2 * FIELD_SIDE;
	box.height = rect->height;
	keiui_ui_select_drawn(ui, rect, &box, style);

	/* The content's scroll across: the whole text's width in the box's, at the field's scroll unless a finger holds it. */
	content = kl_text_width(style->text, shown, length, FIELD_TEXT, 0) + 2;
	kl_scroll_set_size(&select->scroll, (double)content, (double)box.height, (double)box.width, (double)box.height);
	if (!select->touch.selecting)
		kl_scroll_move_to(&select->scroll, (double)field->scroll, 0.0, 0, keiui_ui_now(ui));
}

/* Reports the text position nearest a point of the field's copy (pixels across from the text's start). */
static size_t
field_view_position(
	void *data,
	double x,
	double y)
{
	struct keiui_select *select;
	size_t position;

	/* The field is one line. */
	(void)y;

	/* The nearest boundary in the copy. */
	select = data;
	position = field_at(&select->style, &select->field, (int)x);

	/* Reports the boundary. */
	return position;
}

/* Gives the caret's rectangle at a position of the field's copy (from the text's start and the field's top). */
static void
field_view_caret(
	void *data,
	size_t position,
	struct kl_rect *rect)
{
	struct keiui_select *select;
	char shown[KL_FIELD_MAX * 3U];
	size_t offset;

	/* The text as shown, and the position's place in it. */
	select = data;
	(void)field_shown(&select->field, shown, sizeof(shown), select->field.length);
	offset = field_shown(&select->field, NULL, 0U, position);

	/* The caret's line, as the field draws it. */
	rect->x = kl_text_width(select->style.text, shown, offset, FIELD_TEXT, 0);
	rect->y = 8;
	rect->width = 2;
	rect->height = select->rect.height - 16;
}

/* Gives the word around a position of the field's copy: the whole text of a secret field. */
static void
field_view_word(
	void *data,
	size_t position,
	size_t *start,
	size_t *end)
{
	struct keiui_select *select;

	/* A secret field's characters show no words. */
	select = data;
	if (select->field.secret) {
		*start = 0;
		*end = select->field.length;
		return;
	}

	/* The word of the text. */
	keiui_select_word(select->field.text, select->field.length, position, start, end);
}
