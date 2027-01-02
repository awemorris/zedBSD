/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the library's files share among themselves and do not export
 * (exports.map lets only the kl_ calls of <keiland/keiland.h> out).
 */

#ifndef KEIUI_INTERNAL_H
#define KEIUI_INTERNAL_H

#include <keiland/keiland.h>

#include "userland/desktop/artwork/compose.h"

struct wl_display;
struct wl_registry;
struct wl_event_queue;
struct wl_interface;
struct zwp_text_input_v3;

/*
 * The text input's mode (input-mode.c): what the keys type in one text input,
 * heard from the compositor.  The callback is given each value the compositor
 * sends, as it sends it.
 */
struct kl_input_mode;
typedef void (*kl_input_mode_fn)(void *data, uint32_t mode);

/* Asks what the keys type in a text input; NULL with errno set (ENOTSUP without the protocol, EINVAL, ENOMEM). */
struct kl_input_mode *kl_input_mode_create(struct wl_display *display, struct zwp_text_input_v3 *text_input, kl_input_mode_fn callback, void *data);

/* Stops hearing it (NULL is nothing). */
void kl_input_mode_destroy(struct kl_input_mode *mode);

/*
 * A search for one global of a display (globals.c), for
 * libkeiland's objects: the global's name (0 when the compositor has none)
 * and version, the registry it is bound from -- an application's, when
 * the display is one (no search then), otherwise a registry of the
 * search's own on a queue of its own -- and the search's objects.
 */
struct keiui_global_search {
	uint32_t name;
	uint32_t version;
	struct wl_registry *registry;
	struct wl_event_queue *queue;
	struct wl_display *wrapper;
	struct wl_registry *own;
	const char *interface;
};

/*
 * The theme (theme.c): the one handed out made the appearance's with an
 * accent's colours, the same with the colours the compositor told (one of
 * each role of artwork/theme-colors.h), one written so for the tests, and
 * the light or the dark theme itself.
 */
void keiui_theme_set(unsigned appearance, unsigned accent);
void keiui_theme_apply(unsigned appearance, unsigned accent, const uint32_t *colors);
void keiui_theme_with(unsigned appearance, unsigned accent, struct kl_theme *theme);
const struct kl_theme *keiui_theme_of(unsigned appearance);

/* Finds a global (0 or ENOMEM), binds it on the default queue (NULL when it cannot), and ends the search. */
int keiui_global_find(struct keiui_global_search *search, struct wl_display *display, const char *interface);
void *keiui_global_bind(struct keiui_global_search *search, const struct wl_interface *type, uint32_t version);
void keiui_global_end(struct keiui_global_search *search);

/* The registry of a display's application, with its global of an interface (*name 0 when none); NULL when the display is no application's (app.c). */
struct wl_registry *keiui_app_global(struct wl_display *display, const char *interface, uint32_t *name, uint32_t *version);

/*
 * What a widget's record says of it (ui.c): it takes the keyboard, it
 * takes a drag (a slider), it shuts out the widgets drawn before it from
 * Tab (a dialog).  A press on a record that does not take the keyboard
 * gives it to the record of the same id under it that does (a list's row:
 * the list).
 */
#define KEIUI_FOCUSABLE		1U
#define KEIUI_DRAGGABLE		2U
#define KEIUI_MODAL		4U

/*
 * A press on a widget that keeps the focus where it is (the
 * bar's buttons: a press there does not take the keyboard from the field
 * whose selection it acts on), and a widget a finger's drag that starts on
 * it does nothing for (neither a selection nor a scroll begins).
 */
#define KEIUI_KEEP_FOCUS	8U
#define KEIUI_NO_DRAG		16U

/*
 * KL_VERSION 89: a widget that draws the same lit, held or neither
 * (kl_ui_hit_still): the pointer coming onto it, leaving it or pressing
 * it asks for no part of the window to be drawn again.
 */
#define KEIUI_STILL		32U
#define KEIUI_TEXT_WIDGET	64U

