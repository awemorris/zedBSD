/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing of the dialog that confirms who the person is and takes their
 * new PIN (confirm-ask.h): the card in the lock screen's look, with the
 * title, what is changed, the person's picture and name, the field and its
 * arrow, the message, the keypad, the ways to confirm and Cancel, at the
 * places confirm-ask.c laid out.
 *
 * Nothing is measured into a place here, so that what a person presses and
 * what they see cannot differ: a part is drawn in its rectangle, and a part
 * whose rectangle is empty is not drawn.  What was typed is shown as dots
 * alone; none of its bytes reaches the text drawing.
 *
 * The colors are the light look's; the dark appearance turns them over as
 * it does for the login screen and the administrator's dialog (glass.c),
 * and only the picture and the white on the arrow are kept as they are.
 * Everything fades in with the card as it opens.
 */

#include "kwl.h"
#include "confirm-ask.h"
#include "glass.h"
#include "lock-keypad-draw.h"
#include "text-wrap.h"

#include <keiland/keiland.h>

#include <math.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The card's rounded corner, and how much of its own color it has over the frosted glass. */
#define DRAW_CARD_RADIUS	22.0f
#define DRAW_CARD_WHITE		0.80f
#define DRAW_CARD_EDGE		0.70f

/* The height of a line of words, and the most lines of what is changed or waited for. */
#define DRAW_LINE_STEP		20
#define DRAW_LINES		3U

/* The person's picture, the gap to the name, and the room the name's characters are kept in. */
#define DRAW_AVATAR		40
#define DRAW_AVATAR_GAP		10
#define DRAW_NAME_BYTES		128U

/* The dots of what was typed: a dot's side and the step between them, and the room left at each side of the field. */
#define DRAW_DOT		10
#define DRAW_DOT_STEP		16
#define DRAW_FIELD_SIDE		16

/* The message's lines, and the height of one. */
#define DRAW_MESSAGE_LINES	2U
#define DRAW_MESSAGE_STEP	19

/* The ring around what the keys are on. */
#define DRAW_RING		3

/* The turning mark of a step that waits: its dots, their size, the ring's radius and the time of a turn. */
#define DRAW_SPINNER_DOTS	8U
#define DRAW_SPINNER_DOT	5.0f
#define DRAW_SPINNER_RADIUS	10.0f
#define DRAW_SPINNER_MS		1200U

/* The space between the turning mark and the words under it. */
#define DRAW_SPINNER_GAP	8

/* One line of a text broken to a width: where it starts in the text and how many bytes it has. */
struct draw_line {
	const char *start;
	size_t length;
};

/* The words' dark ink, the faint one of what is secondary, of an empty field's hint, and the warning's. */
static const float draw_ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
static const float draw_faint[4] = { 0.10f, 0.14f, 0.22f, 0.62f };
static const float draw_hint[4] = { 0.10f, 0.14f, 0.22f, 0.45f };
static const float draw_warning[4] = { 0.72f, 0.12f, 0.10f, 1.0f };

/* White, the blue of the picture, and the arrow's blue and its blue under the pointer. */
static const float draw_white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
static const float draw_avatar[4] = { 0.26f, 0.48f, 0.86f, 1.0f };
static const float draw_blue[4] = { 0.20f, 0.44f, 0.86f, 1.0f };
static const float draw_blue_lit[4] = { 0.28f, 0.54f, 0.95f, 1.0f };

/*
 * The name the card shows for the person, read from the account while the
 * card opens and kept while it shows; empty before the first card.
 */
static char draw_name[DRAW_NAME_BYTES];

static int draw_is_empty(const int32_t *rect);
static void draw_fade(const float *color, float opacity, float *faded);
static void draw_solid(struct kwl_server *server, struct kwl_list *command, float x, float y, float width, float height, float radius, const float *color, float opacity);
static void draw_face(struct kwl_server *server, struct kwl_list *command, const int32_t *rect, float radius, const float *color, float opacity);
static void draw_centred(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t centre, int32_t baseline, const char *text, int32_t limit, const float *color, float opacity);
static unsigned draw_break(struct kwl_server *server, enum glass_size size, const char *text, int32_t width, unsigned most, struct draw_line *lines);
static void draw_broken_line(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t centre, int32_t baseline, const struct draw_line *line, int32_t limit, const float *color, float opacity);
static void draw_ring(struct kwl_server *server, struct kwl_list *command, const int32_t *rect, float opacity);
static void draw_card(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view);
static void draw_title(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view, const char *title);
static void draw_change(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view, const char *text);
static const char *draw_person_name(float opened);
static void draw_person(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view);
static void draw_field(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view, const char *hint);
static void draw_enter(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view);
static void draw_message(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view);
static void draw_spinner(struct kwl_server *server, struct kwl_list *command, float centre_x, float centre_y, float opacity);
static void draw_waiting(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view, const char *text);
static void draw_ways(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view);
static void draw_cancel(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view);

