/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The popup of Settings: a card in the middle of the page with the rest of
 * the window darkened under it, which takes the pointer and the keyboard
 * while it is open.  It has a title, the step ("Step 2 of 5"), a text of a
 * few lines (a newline starts a paragraph), a one-line box of text to read or
 * copy, up to three switches or up to three fields, a line for what went
 * wrong, a small link, and the buttons Back, Cancel and the step's own.  Tab
 * gives the keyboard to a switch and Space turns it.  While the desktop works
 * it is busy: a turning ring and a line instead of the fields, the buttons
 * grey, Cancel alone pressable when the work can be cancelled.
 *
 * The popup only shows and takes input; its owner (a wizard, as the
 * Security Keys page's) decides the steps: it sets them with the
 * se_dialog_* calls and hears the buttons, Enter, Esc and the idle time
 * through its act function.  A step may name its Cancel otherwise
 * (Revert), may give that button an act of its own (Remove), and its
 * text may change while it is shown (a count of seconds); it may ask to
 * be woken at a time (se_dialog_alarm).  Its ready function says whether the step's
 * button may be pressed.  The fields' text is wiped when they are set
 * again, when the popup closes and at the window's end (se_dialog_close).
 */

#include "settings.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* The popup's controls: its fields, then Back, Cancel, the step's button and the link. */
#define DIALOG_FIELD_FIRST	9000
#define DIALOG_BACK		9010
#define DIALOG_CANCEL		9011
#define DIALOG_PRIMARY		9012
#define DIALOG_LINK		9013
#define DIALOG_SWITCH_FIRST	9020
#define DIALOG_CHOICE		9030

/* The card's widest, its margin from the page's edges, its inner margin and its corner. */
#define DIALOG_WIDTH		460
#define DIALOG_EDGE		24
#define DIALOG_PAD		24
#define DIALOG_RADIUS		14.0f

/* The text sizes: the title, the step and the small lines, and the text. */
#define DIALOG_TEXT_TITLE	18U
#define DIALOG_TEXT_SMALL	13U
#define DIALOG_TEXT_BODY	14U

/*
 * The rows: a line of the text, a field's label and its box, the busy line
 * (taller when its words wrap, up to DIALOG_BUSY_LINES lines right of the
 * ring's DIALOG_BUSY_TEXT), the error, the link and the buttons.
 */
#define DIALOG_LINE		20
#define DIALOG_BODY_LINES	40
#define DIALOG_NOTE_LINES	8
#define DIALOG_ERROR_LINES	4
#define DIALOG_PARAGRAPH	8
#define DIALOG_LABEL		22
#define DIALOG_FIELD		36
#define DIALOG_FIELD_GAP	12
#define DIALOG_BUSY		44
#define DIALOG_BUSY_TEXT	32
#define DIALOG_BUSY_LINES	3
#define DIALOG_SMALL_ROW	24
#define DIALOG_BUTTONS		32
#define DIALOG_GAP		16
#define DIALOG_STACK_GAP	8

/* The one-line box, a switch's row without and with a note, and the switch itself (widgets.c). */
#define DIALOG_SHOWN		36
#define DIALOG_SWITCH_ROW	44
#define DIALOG_SWITCH_NOTED	52
#define DIALOG_SWITCH_WIDTH	44
#define DIALOG_SWITCH_HEIGHT	24

/* The busy ring: its radius, its line, and how long a turn of its arc takes. */
#define DIALOG_RING		10.0f
#define DIALOG_RING_LINE	3.0f
#define DIALOG_RING_MS		1200U

/* How often the busy ring is drawn again, and how long the popup waits for input before its owner hears it is idle. */
#define DIALOG_FRAME_MS		80
#define DIALOG_IDLE_MS		120000U

static void dialog_copy(char *to, size_t size, const char *from);
static int dialog_text_lines(struct se_app *app, struct kl_canvas *canvas, const char *text, int x, int top, int width, unsigned pixels, int step, int most, kl_color color);
static int dialog_shown_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int dialog_switch_height(const struct se_dialog *dialog, unsigned index);
static int dialog_switches_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static void dialog_switch_tab(struct se_dialog *dialog, int backward);
static void dialog_act(struct se_app *app, unsigned action);
static unsigned dialog_buttons(const struct se_app *app, int *buttons);
static void dialog_button_step(struct se_app *app, int backward);
static void dialog_button_ring(struct se_app *app, struct kl_canvas *canvas, int button, int x, int y, int width);
static int dialog_stacked_height(struct se_app *app, int width);
static void dialog_stacked(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
static int dialog_height(struct se_app *app, int width);
static int dialog_busy_height(struct se_app *app, int width);
static void dialog_place(struct se_app *app, struct kl_rect *card);

/*
 * Opens the popup for an owner, empty: the owner then sets its first step.
 * act hears the buttons and the keys (SE_DIALOG_*); ready says whether the
 * step's button may be pressed (NULL: always).
 */
void
se_dialog_open(
	struct se_app *app,
	void (*act)(struct se_app *app, unsigned action),
	int (*ready)(const struct se_app *app))
{
	struct se_dialog *dialog;

	/* Whatever an earlier popup held goes first. */
	se_dialog_close(app);

	/* Open, its owner's, and new input now. */
	dialog = &app->dialog;
	dialog->open = 1;
	dialog->act = act;
	dialog->ready = ready;
	dialog->input_ms = app->now;
	app->dirty = 1;
}

/* Closes the popup and wipes its fields (also at the window's end). */
void
se_dialog_close(
	struct se_app *app)
{
	struct se_dialog *dialog;
	int index;

	/* The fields' text, overwritten. */
	dialog = &app->dialog;
	for (index = 0; index < SE_DIALOG_FIELDS; index++)
		se_field_clear(&dialog->fields[index]);

	/* Nothing open. */
	memset(dialog, 0, sizeof(*dialog));
	app->dirty = 1;
}

/* Cancels the popup as its Cancel would (going to another page). */
void
se_dialog_dismiss(
	struct se_app *app)
{
	/* The owner hears Cancel; without one the popup just closes. */
	if (app->dialog.act != NULL) {
		app->dialog.act(app, SE_DIALOG_CANCEL);
		return;
	}

	/* No owner: closed. */
	se_dialog_close(app);
}

/*
 * Shows a step: its title, its place among the steps (0 steps: none
 * shown), its text and its button (NULL: none); whether Back is offered.
 * The box, the switches, the fields, the error, the link, the alarm and
 * the busy state are cleared.
 */
void
se_dialog_step(
	struct se_app *app,
	const char *title,
	unsigned step,
	unsigned steps,
	const char *body,
	const char *primary,
	int can_back)
{
	struct se_dialog *dialog;
	int index;

	/* No field, no error, no link, not busy. */
	dialog = &app->dialog;
	for (index = 0; index < SE_DIALOG_FIELDS; index++)
		se_field_clear(&dialog->fields[index]);
	dialog->field_count = 0U;
	dialog->focus = 0;
	dialog->error[0] = '\0';
	dialog->link[0] = '\0';
	dialog->busy = 0;
	dialog->cancellable = 0;
	dialog->final = 0;
	dialog->cancel[0] = '\0';
	dialog->apart = 0;
	dialog->choice[0] = '\0';
	dialog->note[0] = '\0';
	dialog->deliberate = 0;
	dialog->button_focus = -1;
	dialog->shown[0] = '\0';
	dialog->switch_count = 0U;
	dialog->switch_focus = -1;
	dialog->alarm_ms = 0U;

	/* The step. */
	dialog_copy(dialog->title, sizeof(dialog->title), title);
	dialog_copy(dialog->body, sizeof(dialog->body), body);
	dialog->primary[0] = '\0';
	if (primary != NULL)
		dialog_copy(dialog->primary, sizeof(dialog->primary), primary);
	dialog->step = step;
	dialog->steps = steps;
	dialog->can_back = can_back;
	dialog->input_ms = app->now;
	app->dirty = 1;
}

/*
 * Adds a field to the step: its label, its placeholder, its kind
 * (SE_FIELD_*) and the most bytes it takes (0: the field's own).  The
 * first field has the keyboard.
 */
void
se_dialog_field(
	struct se_app *app,
	const char *label,
	const char *placeholder,
	unsigned kind,
	size_t limit)
{
	struct se_dialog *dialog;
	unsigned index;

	/* No room. */
	dialog = &app->dialog;
	if (dialog->field_count == SE_DIALOG_FIELDS)
		return;

	/* The field, empty. */
	index = dialog->field_count;
	dialog_copy(dialog->labels[index], sizeof(dialog->labels[index]), label);
	dialog_copy(dialog->placeholders[index], sizeof(dialog->placeholders[index]), placeholder);
	dialog->kinds[index] = kind;
	dialog->digits[index] = 0U;
	se_field_clear(&dialog->fields[index]);
	dialog->fields[index].secret = 0;
	if (kind == SE_FIELD_SECRET)
		dialog->fields[index].secret = 1;
	dialog->fields[index].plain = 0;
	if (kind == SE_FIELD_PLAIN)
		dialog->fields[index].plain = 1;
	if (limit != 0U)
		kl_field_set_limit(&dialog->fields[index], limit);
	dialog->field_count++;
	app->dirty = 1;
}

/* Makes a field of the step take digits only, at most so many (a PIN of digits). */
void
se_dialog_digits(
	struct se_app *app,
	unsigned index,
	size_t digits)
{
	/* Only a field the step has. */
	if (index >= app->dialog.field_count)
		return;

	/* Digits, so many. */
	app->dialog.digits[index] = digits;
}

/* Puts a text into a field of the step (a name the user may edit). */
void
se_dialog_set_text(
	struct se_app *app,
	unsigned index,
	const char *text)
{
	/* Only a field the step has. */
	if (index >= app->dialog.field_count)
		return;

	/* The text, the caret after it. */
	kl_field_set(&app->dialog.fields[index], text);
	app->dirty = 1;
}

/* Gives a field's text (empty for a field the step has not). */
const char *
se_dialog_text(
	const struct se_app *app,
	unsigned index)
{
	/* Only a field the step has. */
	if (index >= app->dialog.field_count)
		return "";

	/* Its text. */
	return app->dialog.fields[index].text;
}

/* Gives a field's length in bytes (0 for a field the step has not). */
size_t
se_dialog_length(
	const struct se_app *app,
	unsigned index)
{
	/* Only a field the step has. */
	if (index >= app->dialog.field_count)
		return 0U;

	/* Its length. */
	return app->dialog.fields[index].length;
}

/* Gives the keyboard to a field of the step. */
void
se_dialog_focus(
	struct se_app *app,
	unsigned index)
{
	/* Only a field the step has. */
	if (index >= app->dialog.field_count)
		return;

	/* The field. */
	app->dialog.focus = (int)index;
	app->dirty = 1;
}

/* Changes the step's text while it is shown, the rest of the step kept. */
void
se_dialog_text_set(
	struct se_app *app,
	const char *body)
{
	/* The new text, drawn at the next frame. */
	dialog_copy(app->dialog.body, sizeof(app->dialog.body), body);
	app->dirty = 1;
}

/* Names the step's Cancel otherwise (NULL: Cancel); it still does what Cancel and Esc do. */
void
se_dialog_cancel_word(
	struct se_app *app,
	const char *word)
{
	/* Cancel's own word. */
	app->dialog.cancel[0] = '\0';
	if (word != NULL)
		dialog_copy(app->dialog.cancel, sizeof(app->dialog.cancel), word);
	app->dirty = 1;
}

/* Shows a small link under the fields (NULL: none); its press is SE_DIALOG_LINK. */
void
se_dialog_link(
	struct se_app *app,
	const char *text)
{
	/* None. */
	app->dialog.link[0] = '\0';
	if (text != NULL)
		dialog_copy(app->dialog.link, sizeof(app->dialog.link), text);
	app->dirty = 1;
}

/* Shows what went wrong, in red under the fields (NULL: nothing). */
void
se_dialog_error(
	struct se_app *app,
	const char *text)
{
	/* Nothing. */
	app->dialog.error[0] = '\0';
	if (text != NULL)
		dialog_copy(app->dialog.error, sizeof(app->dialog.error), text);
	app->dirty = 1;
}

/*
 * Makes the popup busy with a line (the fields' text wiped: a busy popup
 * has sent them), Cancel pressable when the work can be cancelled.
 */
void
se_dialog_busy(
	struct se_app *app,
	const char *text,
	int cancellable)
{
	struct se_dialog *dialog;
	int index;

	/* The fields were sent: wiped. */
	dialog = &app->dialog;
	for (index = 0; index < SE_DIALOG_FIELDS; index++)
		se_field_clear(&dialog->fields[index]);
	dialog->field_count = 0U;

	/* Busy. */
	dialog->busy = 1;
	dialog->cancellable = cancellable;
	dialog_copy(dialog->busy_text, sizeof(dialog->busy_text), text);
	dialog->error[0] = '\0';
	app->dirty = 1;
}

/* Makes the step shown the wizard's end: its button alone closes it (no Cancel). */
void
se_dialog_final(
	struct se_app *app)
{
	/* The end. */
	app->dialog.final = 1;
	app->dirty = 1;
}

/*
 * Shows a text in a box of one line under the step's text, cut with an
 * ellipsis when longer (a link or a code to read); NULL or empty: no box.
 */
void
se_dialog_show(
	struct se_app *app,
	const char *text)
{
	/* The box's text. */
	app->dialog.shown[0] = '\0';
	if (text != NULL)
		dialog_copy(app->dialog.shown, sizeof(app->dialog.shown), text);
	app->dirty = 1;
}

/* Adds a switch to the step, with its label and a small note under it (NULL: none), at most SE_DIALOG_SWITCHES. */
void
se_dialog_switch(
	struct se_app *app,
	const char *label,
	const char *note,
	int on)
{
	struct se_dialog *dialog;
	unsigned index;

	/* No room. */
	dialog = &app->dialog;
	if (dialog->switch_count == SE_DIALOG_SWITCHES)
		return;

	/* The switch, as it starts. */
	index = dialog->switch_count;
	dialog_copy(dialog->switch_labels[index], sizeof(dialog->switch_labels[index]), label);
	dialog->switch_notes[index][0] = '\0';
	if (note != NULL)
		dialog_copy(dialog->switch_notes[index], sizeof(dialog->switch_notes[index]), note);
	dialog->switched[index] = on != 0;
	dialog->switch_count++;
	app->dirty = 1;
}

/* Tells whether a switch of the step is on (0 for a switch the step has not). */
int
se_dialog_switched(
	const struct se_app *app,
	unsigned index)
{
	/* Only a switch the step has. */
	if (index >= app->dialog.switch_count)
		return 0;

	/* Its state. */
	return app->dialog.switched[index];
}

/*
 * Gives the step's Cancel button a word and an act of its own: its press
 * is SE_DIALOG_OTHER, while Esc and leaving the page stay SE_DIALOG_CANCEL.
 */
void
se_dialog_apart(
	struct se_app *app,
	const char *word)
{
	/* The word, and the act apart. */
	se_dialog_cancel_word(app, word);
	app->dialog.apart = 1;
}

/*
 * Gives the step a second answer beside its button (SE_DIALOG_CHOICE, in
 * red, with the note above it): the button, the answer and Cancel then
 * stand one under another, and Enter decides nothing.
 */
void
se_dialog_choice(
	struct se_app *app,
	const char *word,
	const char *note)
{
	struct se_dialog *dialog;

	/* The answer and its note. */
	dialog = &app->dialog;
	dialog_copy(dialog->choice, sizeof(dialog->choice), word);
	dialog->note[0] = '\0';
	if (note != NULL)
		dialog_copy(dialog->note, sizeof(dialog->note), note);
	se_dialog_deliberate(app);
}

/*
 * Makes the step's answers ones to be chosen: Enter decides nothing, and
 * Tab and Space (or a press) choose among the buttons.
 */
void
se_dialog_deliberate(
	struct se_app *app)
{
	/* No button is chosen to start with. */
	app->dialog.deliberate = 1;
	app->dialog.button_focus = -1;
	app->dirty = 1;
}

/* Asks for SE_DIALOG_ALARM at a time of the application's clock (0: none); a step clears it. */
void
se_dialog_alarm(
	struct se_app *app,
	uint64_t at)
{
	/* The time. */
	app->dialog.alarm_ms = at;
}

/*
 * Draws the popup over the window when it is open: the veil over
 * everything (which takes the clicks), then the card and its controls.
 */
void
se_dialog_draw(
	struct se_app *app,
	struct kl_canvas *canvas)
{
	struct se_dialog *dialog;
	struct kl_rect whole;
	struct kl_rect card;
	struct kl_rect box;
	char steps[64];
	char number[16];
	char total[16];
	const char *cancel;
	kl_color veil;
	float fraction;
	int enabled;
	int inner;
	int busy;
	int right;
	int button;
	int index;
	int x;
	int y;

	/* Nothing open. */
	dialog = &app->dialog;
	if (!dialog->open)
		return;

	/* The veil over the window: what is under it is not clickable. */
	whole.x = 0;
	whole.y = 0;
	whole.width = app->width;
	whole.height = app->height;
	veil = KL_RGBA(0x000000U, 0x66U);
	kl_canvas_fill(canvas, &whole, veil);
	se_ui_hit(app, &whole, SE_HIT_PAGE, -1);

	/* The card in the middle of the page. */
	dialog_place(app, &card);
	kl_canvas_shadow(canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, DIALOG_RADIUS, 18.0f, KL_RGBA(0x000000U, 0x50U));
	kl_canvas_round(canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, DIALOG_RADIUS, KL_RGB(SE_COLOR_CARD));
	kl_canvas_round_border(canvas, (float)card.x, (float)card.y, (float)card.width, (float)card.height, DIALOG_RADIUS, 1.0f, SE_COLOR_CARD_EDGE);
	x = card.x + DIALOG_PAD;
	inner = card.width - 2 * DIALOG_PAD;
	y = card.y + DIALOG_PAD;

	/* The step among the steps, then the title. */
	if (dialog->steps > 1U) {
		(void)snprintf(number, sizeof(number), "%u", dialog->step);
		(void)snprintf(total, sizeof(total), "%u", dialog->steps);
		(void)kl_tr_format(steps, sizeof(steps), kl_tr("Step {1} of {2}"), number, total, (const char *)NULL);
		(void)kl_text_draw_fit(app->text, canvas, x, y + 12, steps, DIALOG_TEXT_SMALL, 0, inner, SE_COLOR_TEXT_SECONDARY);
		y += DIALOG_SMALL_ROW;
	}

	/* The title. */
	(void)kl_text_draw_fit(app->text, canvas, x, y + 18, dialog->title, DIALOG_TEXT_TITLE, 1, inner, SE_COLOR_TITLE);
	y += 32;

	/* The text, and a gap after it. */
	if (dialog->body[0] != '\0')
		y = dialog_text_lines(app, canvas, dialog->body, x, y, inner, DIALOG_TEXT_BODY, DIALOG_LINE, DIALOG_BODY_LINES, SE_COLOR_TEXT) + DIALOG_GAP / 2;

	/* The box of one line, and the switches. */
	y = dialog_shown_draw(app, canvas, x, y, inner);
	y = dialog_switches_draw(app, canvas, x, y, inner);

	/* Busy: the turning ring and the line, wrapped when it is long. */
	if (dialog->busy) {
		fraction = (float)(app->now % DIALOG_RING_MS) / (float)DIALOG_RING_MS;
		busy = dialog_busy_height(app, inner);
		kl_canvas_ring(canvas, (float)x + DIALOG_RING, (float)y + (float)busy / 2.0f, DIALOG_RING, DIALOG_RING_LINE, 0.15f + 0.7f * fraction, SE_COLOR_ACCENT);
		(void)dialog_text_lines(app, canvas, dialog->busy_text, x + DIALOG_BUSY_TEXT, y + (DIALOG_BUSY - DIALOG_LINE) / 2,
					inner - DIALOG_BUSY_TEXT, DIALOG_TEXT_BODY, DIALOG_LINE, DIALOG_BUSY_LINES, SE_COLOR_TEXT);
		y += busy;
	}

	/* Each field under its label; the one with the keyboard has the focus. */
	for (index = 0; index < (int)dialog->field_count; index++) {
		(void)kl_text_draw_fit(app->text, canvas, x, y + 15, dialog->labels[index], DIALOG_TEXT_SMALL, 0, inner, SE_COLOR_TEXT_SECONDARY);
		y += DIALOG_LABEL;
		box.x = x;
		box.y = y;
		box.width = inner;
		box.height = DIALOG_FIELD;
		se_ui_hit(app, &box, SE_HIT_CONTROL, DIALOG_FIELD_FIRST + index);
		(void)se_field_draw(app, canvas, &dialog->fields[index], &box, dialog->placeholders[index], dialog->kinds[index], dialog->focus == index);
		y += DIALOG_FIELD + DIALOG_FIELD_GAP;
	}

	/* What went wrong, in up to four lines. */
	if (dialog->error[0] != '\0')
		y = dialog_text_lines(app, canvas, dialog->error, x, y, inner, DIALOG_TEXT_SMALL, DIALOG_SMALL_ROW - 6, DIALOG_ERROR_LINES, SE_COLOR_BAD) + 6;

	/* The link, when not busy. */
	if (dialog->link[0] != '\0' && !dialog->busy) {
		box.x = x;
		box.y = y;
		box.width = kl_text_width(app->text, dialog->link, strlen(dialog->link), DIALOG_TEXT_SMALL, 0);
		box.height = DIALOG_SMALL_ROW;
		(void)kl_text_draw_fit(app->text, canvas, x, y + 15, dialog->link, DIALOG_TEXT_SMALL, 0, inner, SE_COLOR_ACCENT);
		se_ui_hit(app, &box, SE_HIT_CONTROL, DIALOG_LINK);
		y += DIALOG_SMALL_ROW;
	}

	/* Two answers stand one under another, with Cancel. */
	y += DIALOG_GAP / 2;
	if (dialog->choice[0] != '\0') {
		dialog_stacked(app, canvas, x, y, inner);
		return;
	}

	/* The buttons at the right: the step's, Cancel left of it, Back left of that. */
	right = card.x + card.width - DIALOG_PAD;
	if (dialog->primary[0] != '\0') {
		enabled = !dialog->busy;
		if (enabled && dialog->ready != NULL)
			enabled = dialog->ready(app);
		button = se_button_width(app, dialog->primary);
		right -= button;
		(void)se_button_draw(app, canvas, right, y, dialog->primary, 1, enabled, DIALOG_PRIMARY);
		dialog_button_ring(app, canvas, DIALOG_PRIMARY, right, y, button);
		right -= 8;
	}

	/* Cancel (Close at the end, which has no step's button, or the step's own word), pressable while busy only when the work can be cancelled. */
	cancel = kl_tr("Cancel");
	if (dialog->primary[0] == '\0')
		cancel = kl_tr("Close");
	if (dialog->cancel[0] != '\0')
		cancel = dialog->cancel;
	if (!dialog->final) {
		button = se_button_width(app, cancel);
		right -= button;
		enabled = !dialog->busy || dialog->cancellable;
		(void)se_button_draw(app, canvas, right, y, cancel, 0, enabled, DIALOG_CANCEL);
		dialog_button_ring(app, canvas, DIALOG_CANCEL, right, y, button);
	}

	/* Back, on the left, when the step offers it. */
	if (dialog->can_back) {
		button = se_button_width(app, kl_tr("Back"));
		(void)se_button_draw(app, canvas, card.x + DIALOG_PAD, y, kl_tr("Back"), 0, !dialog->busy, DIALOG_BACK);
	}
}

/*
 * Carries out a click while the popup is open: its own controls, and
 * nothing else (the veil took the rest).  Returns 1 when the popup is
 * open.
 */
int
se_dialog_press(
	struct se_app *app,
	int index)
{
	struct se_dialog *dialog;
	unsigned action;

	/* Not open: the page's. */
	dialog = &app->dialog;
	if (!dialog->open)
		return 0;
	dialog->input_ms = app->now;

	/* A field takes the keyboard. */
	if (index >= DIALOG_FIELD_FIRST && index < DIALOG_FIELD_FIRST + (int)dialog->field_count) {
		dialog->focus = index - DIALOG_FIELD_FIRST;
		return 1;
	}

	/* A switch turns over. */
	if (index >= DIALOG_SWITCH_FIRST && index < DIALOG_SWITCH_FIRST + (int)dialog->switch_count) {
		dialog->switched[index - DIALOG_SWITCH_FIRST] = !dialog->switched[index - DIALOG_SWITCH_FIRST];
		app->dirty = 1;
		return 1;
	}

	/* The buttons and the link. */
	switch (index) {
	case DIALOG_PRIMARY:
		dialog_act(app, SE_DIALOG_PRIMARY);
		break;
	case DIALOG_CANCEL:
		action = SE_DIALOG_CANCEL;
		if (dialog->apart != 0)
			action = SE_DIALOG_OTHER;
		dialog_act(app, action);
		break;
	case DIALOG_BACK:
		dialog_act(app, SE_DIALOG_BACK);
		break;
	case DIALOG_LINK:
		dialog_act(app, SE_DIALOG_LINK);
		break;
	case DIALOG_CHOICE:
		dialog_act(app, SE_DIALOG_CHOICE);
		break;
	default:
		break;
	}

	/* Taken, whatever it was. */
	return 1;
}

/*
 * Takes a key while the popup is open: Tab moves between the fields,
 * Enter is the step's button (or the next field), Esc is Cancel when not
 * busy, and the others type.  Returns 1 when the popup is open (it takes
 * every key then).
 */
int
se_dialog_key(
	struct se_app *app,
	const struct se_event *event)
{
	struct se_dialog *dialog;
	struct kl_field *field;
	uint32_t character;
	size_t digits;
	int ready;
	int count;

	/* Not open: the page's. */
	dialog = &app->dialog;
	if (!dialog->open)
		return 0;
	dialog->input_ms = app->now;
	count = (int)dialog->field_count;

	/* Esc: Cancel, unless busy with work that cannot be cancelled. */
	if (event->key == SE_KEY_ESC) {
		if (!dialog->busy || dialog->cancellable)
			dialog_act(app, SE_DIALOG_CANCEL);
		return 1;
	}

	/* Busy: nothing else. */
	if (dialog->busy)
		return 1;

	/* Answers to be chosen: Tab moves among the buttons, Space presses, Enter does nothing. */
	if (dialog->deliberate != 0) {
		if (event->key == SE_KEY_TAB)
			dialog_button_step(app, (event->modifiers & SE_MOD_SHIFT) != 0U);
		if (event->key == SE_KEY_SPACE && dialog->button_focus >= 0)
			(void)se_dialog_press(app, dialog->button_focus);
		app->dirty = 1;
		return 1;
	}

	/* A switch with the keyboard turns with Space. */
	if (dialog->switch_count != 0U && event->key == SE_KEY_SPACE) {
		if (dialog->switch_focus >= 0)
			dialog->switched[dialog->switch_focus] = !dialog->switched[dialog->switch_focus];
		app->dirty = 1;
		return 1;
	}

	/* Tab and Shift+Tab between the switches. */
	if (dialog->switch_count != 0U && event->key == SE_KEY_TAB) {
		dialog_switch_tab(dialog, (event->modifiers & SE_MOD_SHIFT) != 0U);
		app->dirty = 1;
		return 1;
	}

	/* Tab and Shift+Tab between the fields. */
	if (event->key == SE_KEY_TAB) {
		if (count == 0)
			return 1;
		if ((event->modifiers & SE_MOD_SHIFT) != 0U) {
			dialog->focus = (dialog->focus + count - 1) % count;
		} else {
			dialog->focus = (dialog->focus + 1) % count;
		}

		/* Taken. */
		return 1;
	}

	/* Enter: the step's button when it may be pressed, else the next field. */
	if (event->key == SE_KEY_ENTER) {
		ready = dialog->primary[0] != '\0';
		if (ready && dialog->ready != NULL)
			ready = dialog->ready(app);
		if (ready) {
			dialog_act(app, SE_DIALOG_PRIMARY);
		} else if (count != 0) {
			dialog->focus = (dialog->focus + 1) % count;
		}

		/* Taken. */
		return 1;
	}

	/* No field: nothing to type into. */
	if (count == 0)
		return 1;

	/*
	 * A field of digits keeps digits only, so many at most: a character
	 * that is not a digit, or one more (without a selection it would
	 * replace), is taken and dropped before the field sees it.
	 */
	field = &dialog->fields[dialog->focus];
	digits = dialog->digits[dialog->focus];
	character = kl_key_character(event->key, event->modifiers);
	if (digits != 0U && character != 0U && (event->modifiers & SE_MOD_CTRL) == 0U) {
		if (character < '0' || character > '9')
			return 1;
		if (field->length >= digits && field->caret == field->anchor)
			return 1;
	}

	/* The others type into the field with the keyboard; a new character takes the error away. */
	(void)se_field_key(field, event);
	dialog->error[0] = '\0';
	return 1;
}

/*
 * Follows the time: the busy ring turns, and an open popup left alone
 * too long tells its owner (which wipes what it kept).
 */
void
se_dialog_tick(
	struct se_app *app,
	uint64_t now)
{
	struct se_dialog *dialog;

	/* Nothing open. */
	dialog = &app->dialog;
	if (!dialog->open)
		return;

	/* The time the owner asked to be woken at has come. */
	if (dialog->alarm_ms != 0U && now >= dialog->alarm_ms) {
		dialog->alarm_ms = 0U;
		dialog_act(app, SE_DIALOG_ALARM);
		if (!dialog->open)
			return;
	}

	/* The ring turns. */
	if (dialog->busy) {
		app->dirty = 1;
		return;
	}

	/* Idle: the owner hears it once, and the time starts again. */
	if (now - dialog->input_ms >= DIALOG_IDLE_MS) {
		dialog->input_ms = now;
		dialog_act(app, SE_DIALOG_IDLE);
	}
}

/* Reports how long the main loop may sleep for the popup: a frame of the ring while busy, the idle time or the alarm otherwise (-1: no limit). */
int
se_dialog_wait(
	const struct se_app *app)
{
	uint64_t passed;
	uint64_t left;

	/* Nothing open. */
	if (!app->dialog.open)
		return -1;

	/* The ring's next frame. */
	if (app->dialog.busy)
		return DIALOG_FRAME_MS;

	/* The rest of the idle time. */
	passed = app->now - app->dialog.input_ms;
	if (passed >= DIALOG_IDLE_MS)
		return 0;
	left = DIALOG_IDLE_MS - passed;

	/* Sooner when the owner's alarm comes first. */
	if (app->dialog.alarm_ms != 0U) {
		if (app->dialog.alarm_ms <= app->now)
			return 0;
		if (app->dialog.alarm_ms - app->now < left)
			left = app->dialog.alarm_ms - app->now;
	}
	return (int)left;
}

/* Hands an action to the popup's owner. */
static void
dialog_act(
	struct se_app *app,
	unsigned action)
{
	/* The owner, when it has one. */
	if (app->dialog.act != NULL)
		app->dialog.act(app, action);
	app->dirty = 1;
}

/* Lists the buttons a keyboard may choose, top to bottom; returns how many. */
static unsigned
dialog_buttons(
	const struct se_app *app,
	int *buttons)
{
	const struct se_dialog *dialog;
	unsigned count;

	/* The step's button, the second answer, Cancel. */
	dialog = &app->dialog;
	count = 0U;
	if (dialog->primary[0] != '\0')
		buttons[count++] = DIALOG_PRIMARY;
	if (dialog->choice[0] != '\0')
		buttons[count++] = DIALOG_CHOICE;
	if (!dialog->final)
		buttons[count++] = DIALOG_CANCEL;
	return count;
}

/* Moves the keyboard to the next button of the step (or the one before). */
static void
dialog_button_step(
	struct se_app *app,
	int backward)
{
	int buttons[3];
	unsigned count;
	unsigned at;
	unsigned next;

	/* The buttons, and where the keyboard is. */
	count = dialog_buttons(app, buttons);
	if (count == 0U)
		return;
	for (at = 0U; at < count; at++) {
		if (buttons[at] == app->dialog.button_focus)
			break;
	}

	/* The next, from outside at the first or the last. */
	if (at == count) {
		next = 0U;
		if (backward != 0)
			next = count - 1U;
	} else if (backward != 0) {
		next = (at + count - 1U) % count;
	} else {
		next = (at + 1U) % count;
	}
	app->dialog.button_focus = buttons[next];
}

/* Draws the ring of the button the keyboard is on. */
static void
dialog_button_ring(
	struct se_app *app,
	struct kl_canvas *canvas,
	int button,
	int x,
	int y,
	int width)
{
	/* Only the chosen one has it. */
	if (app->dialog.button_focus != button)
		return;
	kl_canvas_round_border(canvas, (float)x - 3.0f, (float)y - 3.0f, (float)width + 6.0f, (float)DIALOG_BUTTONS + 6.0f, 11.0f, 2.0f, SE_COLOR_ACCENT);
}

/* Reports how tall the stacked buttons and the note are. */
static int
dialog_stacked_height(
	struct se_app *app,
	int width)
{
	int height;
	int note;

	/* The step's button, the note, the second answer and Cancel. */
	height = 3 * DIALOG_BUTTONS + 2 * DIALOG_STACK_GAP;
	note = dialog_text_lines(app, NULL, app->dialog.note, 0, 0, width, DIALOG_TEXT_SMALL, DIALOG_SMALL_ROW - 6, DIALOG_NOTE_LINES, SE_COLOR_TEXT_SECONDARY);
	if (note != 0)
		height += note + DIALOG_STACK_GAP;
	return height;
}

/* Draws the step's button, the note, the second answer in red and Cancel, each across the card. */
static void
dialog_stacked(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const struct se_dialog *dialog;
	const char *cancel;
	int y;

	/* The step's button. */
	dialog = &app->dialog;
	y = top;
	se_wide_button_draw(app, canvas, x, y, width, dialog->primary, KL_BUTTON_PRIMARY, !dialog->busy, DIALOG_PRIMARY);
	dialog_button_ring(app, canvas, DIALOG_PRIMARY, x, y, width);
	y += DIALOG_BUTTONS + DIALOG_STACK_GAP;

	/* The note above the second answer, and the answer. */
	if (dialog->note[0] != '\0')
		y = dialog_text_lines(app, canvas, dialog->note, x, y, width, DIALOG_TEXT_SMALL, DIALOG_SMALL_ROW - 6, DIALOG_NOTE_LINES, SE_COLOR_TEXT_SECONDARY) + DIALOG_STACK_GAP;
	se_wide_button_draw(app, canvas, x, y, width, dialog->choice, KL_BUTTON_DANGER, !dialog->busy, DIALOG_CHOICE);
	dialog_button_ring(app, canvas, DIALOG_CHOICE, x, y, width);
	y += DIALOG_BUTTONS + DIALOG_STACK_GAP;

	/* Cancel. */
	cancel = kl_tr("Cancel");
	if (dialog->cancel[0] != '\0')
		cancel = dialog->cancel;
	se_wide_button_draw(app, canvas, x, y, width, cancel, 0U, !dialog->busy || dialog->cancellable, DIALOG_CANCEL);
	dialog_button_ring(app, canvas, DIALOG_CANCEL, x, y, width);
}

/* Works out the height of the card at a width. */
static int
dialog_height(
	struct se_app *app,
	int width)
{
	const struct se_dialog *dialog;
	unsigned index;
	int height;
	int lines;

	/* The height of what the step shows. */
	dialog = &app->dialog;
	height = 2 * DIALOG_PAD + 32;
	if (dialog->steps > 1U)
		height += DIALOG_SMALL_ROW;
	lines = dialog_text_lines(app, NULL, dialog->body, 0, 0, width - 2 * DIALOG_PAD, DIALOG_TEXT_BODY, DIALOG_LINE, DIALOG_BODY_LINES, SE_COLOR_TEXT);
	height += lines;
	if (lines != 0)
		height += DIALOG_GAP / 2;
	if (dialog->shown[0] != '\0')
		height += DIALOG_SHOWN + DIALOG_GAP / 2;
	for (index = 0U; index < dialog->switch_count; index++)
		height += dialog_switch_height(dialog, index);
	if (dialog->switch_count != 0U)
		height += DIALOG_GAP / 2;
	if (dialog->busy)
		height += dialog_busy_height(app, width - 2 * DIALOG_PAD);
	height += (int)dialog->field_count * (DIALOG_LABEL + DIALOG_FIELD + DIALOG_FIELD_GAP);
	if (dialog->error[0] != '\0') {
		lines = dialog_text_lines(app, NULL, dialog->error, 0, 0, width - 2 * DIALOG_PAD, DIALOG_TEXT_SMALL, DIALOG_SMALL_ROW - 6, DIALOG_ERROR_LINES, SE_COLOR_BAD);
		height += lines + 6;
	}

	/* The link, and the buttons. */
	if (dialog->link[0] != '\0' && !dialog->busy)
		height += DIALOG_SMALL_ROW;
	if (dialog->choice[0] != '\0') {
		lines = dialog_stacked_height(app, width - 2 * DIALOG_PAD);
		height += DIALOG_GAP / 2 + lines;
	} else {
		height += DIALOG_GAP / 2 + DIALOG_BUTTONS;
	}

	/* The whole card. */
	return height;
}

/* Works out the busy row's height at a width: the ring's row, or taller for words that wrap. */
static int
dialog_busy_height(
	struct se_app *app,
	int width)
{
	int lines;

	/* The words' lines, with the room the ring's row keeps around one. */
	lines = dialog_text_lines(app, NULL, app->dialog.busy_text, 0, 0, width - DIALOG_BUSY_TEXT, DIALOG_TEXT_BODY, DIALOG_LINE, DIALOG_BUSY_LINES, SE_COLOR_TEXT);
	if (lines + DIALOG_BUSY - DIALOG_LINE < DIALOG_BUSY)
		return DIALOG_BUSY;

	/* Reports the taller row. */
	return lines + DIALOG_BUSY - DIALOG_LINE;
}

/*
 * Works out the card's place: as wide as it may be in the page, as tall as its
 * step, in the page's middle.  A card too tall for a narrow page is laid
 * across the whole window instead, the list of pages under it.
 */
static void
dialog_place(
	struct se_app *app,
	struct kl_rect *card)
{
	const struct kl_rect *page;
	int height;
	int width;
	int left;
	int span;

	/* The width the page leaves. */
	page = &app->layout.page;
	width = DIALOG_WIDTH;
	if (width > page->width - 2 * DIALOG_EDGE)
		width = page->width - 2 * DIALOG_EDGE;
	left = page->x;
	span = page->width;
	height = dialog_height(app, width);

	/* Too tall in a narrow page: the window's width, so the lines are longer. */
	if (width < DIALOG_WIDTH && height > page->height - 2 * DIALOG_EDGE && app->width > page->width) {
		left = 0;
		span = app->width;
		width = DIALOG_WIDTH;
		if (width > span - 2 * DIALOG_EDGE)
			width = span - 2 * DIALOG_EDGE;
		height = dialog_height(app, width);
	}

	/* In the middle. */
	card->width = width;
	card->height = height;
	card->x = left + (span - width) / 2;
	card->y = page->y + (page->height - height) / 2;
	if (card->y < page->y + DIALOG_EDGE)
		card->y = page->y + DIALOG_EDGE;
}

/* Copies a text into room of size bytes, cut before the character that does not fit. */
static void
dialog_copy(
	char *to,
	size_t size,
	const char *from)
{
	size_t length;

	/* The whole text, or as much as fits up to a character's start. */
	length = strlen(from);
	if (length >= size) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)from[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* Copied and ended. */
	memmove(to, from, length);
	to[length] = '\0';
}

/*
 * Draws a text in lines from a top edge, a line every step and a little
 * more at each newline, at most most lines; the last one allowed (or a
 * word wider than the line) takes the rest of its paragraph, cut short.
 * Without a canvas it only measures.  Returns the edge below the last line.
 */
static int
dialog_text_lines(
	struct se_app *app,
	struct kl_canvas *canvas,
	const char *text,
	int x,
	int top,
	int width,
	unsigned pixels,
	int step,
	int most,
	kl_color color)
{
	char paragraph[SE_DIALOG_BODY_BYTES];
	const char *from;
	const char *newline;
	size_t size;
	size_t done;
	size_t length;
	int lines;
	int y;

	/* Each paragraph. */
	from = text;
	lines = 0;
	y = top;
	while (*from != '\0' && lines < most) {
		newline = strchr(from, '\n');
		size = strlen(from);
		if (newline != NULL)
			size = (size_t)(newline - from);
		if (size >= sizeof(paragraph))
			size = sizeof(paragraph) - 1U;
		memcpy(paragraph, from, size);
		paragraph[size] = '\0';
		if (from != text)
			y += DIALOG_PARAGRAPH;

		/* Each of its lines, as much as fits. */
		done = 0U;
		while (paragraph[done] != '\0' && lines < most) {
			length = kl_text_break(app->text, paragraph + done, pixels, 0, width);
			if (lines + 1 == most || length == 0U) {
				if (canvas != NULL)
					(void)kl_text_draw_fit(app->text, canvas, x, y + 15, paragraph + done, pixels, 0, width, color);
				y += step;
				lines = most;
				break;
			}

			/* One line, broken where it fits. */
			if (canvas != NULL)
				(void)kl_text_draw(app->text, canvas, x, y + 15, paragraph + done, length, pixels, 0, color);
			lines++;
			y += step;

			/* The next line starts after the spaces the break left. */
			done += length;
			while (paragraph[done] == ' ')
				done++;
		}

		/* The next paragraph, after the newline. */
		from = from + size;
		if (*from == '\n')
			from++;
	}

	/* The edge below. */
	return y;
}

/* Draws the box of one line (when the step shows a text) from a top edge; returns the edge below it and its gap. */
static int
dialog_shown_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const struct se_dialog *dialog;

	/* No box. */
	dialog = &app->dialog;
	if (dialog->shown[0] == '\0')
		return top;

	/* A field's surface, not a field: nothing to type into. */
	kl_canvas_round(canvas, (float)x, (float)top, (float)width, (float)DIALOG_SHOWN, 8.0f, SE_COLOR_FIELD);
	kl_canvas_round_border(canvas, (float)x, (float)top, (float)width, (float)DIALOG_SHOWN, 8.0f, 1.0f, SE_COLOR_CONTROL_EDGE);
	(void)kl_text_draw_fit(app->text, canvas, x + 12, kl_text_center(DIALOG_TEXT_SMALL, top, DIALOG_SHOWN), dialog->shown, DIALOG_TEXT_SMALL, 0, width - 24, SE_COLOR_TEXT);

	/* Below it. */
	return top + DIALOG_SHOWN + DIALOG_GAP / 2;
}

/* Reports how tall a switch's row is: taller with a note. */
static int
dialog_switch_height(
	const struct se_dialog *dialog,
	unsigned index)
{
	/* A note takes a second line. */
	if (dialog->switch_notes[index][0] != '\0')
		return DIALOG_SWITCH_NOTED;
	return DIALOG_SWITCH_ROW;
}

/*
 * Draws the step's switches from a top edge, one row each under a line:
 * the label (and note) at the left, the switch at the right, the whole
 * row turning it; returns the edge below them and their gap.
 */
static int
dialog_switches_draw(
	struct se_app *app,
	struct kl_canvas *canvas,
	int x,
	int top,
	int width)
{
	const struct se_dialog *dialog;
	struct kl_rect row;
	struct kl_rect rule;
	unsigned index;
	int height;
	int noted;
	int left;
	int y;

	/* No switch. */
	dialog = &app->dialog;
	if (dialog->switch_count == 0U)
		return top;

	/* Each row. */
	y = top;
	for (index = 0U; index < dialog->switch_count; index++) {
		height = dialog_switch_height(dialog, index);
		rule.x = x;
		rule.y = y;
		rule.width = width;
		rule.height = 1;
		kl_canvas_fill(canvas, &rule, SE_COLOR_SEPARATOR);

		/* The words. */
		noted = dialog->switch_notes[index][0] != '\0';
		left = width - DIALOG_SWITCH_WIDTH - 12;
		if (noted != 0) {
			(void)kl_text_draw_fit(app->text, canvas, x, y + 22, dialog->switch_labels[index], DIALOG_TEXT_BODY, 0, left, SE_COLOR_TEXT);
			(void)kl_text_draw_fit(app->text, canvas, x, y + 41, dialog->switch_notes[index], DIALOG_TEXT_SMALL, 0, left, SE_COLOR_TEXT_SECONDARY);
		} else {
			(void)kl_text_draw_fit(app->text, canvas, x, kl_text_center(DIALOG_TEXT_BODY, y, height), dialog->switch_labels[index], DIALOG_TEXT_BODY, 0, left, SE_COLOR_TEXT);
		}

		/* The row turns the switch, then the switch itself. */
		row.x = x;
		row.y = y;
		row.width = width;
		row.height = height;
		se_ui_hit(app, &row, SE_HIT_CONTROL, DIALOG_SWITCH_FIRST + (int)index);
		se_toggle_draw(app, canvas, x + width - DIALOG_SWITCH_WIDTH, y + (height - DIALOG_SWITCH_HEIGHT) / 2, dialog->switched[index], 1, DIALOG_SWITCH_FIRST + (int)index);

		/* A ring around the switch with the keyboard. */
		if (dialog->switch_focus == (int)index)
			kl_canvas_round_border(canvas, (float)(x + width - DIALOG_SWITCH_WIDTH - 3), (float)(y + (height - DIALOG_SWITCH_HEIGHT) / 2 - 3), (float)(DIALOG_SWITCH_WIDTH + 6), (float)(DIALOG_SWITCH_HEIGHT + 6), 15.0f, 2.0f, SE_COLOR_ACCENT);
		y += height;
	}

	/* Below them. */
	return y + DIALOG_GAP / 2;
}

/* Moves the keyboard to the next switch (or the one before), the first Tab to the first. */
static void
dialog_switch_tab(
	struct se_dialog *dialog,
	int backward)
{
	int count;

	/* None had it: an end of the row. */
	count = (int)dialog->switch_count;
	if (dialog->switch_focus < 0) {
		dialog->switch_focus = 0;
		if (backward != 0)
			dialog->switch_focus = count - 1;
		return;
	}

	/* The neighbour, round the ends. */
	if (backward != 0) {
		dialog->switch_focus = (dialog->switch_focus + count - 1) % count;
		return;
	}
	dialog->switch_focus = (dialog->switch_focus + 1) % count;
}