/*
 * KL_VERSION 91: whether a pointer's motion of a window
 * that asked for KL_PACING_MOTION takes the place of the newest input
 * queued (1) rather than a slot of its own (0).  It does when that input
 * is a motion of the same window: nothing came between them, so the
 * pointer's later place stands for both.  queued_kind is the queue's
 * entry's kind (KL_APP_WINDOW for a window's input on an application's
 * queue), queued_window the window it is for, input_kind the input's.
 */
static __inline int
keiui_motion_merges(
	unsigned queued_kind,
	const struct kl_window *queued_window,
	unsigned input_kind,
	const struct kl_window *window)
{
	/* Another kind of entry, or another window's. */
	if (queued_kind != KL_APP_WINDOW)
		return 0;
	if (queued_window != window)
		return 0;

	/* Anything but a motion keeps its own place. */
	if (input_kind != KL_WINDOW_MOTION)
		return 0;

	/* Reports that the motion is taken over. */
	return 1;
}

/*
 * KL_VERSION 92: whether an input of a window that asked
 * for KL_PACING_FRAME may wait for the compositor's next frame (1), or asks
 * for a frame at once (0).  Only the pointer's, a finger's, a pen's and a
 * drop's moves and the wheel wait; every other kind (a button, a key, the
 * focus, a resize, a post and those added later) does not.
 */
static __inline int
keiui_pacing_waits(
	unsigned kind)
{
	/* The moves and the wheel, whose latest state stands for them all. */
	switch (kind) {
	case KL_WINDOW_MOTION:
	case KL_WINDOW_LEAVE:
	case KL_WINDOW_AXIS:
	case KL_WINDOW_TOUCH_MOTION:
	case KL_WINDOW_DROP_MOTION:
	case KL_WINDOW_DROP_ACTION:
	case KL_WINDOW_TABLET_MOTION:
	case KL_WINDOW_TABLET_HOVER:
		return 1;
	default:
		break;
	}

	/* Reports an input that asks for its frame at once. */
	return 0;
}

/* How long a frame callback is waited for before a frame is drawn anyway (KL_PACING_FRAME), in microseconds. */
#define KEIUI_PACE_WATCHDOG_US	1000000U

/*
 * The pacing of a window's frames (KL_PACING_FRAME): a
 * frame callback asked for with the frame last shown and not yet answered
 * (asked, at asked_us), a frame shown again while it was (overdue: the
 * next waits for the answer), and an input since the last frame that does
 * not wait (urgent).
 */
struct keiui_pace {
	int asked;
	int overdue;
	int urgent;
	uint64_t asked_us;
};

/*
 * Tells when a window that paces its frames may draw the next one,
 * without changing anything: 0 now, a positive number of milliseconds
 * (rounded up) until the callback is waited for no
 * longer, or -1 to wait for the callback alone (the compositor's answer
 * wakes the wait).
 */
static __inline int
keiui_pace_wait(
	const struct keiui_pace *pace,
	uint64_t now_us)
{
	uint64_t elapsed;
	uint64_t left;

	/* The compositor took the last frame: the next may be drawn. */
	if (!pace->asked)
		return 0;

	/* A frame was shown while the answer was awaited: the next waits for it, whatever came. */
	if (pace->overdue)
		return -1;

	/* An input that does not wait is drawn at once, once. */
	if (pace->urgent)
		return 0;

	/* A compositor that has not answered for long is drawn for anyway, once. */
	elapsed = 0U;
	if (now_us > pace->asked_us)
		elapsed = now_us - pace->asked_us;
	if (elapsed >= KEIUI_PACE_WATCHDOG_US)
		return 0;

	/* Reports the milliseconds until then. */
	left = KEIUI_PACE_WATCHDOG_US - elapsed;
	return (int)((left + 999U) / 1000U);
}

/* Notes an input of a window that paces its frames: one that does not wait has the next frame drawn at once. */
static __inline void
keiui_pace_input(
	struct keiui_pace *pace,
	unsigned kind)
{
	int waits;

	/* The moves and the wheel wait for the compositor. */
	waits = keiui_pacing_waits(kind);
	if (!waits)
		pace->urgent = 1;
}