/*
 * Draws the card of the view's step in the view's places.
 */
void
kwl_confirm_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	struct kwl_confirm_texts texts;

	/* The words of the step. */
	kwl_confirm_form_texts(view->form, &texts);

	/* The card, what it asks for and who is asked. */
	draw_card(server, command, view);
	draw_title(server, command, view, texts.title);
	draw_change(server, command, view, texts.line);
	draw_person(server, command, view);

	/* A step that waits says so where the field and the keypad would be; any other takes what is typed. */
	if (texts.waiting[0] != '\0') {
		draw_waiting(server, command, view, texts.waiting);
	} else {
		draw_field(server, command, view, texts.hint);
		draw_enter(server, command, view);
		draw_message(server, command, view);

		/* The keypad under or beside it, when the step shows one. */
		if (view->layout.key_count != 0U)
			kwl_keypad_draw(server, command, view->keypad, view->layout.keys, view->layout.key_count, view->opened);
	}

	/* The ways to confirm, and Cancel. */
	draw_ways(server, command, view);
	draw_cancel(server, command, view);
}

/* Tells whether a place is empty, so that nothing is drawn in it. */
static int
draw_is_empty(
	const int32_t *rect)
{
	/* No width or no height is no place. */
	if (rect[2] <= 0 || rect[3] <= 0)
		return 1;

	/* A place. */
	return 0;
}

/* Gives a color faded to opacity. */
static void
draw_fade(
	const float *color,
	float opacity,
	float *faded)
{
	/* The same color, its alpha scaled. */
	faded[0] = color[0];
	faded[1] = color[1];
	faded[2] = color[2];
	faded[3] = color[3] * opacity;
}

/* Draws a rounded face of one color, faded to opacity. */
static void
draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color,
	float opacity)
{
	float faded[4];

	/* The face in the faded color. */
	draw_fade(color, opacity, faded);
	glass_draw_solid(server, command, x, y, width, height, radius, faded);
}

/* Draws a rounded face over a rectangle of the card, faded to opacity. */
static void
draw_face(
	struct kwl_server *server,
	struct kwl_list *command,
	const int32_t *rect,
	float radius,
	const float *color,
	float opacity)
{
	/* The face over the whole rectangle. */
	draw_solid(server, command, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3], radius, color, opacity);
}

/* Draws a line of words centred on a point of its baseline, faded to opacity, cut where it is wider than limit. */
static void
draw_centred(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t centre,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color,
	float opacity)
{
	float faded[4];

	/* The line in the faded color. */
	draw_fade(color, opacity, faded);
	glass_draw_text_centred(server, command, size, centre, baseline, text, limit, faded);
}

/*
 * Breaks a text into at most most lines of width pixels, a "\n" ending one,
 * as confirm-ask.c counts them for the card's height.  Gives how many lines
 * there are.
 */
static unsigned
draw_break(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	int32_t width,
	unsigned most,
	struct draw_line *lines)
{
	char segment[KWL_TEXT_WRAP_BYTES];
	size_t start[DRAW_LINES];
	size_t length[DRAW_LINES];
	const char *end;
	size_t bytes;
	unsigned count;
	unsigned found;
	unsigned i;

	/* Each part between the ends of lines wraps by itself, up to the most lines. */
	count = 0U;
	while (text != NULL && count < most) {
		end = strchr(text, '\n');
		if (end != NULL)
			bytes = (size_t)(end - text);
		else
			bytes = strlen(text);
		if (bytes > sizeof(segment) - 1U)
			bytes = sizeof(segment) - 1U;

		/* The part alone, broken to the width. */
		memcpy(segment, text, bytes);
		segment[bytes] = '\0';
		found = kwl_text_wrap(server, size, segment, width, most - count, start, length);
		for (i = 0U; i < found; i++) {
			lines[count].start = text + start[i];
			lines[count].length = length[i];
			count++;
		}

		/* The next part, if any. */
		if (end != NULL)
			text = end + 1;
		else
			text = NULL;
	}