/* Notes the frame callback asked for at now_us with the frame about to be shown. */
static __inline void
keiui_pace_ask(
	struct keiui_pace *pace,
	uint64_t now_us)
{
	/* Awaited from now, nothing shown ahead of it yet. */
	pace->asked = 1;
	pace->overdue = 0;
	pace->asked_us = now_us;
}

/*
 * Follows a frame's showing: asked says whether its callback was asked for
 * with it (keiui_pace_ask), error whether it was shown (0).  Returns 1 when
 * that callback is to be forgotten (the frame was not shown, so it would
 * wait for a later commit), else 0.  A frame shown while an earlier one's
 * callback is awaited makes the next frame wait for that callback, so
 * that one frame at most goes ahead of the compositor.
 */
static __inline int
keiui_pace_shown(
	struct keiui_pace *pace,
	int asked,
	int error)
{
	/* Not shown: the input that asked for the frame still does. */
	if (error != 0) {
		if (asked)
			return 1;
		return 0;
	}

	/* Shown: what did not wait has its frame. */
	pace->urgent = 0;

	/* Shown ahead of the frame awaited. */
	if (!asked && pace->asked)
		pace->overdue = 1;
	return 0;
}

/* Notes that no frame callback is awaited any more (answered, or forgotten): the next frame may be drawn at once. */
static __inline void
keiui_pace_clear(
	struct keiui_pace *pace)
{
	/* Nothing awaited. */
	pace->asked = 0;
	pace->overdue = 0;
}

/* The ids of the library's own records: the bar of a field's selection and its handles; programs use none from 0xfffffff0 up. */
#define KEIUI_TEXT_BAR_ID	0xfffffffdU
#define KEIUI_TEXT_HANDLE_ID	0xfffffffcU

/* Records a widget with its flags and reports what the input did to it (ui.c, KL_HIT_* bits). */
unsigned keiui_ui_widget(struct kl_ui *ui, uint32_t id, uint32_t index, const struct kl_rect *rect, unsigned flags);

/* Tells whether a widget takes a key (its code and the modifiers held). */
typedef int (*keiui_wants_key)(uint32_t code, unsigned modifiers);

/* The index that stands for any of an id's widgets when keys are taken (a dialog's, a list's). */
#define KEIUI_ANY		0xfffffffeU

/* Takes the next key a widget wants among those pressed while it had the focus (ui.c); 1 with it, 0 when none is left for it (the others stay for the application). */
int keiui_ui_take_key(struct kl_ui *ui, uint32_t id, uint32_t index, keiui_wants_key wants, uint32_t *code, unsigned *modifiers);

/* A row lit when it is the list's selected one, and the report of a click on a row (keiui_list_row). */
#define KEIUI_LIST_LIT_SELECTED	(-1)
#define KEIUI_LIST_CLICKED	0x100U

/* kl_list_row with the row's lighting given, reporting every click too (list.c). */
unsigned keiui_list_row(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, struct kl_list *list, size_t index, int lit, struct kl_rect *row, kl_color *ink);

/* What one input taken by a widget that edits text is (keiui_ui_take_input): none, a key, a text to commit, or bytes to delete around the caret. */
#define KEIUI_INPUT_NONE	0U
#define KEIUI_INPUT_KEY		1U
#define KEIUI_INPUT_COMMIT	2U
#define KEIUI_INPUT_DELETE	3U

/*
 * One input a widget that edits text takes: its kind, a key's
 * code and modifiers, the text an input method or the on-screen keyboard
 * commits, and the bytes to delete before and after the caret.
 */
struct keiui_input {
	unsigned kind;
	uint32_t code;
	unsigned modifiers;
	char text[KL_WINDOW_TEXT_MAX];
	uint32_t before;
	uint32_t after;
	/* A command of the bar of the fingers' selection (Ctrl+X, C, V or A the bar sent), not the keyboard's. */
	int from_bar;
};

/* Takes the next key a widget wants, or text sent for it, in the order they came while it had the focus (ui.c); 1 with it, 0 when none is left for it. */
int keiui_ui_take_input(struct kl_ui *ui, uint32_t id, uint32_t index, keiui_wants_key wants, struct keiui_input *input);

/*
 * The editing a text widget (a field, a text area) asks of its window's
 * input (ui.c): the commands of the keys with Control --
 * undo (Ctrl+Z) and redo (Ctrl+Shift+Z, Ctrl+Y), copy, cut and paste
 * (Ctrl+C, Ctrl+X, Ctrl+V) and a word left or right (Ctrl+Left,
 * Ctrl+Right, with Shift the selection) -- and the history of the widget's
 * text undo walks, one change a key or a commit.
 */
#define KEIUI_EDIT_NONE		0U
#define KEIUI_EDIT_UNDO		1U
#define KEIUI_EDIT_REDO		2U
#define KEIUI_EDIT_COPY		3U
#define KEIUI_EDIT_CUT		4U
#define KEIUI_EDIT_PASTE	5U
#define KEIUI_EDIT_WORD_LEFT	6U
#define KEIUI_EDIT_WORD_RIGHT	7U

/* Tells which editing command a key with its modifiers is (KEIUI_EDIT_*). */
unsigned keiui_edit_command(uint32_t code, unsigned modifiers);

/* Records a widget's change of its text (before and after) in the history, with the caret and the selection before it. */
void keiui_edit_record(struct kl_ui *ui, uint32_t id, const char *before, size_t before_length, size_t caret_before, size_t anchor_before, const char *after, size_t after_length);

/* Takes a change back (redo 0) or does it again (redo 1) on a widget's text; 1 when one was, 0 when none (or the text is no longer the history's). */
int keiui_edit_undo(struct kl_ui *ui, uint32_t id, int redo, char *text, size_t *length, size_t capacity, size_t *caret, size_t *anchor);

/* Puts text on the window's clipboard (nothing without a window). */
void keiui_edit_copy(struct kl_ui *ui, const char *text, size_t length);

/* Reads the window's clipboard's text, NUL-terminated; its length (0 without a window or a text). */
size_t keiui_edit_paste(struct kl_ui *ui, char *text, size_t size);

/* Gives the start of the word before an offset (forward 0), or the end of the word after it (forward 1). */
size_t keiui_edit_word(const char *text, size_t length, size_t at, int forward);

/* Ties a window's input to its window for the clipboard (text-input.c, which links the window's calls). */
void keiui_ui_set_window(struct kl_ui *ui, struct kl_window *window, void (*copy)(struct kl_window *, const char *, size_t), size_t (*paste)(struct kl_window *, char *, size_t));

/* Reports the text being composed for a widget, with its cursor's or segment's range, or NULL; a widget drawn without the focus drops it (ui.c). */
const char *keiui_ui_preedit(struct kl_ui *ui, uint32_t id, uint32_t index, int focused, struct ka_compose_range *range);

/*
 * Draws part of a line's characters (the bytes from to to) over a ground of
 * composed text: the ground across the part, from y down height, and the
 * line's characters in the ink, clipped to it.  x and baseline are where the
 * whole line was drawn.
 */
static inline void
keiui_compose_draw(
	const struct kl_style *style,
	const char *text,
	size_t length,
	int x,
	int baseline,
	int y,
	int height,
	size_t from,
	size_t to,
	uint32_t ground,
	uint32_t ink,
	unsigned size)
{
	struct kl_text_span spans[KL_TEXT_SPANS];
	struct kl_rect part;
	unsigned count;
	unsigned index;

	/* Where the part stands across (more than one place in a line with right-to-left text). */
	count = kl_text_spans(style->text, text, length, from, to, size, 0, spans);

	/* The ground, then the line over it, only within each. */
	for (index = 0; index < count; index++) {
		part.x = x + spans[index].left;
		part.y = y;
		part.width = spans[index].right - spans[index].left;
		part.height = height;
		kl_canvas_clip_push(style->canvas, &part);
		kl_canvas_fill(style->canvas, &part, ground);
		(void)kl_text_draw(style->text, style->canvas, x, baseline, text, length, size, 0, ink);
		kl_canvas_clip_pop(style->canvas);
	}
}