	/* How many lines there are. */
	return count;
}

/* Draws one line of a broken text, centred. */
static void
draw_broken_line(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t centre,
	int32_t baseline,
	const struct draw_line *line,
	int32_t limit,
	const float *color,
	float opacity)
{
	char words[KWL_TEXT_WRAP_BYTES];
	size_t bytes;

	/* The line's words alone, ended. */
	bytes = line->length;
	if (bytes > sizeof(words) - 1U)
		bytes = sizeof(words) - 1U;
	memcpy(words, line->start, bytes);
	words[bytes] = '\0';

	/* Drawn in the middle. */
	draw_centred(server, command, size, centre, baseline, words, limit, color, opacity);
}

/* Draws the ring around the part the keys are on: an outline just outside its rectangle. */
static void
draw_ring(
	struct kwl_server *server,
	struct kwl_list *command,
	const int32_t *rect,
	float opacity)
{
	struct glass_shape shape;

	/* An outline of the part's shape, a little larger than it. */
	glass_shape_init(&shape, (float)(rect[0] - DRAW_RING), (float)(rect[1] - DRAW_RING), (float)(rect[2] + 2 * DRAW_RING), (float)(rect[3] + 2 * DRAW_RING));
	shape.mode = MODE_RING;
	shape.radius = (float)(rect[3] + 2 * DRAW_RING) / 2.0f;
	shape.soft = (float)DRAW_RING;
	draw_fade(draw_ink, opacity, shape.color);
	glass_shape_draw(server, command, &shape);
}

/* Draws the card's frosted glass, fading in as it opens. */
static void
draw_card(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	const int32_t *card;
	struct glass_shape shape;
	int empty;

	/* Without a card there is nothing to stand on. */
	card = view->layout.card;
	empty = draw_is_empty(card);
	if (empty)
		return;

	/* The administrator dialog's glass, with the lock screen's corner. */
	glass_shape_init(&shape, (float)card[0], (float)card[1], (float)card[2], (float)card[3]);
	shape.mode = MODE_GLASS;
	shape.radius = DRAW_CARD_RADIUS;
	shape.soft = 1.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = DRAW_CARD_WHITE;
	shape.edge = DRAW_CARD_EDGE;
	shape.opacity = view->opened;
	glass_shape_draw(server, command, &shape);
}

/* Draws the step's title, centred. */
static void
draw_title(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view,
	const char *title)
{
	const int32_t *rect;
	int empty;

	/* No title, or no place for one. */
	rect = view->layout.title;
	empty = draw_is_empty(rect);
	if (empty || title[0] == '\0')
		return;

	/* The words, in the person's language. */
	draw_centred(server, command, SIZE_SIGN, rect[0] + rect[2] / 2, rect[1] + 20, kl_tr(title), rect[2], draw_ink, view->opened);
}

/* Draws what is changed or what to type, centred, on as many lines as the card kept for it. */
static void
draw_change(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view,
	const char *text)
{
	struct draw_line lines[DRAW_LINES];
	const int32_t *rect;
	unsigned most;
	unsigned count;
	unsigned i;
	int empty;

	/* No words, or no place for them. */
	rect = view->layout.line;
	empty = draw_is_empty(rect);
	if (empty || text[0] == '\0')
		return;

	/* The lines the place has room for. */
	most = (unsigned)(rect[3] / DRAW_LINE_STEP);
	if (most > DRAW_LINES)
		most = DRAW_LINES;

	/* Each line, in the fainter ink. */
	count = draw_break(server, SIZE_BAR, kl_tr(text), rect[2], most, lines);
	for (i = 0U; i < count; i++)
		draw_broken_line(server, command, SIZE_BAR, rect[0] + rect[2] / 2, rect[1] + 15 + (int32_t)i * DRAW_LINE_STEP, &lines[i], rect[2], draw_faint, view->opened);
}

/*
 * Gives the name the person is shown by, the first part of the account's
 * full name, else the account's name; read while the card opens and kept
 * while it shows.
 */
static const char *
draw_person_name(
	float opened)
{
	struct passwd *entry;
	char *comma;

	/* The name read for the card that has opened. */
	if (draw_name[0] != '\0' && opened >= 1.0f)
		return draw_name;

	/* The person whose session this is. */
	entry = getpwuid(getuid());
	if (entry == NULL)
		return draw_name;

	/* The full name, up to its first comma, else the account's name. */
	snprintf(draw_name, sizeof(draw_name), "%s", entry->pw_name);
	if (entry->pw_gecos != NULL && entry->pw_gecos[0] != '\0' && entry->pw_gecos[0] != ',') {
		snprintf(draw_name, sizeof(draw_name), "%s", entry->pw_gecos);
		comma = strchr(draw_name, ',');
		if (comma != NULL)
			*comma = '\0';
	}

	/* The name shown. */
	return draw_name;
}

/* Draws the person: a blue circle with the first character of the name, and the name beside it, centred together. */
static void
draw_person(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	const int32_t *rect;
	const char *name;
	char letter[5];
	float ink[4];
	int32_t width;
	int32_t x;
	size_t length;
	unsigned kept;
	int empty;

	/* A low screen leaves the face and name out. */
	rect = view->layout.person;
	empty = draw_is_empty(rect);
	if (empty)
		return;

	/* The person's name. */
	name = draw_person_name(view->opened);
	if (name[0] == '\0')
		return;

	/* The first character of the name, all of its bytes, a small letter made capital. */
	length = 1U;
	while (length < sizeof(letter) - 1U && ((unsigned char)name[length] & 0xc0U) == 0x80U)
		length++;
	memcpy(letter, name, length);
	letter[length] = '\0';
	if (letter[0] >= 'a' && letter[0] <= 'z')
		letter[0] = (char)(letter[0] - 'a' + 'A');

	/* The circle and the name centred together, the name cut where the place is too narrow. */
	width = glass_text_width(server, SIZE_TITLE, name);
	if (width > rect[2] - DRAW_AVATAR - DRAW_AVATAR_GAP)
		width = rect[2] - DRAW_AVATAR - DRAW_AVATAR_GAP;
	x = rect[0] + (rect[2] - DRAW_AVATAR - DRAW_AVATAR_GAP - width) / 2;

	/* The picture's blue and white as they are, in the dark appearance too. */
	kept = kwl_accent_as_is(server);
	draw_solid(server, command, (float)x, (float)rect[1], (float)DRAW_AVATAR, (float)DRAW_AVATAR, (float)DRAW_AVATAR / 2.0f, draw_avatar, view->opened);
	draw_centred(server, command, SIZE_SIGN, x + DRAW_AVATAR / 2, rect[1] + 27, letter, DRAW_AVATAR, draw_white, view->opened);
	kwl_accent_done(server, kept);

	/* The name at its right. */
	draw_fade(draw_ink, view->opened, ink);
	glass_draw_text(server, command, SIZE_TITLE, x + DRAW_AVATAR + DRAW_AVATAR_GAP, rect[1] + 25, name, width, ink);
}

/* Draws the field: a white box with a blue rim while the keys are in it, its hint while empty, else a dot a byte typed. */
static void
draw_field(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view,
	const char *hint)
{
	static const float box[4] = { 1.0f, 1.0f, 1.0f, 0.86f };
	static const float rim[4] = { 0.26f, 0.48f, 0.86f, 0.90f };
	const int32_t *rect;
	float ink[4];
	size_t shown;
	size_t room;
	size_t i;
	float x;
	float y;
	int empty;

	/* No place, no field. */
	rect = view->layout.field;
	empty = draw_is_empty(rect);
	if (empty)
		return;

	/* The rim marks the keys' choice; the box is white. */
	if (view->form->focus == KWL_CONFIRM_FOCUS_FIELD)
		draw_solid(server, command, (float)rect[0] - 2.0f, (float)rect[1] - 2.0f, (float)rect[2] + 4.0f, (float)rect[3] + 4.0f, 12.0f, rim, view->opened);
	draw_face(server, command, rect, 10.0f, box, view->opened);

	/* The hint while nothing is typed. */
	if (view->form->typed_length == 0U && hint[0] != '\0') {
		draw_fade(draw_hint, view->opened, ink);
		glass_draw_text(server, command, SIZE_TITLE, rect[0] + DRAW_FIELD_SIDE, rect[1] + rect[3] / 2 + 6, kl_tr(hint), rect[2] - 2 * DRAW_FIELD_SIDE, ink);
	}

	/* A dot a byte typed, as many as stay inside the field. */
	shown = view->form->typed_length;
	room = 0U;
	if (rect[2] > 2 * DRAW_FIELD_SIDE)
		room = (size_t)((rect[2] - 2 * DRAW_FIELD_SIDE) / DRAW_DOT_STEP);
	if (shown > room)
		shown = room;
	y = (float)rect[1] + (float)(rect[3] - DRAW_DOT) / 2.0f;
	for (i = 0U; i < shown; i++) {
		x = (float)(rect[0] + DRAW_FIELD_SIDE) + (float)i * (float)DRAW_DOT_STEP;
		draw_solid(server, command, x, y, (float)DRAW_DOT, (float)DRAW_DOT, (float)DRAW_DOT / 2.0f, draw_ink, view->opened);
	}
}