/*
 * Draws the selection's ground behind the characters of a line from one byte
 * to another.  x is where the whole line is drawn from, y the ground's top.
 */
static inline void
keiui_selection_draw(
	const struct kl_style *style,
	const char *text,
	size_t length,
	int x,
	int y,
	int height,
	size_t from,
	size_t to,
	unsigned size)
{
	struct kl_text_span spans[KL_TEXT_SPANS];
	unsigned count;
	unsigned index;

	/* A ground for each part the characters are drawn in. */
	count = kl_text_spans(style->text, text, length, from, to, size, 0, spans);
	for (index = 0; index < count; index++)
		kl_canvas_round(style->canvas,
				(float)(x + spans[index].left),
				(float)y,
				(float)(spans[index].right - spans[index].left),
				(float)height,
				2.0f,
				style->theme->selection);
}

/*
 * Draws a caret that covers the next character, in kana input: the block in
 * the caret's colour with rounded corners, and over it the line's characters
 * in the ground's colour, clipped to it, so that the character stands
 * reversed.  x and baseline are where the whole line was drawn.
 */
static inline void
keiui_caret_block_draw(
	const struct kl_style *style,
	const struct kl_rect *block,
	const char *text,
	size_t length,
	int x,
	int baseline,
	unsigned size,
	uint32_t ground,
	uint32_t ink)
{
	/* The block, then the line in the ground's colour, only within it. */
	kl_canvas_clip_push(style->canvas, block);
	kl_canvas_round(style->canvas, (float)block->x, (float)block->y, (float)block->width, (float)block->height, 1.5f, ground);
	(void)kl_text_draw(style->text, style->canvas, x, baseline, text, length, size, 0, ink);
	kl_canvas_clip_pop(style->canvas);
}

/* Tells whether the keys of the window the widgets are on type kana (ui.c); 0 before the window is tied. */
int keiui_ui_kana(const struct kl_ui *ui);

/* Notes that the focused widget being drawn takes text from an input method, with its caret's rectangle in the window, whether it is secret, and its text with the caret's and the anchor's offsets (NULL for none; never kept for a secret one) (ui.c). */
void keiui_ui_text_caret(struct kl_ui *ui, const struct kl_rect *caret, int secret, const char *text, size_t cursor, size_t anchor);

/* Gives the focused widget's text around its caret in the frame shown, with the offsets in it, or NULL (ui.c). */
const char *keiui_ui_surrounding(const struct kl_ui *ui, size_t *cursor, size_t *anchor);

/* Tells whether a commit or a deletion that no widget took yet waits (ui.c). */
int keiui_ui_text_waiting(const struct kl_ui *ui);

/* Copies the part of a text around its caret that fits a room, cut at characters' starts; returns where it starts (ui.c). */
size_t keiui_text_cut(const char *text, size_t *cursor, char *part, size_t size, size_t *part_length);

/* Takes Enter and Space pressed while a widget had the focus (ui.c): 1 when one was pressed (the other keys stay for the application). */
int keiui_ui_take_activate(struct kl_ui *ui, uint32_t id, uint32_t index);

/* Reports the widget with the focus (ui.c): 1 with its id and index, 0 when none has it. */
int keiui_ui_focused(const struct kl_ui *ui, uint32_t *id, uint32_t *index);

/* Tells whether the focus's ring shows (ui.c): the keyboard moved the focus, not a click, a tap or the application. */
int keiui_ui_focus_ring(const struct kl_ui *ui);

/*
 * Notes the on-screen keyboard's inset a window heard (ui.c, from
 * window.c): the window's size, the covered widths from its
 * right and bottom edges, the reason, and the caret's rectangle in the
 * window as the application last told it (kl_window_text_cursor; height 0
 * when it has not).  The next kl_ui_end of each window's input keeps its
 * text view's caret in sight (the library runs on one thread).
 */
void keiui_ui_inset_note(uint32_t width, uint32_t height, int right, int bottom, unsigned reason, const int32_t *caret);

/* Begins a finger's drag of a named end's handle (text-touch.c; KL_TEXT_HANDLE_ANCHOR or _CARET), at a point of the view's content. */
void keiui_text_touch_hold(struct kl_text_touch *touch, int end, double x, double y);