/* Draws the arrow beside the field: faint while the field is empty, lit under the pointer or while pressed. */
static void
draw_enter(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	const int32_t *rect;
	const float *face;
	float opacity;
	unsigned kept;
	int empty;

	/* No place, no arrow. */
	rect = view->layout.enter;
	empty = draw_is_empty(rect);
	if (empty)
		return;

	/* Brighter under the pointer and while held. */
	face = draw_blue;
	if (view->hover == KWL_CONFIRM_PART_ENTER || view->pressed == KWL_CONFIRM_PART_ENTER)
		face = draw_blue_lit;

	/* Faint while there is nothing to enter. */
	opacity = view->opened;
	if (view->form->typed_length == 0U)
		opacity = view->opened * 0.45f;
	draw_face(server, command, rect, 10.0f, face, opacity);

	/* The arrow (U+2192), white on the blue in the dark appearance too. */
	kept = kwl_accent_as_is(server);
	draw_centred(server, command, SIZE_SIGN, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2 + 7, "\xe2\x86\x92", rect[2], draw_white, view->opened);
	kwl_accent_done(server, kept);
}

/* Draws what was wrong with the last try, centred under the field, on at most two lines. */
static void
draw_message(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	struct draw_line lines[DRAW_LINES];
	const int32_t *rect;
	unsigned count;
	unsigned i;
	int empty;

	/* Nothing to say, or no place to say it. */
	rect = view->layout.message;
	empty = draw_is_empty(rect);
	if (empty || view->form->message[0] == '\0')
		return;

	/* The words on their lines, in the warning's color. */
	count = draw_break(server, SIZE_BAR, kl_tr(view->form->message), rect[2], DRAW_MESSAGE_LINES, lines);
	for (i = 0U; i < count; i++)
		draw_broken_line(server, command, SIZE_BAR, rect[0] + rect[2] / 2, rect[1] + 14 + (int32_t)i * DRAW_MESSAGE_STEP, &lines[i], rect[2], draw_warning, view->opened);
}

/* Draws the turning mark: dots on a ring, the brightest moving round with the time. */
static void
draw_spinner(
	struct kwl_server *server,
	struct kwl_list *command,
	float centre_x,
	float centre_y,
	float opacity)
{
	float dot[4];
	float angle;
	float phase;
	float x;
	float y;
	unsigned i;

	/* Where the turn is now. */
	phase = (float)(kwl_milliseconds() % DRAW_SPINNER_MS) / (float)DRAW_SPINNER_MS;

	/* Each dot, fainter the further behind the bright one it is. */
	for (i = 0U; i < DRAW_SPINNER_DOTS; i++) {
		angle = 6.2831853f * (float)i / (float)DRAW_SPINNER_DOTS;
		memcpy(dot, draw_avatar, sizeof(dot));
		dot[3] = 0.25f + 0.75f * fmodf(1.0f + (float)i / (float)DRAW_SPINNER_DOTS - phase, 1.0f);
		x = centre_x + DRAW_SPINNER_RADIUS * sinf(angle) - DRAW_SPINNER_DOT / 2.0f;
		y = centre_y - DRAW_SPINNER_RADIUS * cosf(angle) - DRAW_SPINNER_DOT / 2.0f;
		draw_solid(server, command, x, y, DRAW_SPINNER_DOT, DRAW_SPINNER_DOT, DRAW_SPINNER_DOT / 2.0f, dot, opacity);
	}
}

/* Draws what is under way in the middle of the field's place, with the turning mark above it. */
static void
draw_waiting(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view,
	const char *text)
{
	struct draw_line lines[DRAW_LINES];
	const int32_t *rect;
	int32_t mark;
	int32_t height;
	int32_t top;
	unsigned count;
	unsigned i;
	int empty;

	/* No place, nothing to say. */
	rect = view->layout.field;
	empty = draw_is_empty(rect);
	if (empty)
		return;

	/* The words on their lines, and the height of the mark and the words together. */
	count = draw_break(server, SIZE_TITLE, kl_tr(text), rect[2], DRAW_LINES, lines);
	mark = (int32_t)(2.0f * DRAW_SPINNER_RADIUS + DRAW_SPINNER_DOT);
	height = mark + DRAW_SPINNER_GAP + (int32_t)count * DRAW_LINE_STEP;

	/* The two in the middle of the place. */
	top = rect[1] + (rect[3] - height) / 2;
	if (top < rect[1])
		top = rect[1];
	draw_spinner(server, command, (float)(rect[0] + rect[2] / 2), (float)top + (float)mark / 2.0f, view->opened);

	/* The words under it. */
	top += mark + DRAW_SPINNER_GAP;
	for (i = 0U; i < count; i++)
		draw_broken_line(server, command, SIZE_TITLE, rect[0] + rect[2] / 2, top + 15 + (int32_t)i * DRAW_LINE_STEP, &lines[i], rect[2], draw_ink, view->opened);
}

/* Draws the ways to confirm side by side: the chosen one lit, the one under the pointer lighter, the others' names faint. */
static void
draw_ways(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	static const float chosen[4] = { 1.0f, 1.0f, 1.0f, 0.70f };
	static const float hover[4] = { 1.0f, 1.0f, 1.0f, 0.32f };
	const int32_t *rect;
	const float *color;
	const char *name;
	unsigned bits;
	size_t i;
	int empty;

	/* Each way offered. */
	for (i = 0U; i < view->layout.way_count; i++) {
		rect = view->layout.ways[i];
		empty = draw_is_empty(rect);
		if (empty)
			continue;
		bits = view->layout.way_bits[i];

		/* The ring of the keys' choice, around the face. */
		if (view->form->focus == KWL_CONFIRM_FOCUS_WAY && view->form->way_focus == bits)
			draw_ring(server, command, rect, view->opened);

		/* Its face: lit when it is the way taken, lighter under the pointer. */
		color = draw_faint;
		if (bits == view->form->way) {
			draw_face(server, command, rect, (float)rect[3] / 2.0f, chosen, view->opened);
			color = draw_ink;
		} else if (view->hover == KWL_CONFIRM_PART_WAY && view->hover_index == bits) {
			draw_face(server, command, rect, (float)rect[3] / 2.0f, hover, view->opened);
			color = draw_ink;
		}

		/* Its name. */
		name = kwl_confirm_form_way_name(view->form, bits);
		if (name[0] != '\0')
			draw_centred(server, command, SIZE_BAR, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2 + 5, kl_tr(name), rect[2] - 2, color, view->opened);
	}
}

/* Draws Cancel as an outlined button, dimmed and not lit while the change is being made. */
static void
draw_cancel(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_confirm_view *view)
{
	static const float edge[4] = { 0.54f, 0.59f, 0.67f, 0.42f };
	static const float lit[4] = { 1.0f, 1.0f, 1.0f, 0.55f };
	const int32_t *rect;
	struct glass_shape shape;
	float opacity;
	int working;
	int empty;

	/* No place, no button. */
	rect = view->layout.cancel;
	empty = draw_is_empty(rect);
	if (empty)
		return;

	/* Once the change is under way it is not given up. */
	working = 0;
	if (view->form->step == KWL_CONFIRM_WORKING)
		working = 1;
	opacity = view->opened;
	if (working)
		opacity = view->opened * 0.45f;

	/* The ring of the keys' choice. */
	if (!working && view->form->focus == KWL_CONFIRM_FOCUS_CANCEL)
		draw_ring(server, command, rect, view->opened);

	/* A light face under the pointer and while held. */
	if (!working && (view->hover == KWL_CONFIRM_PART_CANCEL || view->pressed == KWL_CONFIRM_PART_CANCEL))
		draw_face(server, command, rect, (float)rect[3] / 2.0f, lit, opacity);

	/* The thin outline. */
	glass_shape_init(&shape, (float)rect[0], (float)rect[1], (float)rect[2], (float)rect[3]);
	shape.mode = MODE_RING;
	shape.radius = (float)rect[3] / 2.0f;
	shape.soft = 1.0f;
	draw_fade(edge, opacity, shape.color);
	glass_shape_draw(server, command, &shape);

	/* Its word. */
	draw_centred(server, command, SIZE_TITLE, rect[0] + rect[2] / 2, rect[1] + rect[3] / 2 + 5, kl_tr("Cancel"), rect[2] - 16, draw_ink, opacity);
}