/* Computes self-scroll speed near a text view's edges at the given scale (in 96ths). */
int keiui_text_touch_edge(const struct kl_text_touch *touch, const struct kl_scroll *scroll, double *vx, double *vy, unsigned scale);

/* Marks that kl_ui_window_input scaled input into logical units on this UI state. */
void keiui_ui_mark_window_input(struct kl_ui *ui);

/* Reports the window the widgets' input is tied to, NULL before one is (ui.c). */
struct kl_window *keiui_ui_window(const struct kl_ui *ui);

/* Gives a key with the text the compositor's keymap gives it, which a text widget types, as kl_ui_key does (ui.c). */
int keiui_ui_key_mapped(struct kl_ui *ui, const struct kl_window_event *event);

/*
 * Gives a window's pointer motion or the pointer's leaving to the widgets
 * as kl_ui_window_input does (text-input.c), and reports 1 when the next
 * frame draws differently for it (another widget lit or darkened, or a
 * held widget following the pointer), 0 when nothing shows the change.
 */
int keiui_ui_window_pointer(struct kl_ui *ui, const struct kl_window_event *event);

/* Reports the time of the frame being drawn (ui.c, the time kl_ui_begin was given). */
uint64_t keiui_ui_now(const struct kl_ui *ui);

/* Draws a button that is one of several under an id (widgets.c; a dialog's) and reports 1 when it was pressed. */
int keiui_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, uint32_t index, const struct kl_rect *rect, const char *label, unsigned flags);

/* The line pictures, from KL_ICON_TILES on (icons-line.c). */
void keiui_icon_line_draw(struct kl_canvas *canvas, enum kl_icon icon, float x, float y, float size, kl_color color);

/* Reports how wide the characters of a string from start to *end are as they are set in the whole string, *end moved past one it stood inside of (text.c). */
int keiui_text_part(struct kl_text *text, const char *string, size_t length, size_t start, size_t *end, unsigned pixels, int bold);

/*
 * A mask and a picture placed in a canvas's pixels whatever its scale
 * (canvas.c), for the text drawn at a scale's size (text.c).
 */
void keiui_canvas_mask_pixels(struct kl_canvas *canvas, int x, int y, const uint8_t *mask, int width, int height, size_t stride, kl_color color);
void keiui_canvas_image_pixels(struct kl_canvas *canvas, const struct kl_image *image, float x, float y, float width, float height, float radius, float opacity);

/*
 * The fingers' selection of a field or a text area, one a window's input
 * (kl_ui keeps it from kl_ui_create to kl_ui_destroy).  A double tap of a
 * finger puts the focused field in it; kl_ui records the handles and the
 * bar over the field in kl_ui_end and carries the fingers on them out.
 *
 * The view's answers come from the field's own copy kept here (field or
 * area, and for a text area its lines in layout), never from the
 * application's memory between frames: the field is drawn each frame,
 * compares its text with the copy (another text set by the application
 * ends the mode) and copies itself again.  scroll is the content's scroll
 * the handles' drag moves near the view's edges; it is made with the input
 * and lives as long, as the records of the frame shown point at it.
 */
#define KEIUI_SELECT_FIELD	1
#define KEIUI_SELECT_AREA	2

/*
 * The bar's calls (text-bar.c), given to kl_ui by the widget that begins
 * the fingers' selection, so that ui.c does not link the bar's drawing and
 * text (a window's input without fields does not need them).
 */
struct keiui_bar_calls {
	unsigned (*buttons)(unsigned facts);
	int (*layout)(struct kl_text_bar *bar, struct kl_text *text, unsigned buttons, const struct kl_rect *selection, const struct kl_rect *visible, const struct kl_rect *bounds);
	unsigned (*hit)(struct kl_ui *ui, uint32_t id, const struct kl_text_bar *bar, unsigned *held);
	void (*draw)(const struct kl_text_bar *bar, const struct kl_style *style, unsigned held);
};

/* The bar's calls of text-bar.c. */
extern const struct keiui_bar_calls keiui_text_bar_calls;

struct keiui_select {
	int active;
	uint32_t id;
	uint32_t index;
	const void *widget;
	int kind;
	struct kl_text_touch touch;
	const struct keiui_bar_calls *bar_calls;
	struct kl_scroll scroll;
	struct kl_rect rect;
	struct kl_rect box;
	struct kl_rect clip;
	struct kl_style style;
	struct kl_field field;
	struct kl_text_area area;
	void *layout;
	int drawn;
	size_t order;
};

/* The scrolls of the text areas of a window's input, as many as show at once. */
#define KEIUI_AREA_SCROLLS	8U

/*
 * The scroll of one text area (text-area.c), kept in kl_ui as the frame on
 * the screen points at it, never in the application's memory: the area's id
 * and widget, the scroll that fingers and the wheel move (made at its first
 * use, released with the input), and what the area was as last drawn (its
 * scroll written back, its text's length, its caret and the end of the
 * segment being converted, the composed text's length, the wrap width, its
 * height and the content's), to tell what changed since.
 */
struct keiui_area_scroll {
	int used;
	uint32_t id;
	const void *widget;
	struct kl_scroll scroll;
	int made;
	int written;
	size_t length;
	size_t caret;
	size_t focus_end;
	size_t preedit_length;
	int width;
	int height;
	int content;
};

/* Gives the scroll of a text area (ui.c), NULL when there is none for it (too many areas, or no memory). */
struct keiui_area_scroll *keiui_ui_area_scroll(struct kl_ui *ui, uint32_t id, const void *widget);

/* Gives a window's input's fingers' selection (ui.c). */
struct keiui_select *keiui_ui_select(struct kl_ui *ui);

/* Tells whether the fingers' selection is a widget's (ui.c): 1 while the widget is in the mode. */
int keiui_ui_select_owned(struct kl_ui *ui, uint32_t id, uint32_t index);

/* Puts a widget in the fingers' selection (ui.c): its id and index, its kind and its view's answers; the widget then gives its copy each frame (keiui_ui_select_drawn). */
void keiui_ui_select_begin(struct kl_ui *ui, uint32_t id, uint32_t index, int kind, const struct kl_text_view *view, const void *widget, const struct keiui_bar_calls *bar_calls);

/* Takes the fingers' selection's mode away (ui.c; the widget keeps its selection). */
void keiui_ui_select_end(struct kl_ui *ui);
unsigned keiui_ui_scale(const struct kl_ui *ui);

/* Notes that the widget in the mode was drawn in the frame being drawn, at its rectangle and text box, with its style (ui.c). */
void keiui_ui_select_drawn(struct kl_ui *ui, const struct kl_rect *rect, const struct kl_rect *box, const struct kl_style *style);

/* Tells whether the fingers' selection may begin in this window's input (kl_ui_set_text_bar). */
int keiui_ui_select_enabled(const struct kl_ui *ui);

/* Ties the window's calls the widgets ask of it (text-input.c): whether the clipboard has text, the on-screen keyboard's inset, a composed input's whole text, and what the keys type. */
void keiui_ui_set_window_extras(struct kl_ui *ui, int (*can_paste)(const struct kl_window *), void (*keyboard_inset)(const struct kl_window *, int *, int *), const char *(*preedit_text)(const struct kl_window *, const struct kl_window_event *), unsigned (*text_mode)(const struct kl_window *));

/* Gives the part two rectangles share (ui.c); 1 with it, 0 when they share no area. */
int keiui_rect_intersect(const struct kl_rect *first, const struct kl_rect *second, struct kl_rect *result);

/* The word around a position of a text (text-select.c, the fingers' word: section 2.4); start = end off a word. */
void keiui_select_word(const char *text, size_t length, size_t position, size_t *start, size_t *end);

/* Long press on a text view (text-touch.c) and on a text widget (ui.c). */
void keiui_text_touch_long_press(struct kl_text_touch *touch, double content_x, double content_y, double window_x, double window_y);
int keiui_ui_long_pressed(const struct kl_ui *ui, uint32_t id, uint32_t index, double *x, double *y);

#endif
