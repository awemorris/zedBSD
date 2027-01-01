/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Titlebar Presentation as the compositor draws and operates it (WS070 p010,
 * plan/ws070/titlebar-design.md sections 6, 7, 9 and 10).
 *
 * A window's titlebar shows, after its mark and title, the presentation its
 * client chose: its menu (menu-shell.c, the default), its controls or its
 * tabs.  The
 * controls are laid out in the room there is -- in the floating titlebar,
 * or in the system bar's application zone while the window is docked --
 * the navigation buttons on the left, the breadcrumb stretching after them,
 * the search field, view selector and other buttons on the right, and "..."
 * at the right end.  When the room runs short the breadcrumb loses its
 * leading parts, the search field becomes a button, and then the controls
 * give way to the "..." popup, the least important first.
 *
 * Tabs are pills in a strip (WS070 p011): the active one white with a fine
 * edge, the others a faint wash of the ink, a dot on one that wants
 * attention, a close button on the active one and on the one under the
 * pointer, and "+" after them when the client asks for it.  When the room
 * runs short the window's title gives way first, then the tabs narrow to a
 * least width (their titles cut in the middle), then the strip scrolls
 * between two arrows (and with the wheel), and "..." lists the tabs out of
 * sight.  Ctrl+Tab, Ctrl+Shift+Tab, Ctrl+PageUp and Ctrl+PageDown go
 * between the focused window's tabs when its menu has no such shortcut.
 * Closing a tab and a new one are the application's keys (its menu's
 * shortcuts): a terminal's shell needs Ctrl+W and Ctrl+T.
 *
 * A press on a control is taken here and the control acts on the release
 * over it, unless the press went far enough first: then it moves the
 * window, as a press on its title does (ws099-p030, BUG-178).  The search
 * field's release where it was pressed gives it the keyboard with the
 * cursor there.  On the field that has the keyboard a press puts the
 * cursor and a drag selects.  The search field, and the breadcrumb when the client asks for
 * the path to be edited, are text fields the compositor owns: while one has the
 * keyboard, the keys edit it, and the client hears the text as it changes
 * and how the editing ended.  Hits are tested against the places the
 * controls were last drawn at, so the pointer finds what the user sees.
 *
 * A client may give the field with the keyboard a list of suggestions
 * (set_suggestions, ws127-p010: Files' paths): they drop down under the
 * field, over everything, until its text changes or its editing ends.  Up
 * and Down light one, Enter or a click (a tap) on one puts its text in the
 * field (which the client then hears changed, as typing), and Esc takes
 * the list away before it would end the editing.
 *
 * The field copies, cuts and pastes itself: Ctrl+C or Ctrl+Insert,
 * Ctrl+X or Shift+Delete, and Ctrl+V or Shift+Insert, once per hold, and
 * the on-screen keyboard's tools, the clipboard's history and the window's
 * menu do the same in it (kwl_titlebar_field_edit).  A copy or cut makes
 * the selected text the compositor's own selection (clipboard.c).  A paste
 * takes the selection's text where it is, or waits for it from the source
 * without stopping the compositor, and replaces the range selected when it
 * was asked: what is typed meanwhile comes after the pasted text, and Enter
 * waits for it.  The text is made one line (field-text.c), and a paste that
 * would make the field longer than it holds changes nothing.  Ending the
 * field, the selection's change, or its source going before it has written
 * the text, gives the paste up.  The field's text is wiped when its editing
 * ends (a pasted text may be secret).  The log names no text and no length
 * unless asked for.
 */

#include "menu.h"
#include "titlebar.h"
#include "titlebar-policy.h"
#include "ime.h"
#include "key-ask.h"
#include "data.h"
#include "field-text.h"
#include "compose-text.h"
#include "line-order.h"

#include "userland/desktop/typed-log.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How many control regions one frame records, and the windows whose layout is logged. */
#define SHELL_HITS		256U
#define SHELL_LOGGED		32U

/* A control's square (floating, docked), the gaps, and the icons' size. */
#define CONTROL_SIZE		30
#define CONTROL_SIZE_DOCKED	28
#define CONTROL_GAP		4
#define GROUP_PADDING		2
#define SIDE_GAP		10
#define ICON_PIXELS		16U

/* Where a field's text starts in it: the search field's (after its magnifier) and the edited breadcrumb's. */
#define SEARCH_TEXT_INSET	30
#define CRUMB_TEXT_INSET	10

/* The block caret of kana input past the field's text: one full-width character of its size (SIZE_BAR). */
#define FIELD_EM		14

/*
 * The search field's width (and the least it shrinks to), the breadcrumb's
 * least width (the least of the field it becomes while its path is edited).
 */
#define SEARCH_WIDTH		220
#define SEARCH_LEAST		150
#define CRUMB_LEAST		120

/* The most bytes of a preedit the field keeps: the longest an input method composes. */
#define FIELD_PREEDIT_MAX	(KWL_IME_TEXT_MAX - 1U)

/* A breadcrumb part's padding, and the room of the arrow between two. */
#define CRUMB_PADDING		8
#define CRUMB_ARROW		12

/* A text label's padding (generic and primary controls). */
#define LABEL_PADDING		12

/* A tab's widest and least width, its title's padding, its close button's room, and the gap between tabs. */
#define TAB_MOST		200
#define TAB_LEAST		96
#define TAB_PADDING		12
#define TAB_CLOSE		20
#define TAB_ATTENTION		10
#define TAB_GAP			4

/* The least a window's title gives way to its tabs or its controls, and the gap between the title and them. */
#define TITLE_LEAST		56

/* The room a window's name keeps before the controls that may go into "..." do: enough to tell a document's name. */
#define TITLE_NAME		160
#define TITLE_GAP		18

/* The most tabs one window lays out. */
#define SHELL_TABS		KWL_TITLEBAR_TABS_MAX

/* The keys a field knows (evdev codes). */
#define FIELD_KEY_ESC		1U
#define FIELD_KEY_BACKSPACE	14U
#define FIELD_KEY_TAB		15U
#define FIELD_KEY_ENTER		28U
#define FIELD_KEY_A		30U
#define FIELD_KEY_C		46U
#define FIELD_KEY_V		47U
#define FIELD_KEY_X		45U
#define FIELD_KEY_Z		44U
#define FIELD_KEY_KPENTER	96U
#define FIELD_KEY_HOME		102U
#define FIELD_KEY_UP		103U
#define FIELD_KEY_DOWN		108U
#define FIELD_KEY_LEFT		105U
#define FIELD_KEY_RIGHT		106U
#define FIELD_KEY_END		107U
#define FIELD_KEY_INSERT	110U
#define FIELD_KEY_DELETE	111U

/* The modifier keys (evdev codes): a press of one leaves a held key repeating. */
#define FIELD_KEY_LEFTCTRL	29U
#define FIELD_KEY_LEFTSHIFT	42U
#define FIELD_KEY_RIGHTSHIFT	54U
#define FIELD_KEY_LEFTALT	56U
#define FIELD_KEY_CAPSLOCK	58U
#define FIELD_KEY_RIGHTCTRL	97U
#define FIELD_KEY_RIGHTALT	100U
#define FIELD_KEY_LEFTMETA	125U
#define FIELD_KEY_RIGHTMETA	126U

/* The suggestions' list: its rows' height, its padding, its least width, its gap under the field, the longest label kept. */
#define SUGGEST_ROW		28
#define SUGGEST_PADDING		6
#define SUGGEST_LEAST		280
#define SUGGEST_GAP		4
#define SUGGEST_LABEL		128U

/* The keys of the tabs (evdev codes). */
#define TAB_KEY_TAB		15U
#define TAB_KEY_PAGEUP		104U
#define TAB_KEY_PAGEDOWN	109U

/* The modifier bits of the compositor's wl_keyboard.modifiers. */
#define SEAT_SHIFT		0x01U
#define SEAT_CTRL		0x04U
#define SEAT_ALT		0x08U
#define SEAT_META		0x40U

/* The most controls one window lays out. */
#define SHELL_ITEMS		KWL_TITLEBAR_CONTROLS_MAX

/*
 * The kinds of region a frame records: a button (or a text control shown
 * as a button), a face of a segmented group, a breadcrumb's part, and a
 * text field.
 */
enum shell_kind {
	KIND_BUTTON,
	KIND_FACE,
	KIND_CRUMB,
	KIND_FIELD,
	KIND_TAB,
	KIND_TAB_CLOSE,
	KIND_NEW_TAB,
	KIND_SCROLL
};

/*
 * Where a control goes: on the left (navigation), the breadcrumb between,
 * or on the right.
 */
enum shell_side {
	SIDE_LEFT,
	SIDE_CRUMB,
	SIDE_RIGHT
};

/*
 * One region of the last frame the pointer can press: the window, whether
 * in the system bar, its kind, the control and a detail (a breadcrumb's
 * part), its rectangle on the output, and for a field where its text
 * starts.
 */
struct shell_hit {
	struct kwl_object *surface;
	unsigned docked;
	unsigned kind;
	uint32_t id;
	uint32_t detail;
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	int32_t text_x;
};

/*
 * One control as a frame lays it out: the control, its side, its width, the
 * unit it gives way with (a segmented group is one unit), whether it is
 * shown, and where it is.
 */
struct shell_item {
	const struct kwl_titlebar_control *control;
	unsigned side;
	unsigned unit;
	unsigned shown;
	int32_t width;
	int32_t x;
};

/*
 * One tab as a frame lays it out: the tab, the width it would like, whether
 * it is shown, and where it is and how wide.
 */
struct shell_tab {
	const struct kwl_titlebar_tab *tab;
	int32_t natural;
	unsigned shown;
	int32_t x;
	int32_t width;
};

/*
 * A tab strip as a frame lays it out: whether it scrolls (with its arrows),
 * the first tab shown and how many, whether "+" and "..." are there, and
 * where the tabs start.
 */
struct shell_strip {
	unsigned scrolling;
	unsigned first;
	unsigned shown;
	unsigned new_button;
	unsigned overflow;
	int32_t start;
};

/*
 * A text field the compositor owns: the window and the control (NULL when none
 * has the keyboard), whether it edits a breadcrumb's path, and the text
 * with its cursor and the other end of its selection (byte offsets on
 * character boundaries).  box is where the field was last drawn (on the
 * output, box_known once it was), under which its suggestions drop down.
 * preedit is what the input method composes in it, drawn at the cursor and
 * not part of the text; empty for none.  preedit_range is where the input
 * method's cursor or the segment being converted is in it
 * (artwork/compose.h).  scroll is the byte
 * offset of the first character shown (on a character boundary): a text
 * wider than the field scrolls so that the cursor stays in sight (a long
 * URL).  shown is the offset after the last character shown when the field
 * was last drawn, 0 when it has not been: a click finds its place in the
 * line from scroll to there.  given is the text the client gave it: while
 * the field still has just that, a new one takes its place.  most is the
 * most bytes the field holds, which the client of its window decides
 * (kwl_titlebar_text_max).
 */
struct shell_field {
	struct kwl_object *surface;
	uint32_t id;
	unsigned edit;
	char text[KWL_TITLEBAR_TEXT_MAX + 1U];
	size_t most;
	size_t length;
	size_t cursor;
	size_t anchor;
	unsigned box_known;
	int32_t box_x;
	int32_t box_y;
	int32_t box_width;
	int32_t box_height;
	char preedit[FIELD_PREEDIT_MAX + 1U];
	struct ka_compose_range preedit_range;
	size_t scroll;
	size_t shown;
	char given[KWL_TITLEBAR_TEXT_MAX + 1U];
};

/*
 * A paste into the field that waits for its text from the selection's source
 * (clipboard.c): whether one does, whether Enter was pressed meanwhile (so
 * the field is submitted once the text is in), and the range of the field's
 * text it replaces, which the edits made meanwhile move.
 */
struct shell_paste {
	unsigned waiting;
	unsigned submit;
	size_t start;
	size_t end;
};

/*
 * The suggestions of the field with the keyboard (ws127-p010): how many
 * (0: no list shown), the one lit by Up and Down (-1 for none), each one's
 * label and the text it puts in the field, and where the list was last
 * drawn (rows from y, each SUGGEST_ROW high; logged once the list's place
 * is in the log for the tests).  They belong to the field and
 * go when its text changes or its editing ends.
 */
struct shell_suggestions {
	size_t count;
	int lit;
	char labels[KWL_TITLEBAR_SUGGESTIONS_MAX][SUGGEST_LABEL];
	char texts[KWL_TITLEBAR_SUGGESTIONS_MAX][KWL_TITLEBAR_TEXT_MAX + 1U];
	unsigned drawn;
	unsigned logged;
	int32_t x;
	int32_t y;
	int32_t width;
};

/* The last layout logged for a window and place (a checksum), so a layout is logged once. */
struct shell_logged {
	struct kwl_object *surface;
	unsigned docked;
	uint32_t checksum;
};

/*
 * The presentation's state: the regions of the last frame, the press in
 * progress (pressing is 0 when none), where and by what it was pressed,
 * whether it is a press on the search field that waits to be a click or a
 * move, or one on the field with the keyboard that selects, the text field
 * with the keyboard, a key whose press the field took (so its release is
 * taken too), the field's suggestions and whether a press on one waits
 * for its release (which is taken too), and the layouts logged.
 *
 * repeat_key is the key the field repeats while it is held (0 for none,
 * ws074-p229): after the keyboards' delay and then at their rate, as the
 * compositor tells the applications to repeat (wl_keyboard.repeat_info), it
 * is pressed again at repeat_next (kwl_milliseconds' clock); repeat_count
 * counts the presses again of one hold, for its log line.
 */
struct shell_titlebar {
	struct shell_hit hits[SHELL_HITS];
	unsigned hit_count;
	struct shell_hit pressed;
	unsigned pressing;
	int32_t press_x;
	int32_t press_y;
	enum kwl_contact_source press_source;
	unsigned waiting;
	unsigned selecting;
	struct shell_field field;
	uint64_t field_focus_ms;
	struct shell_suggestions suggestions;
	unsigned suggestion_pressed;
	uint32_t eaten_key;
	uint32_t repeat_key;
	uint64_t repeat_next;
	unsigned repeat_count;
	struct shell_paste paste;
	uint32_t clip_key;
	struct shell_logged logged[SHELL_LOGGED];
};

/*
 * The one compositor's titlebar presentation.  The compositor runs one server per
 * process; the zero value is "nothing drawn, nothing pressed, no field".
 */
static struct shell_titlebar shell_titlebar;

/*
 * A line of the field's text being built (the text drawn with its preedit, or
 * a paste's one line), too large for the stack.  Only the event loop's thread
 * uses it, each use builds and wipes it (a text may be secret), and nothing
 * is kept in it from one call to the next.
 */
static char shell_field_line[KWL_TITLEBAR_TEXT_MAX + FIELD_PREEDIT_MAX + 1U];

/*
 * The timer of the field's held key: armed for the next press again while
 * a key repeats (shell_repeat_start, then each press for the next).  A
 * repeat that ended meanwhile leaves it armed; it then fires once and
 * finds nothing held.  Readied by the first repeat; the event loop's
 * thread's alone.
 */
static struct kwl_timer shell_repeat_timer;

static unsigned shell_mode(struct kwl_object *surface, struct kwl_titlebar_model **model, struct kwl_object **titlebar);
static unsigned shell_layout(struct kwl_server *server, struct kwl_object *surface, const struct kwl_titlebar_state *state, unsigned docked, const struct kwl_menu_area *area, unsigned has_menu, struct shell_item *items, int32_t *crumb_width, unsigned *overflow, unsigned *compact_search);
static int32_t shell_controls_need(struct kwl_server *server, struct kwl_object *surface, const struct kwl_titlebar_model *model, int32_t *giving, unsigned *crumb);
static int32_t shell_controls_spare(struct kwl_server *server, struct kwl_object *surface, const struct kwl_titlebar_model *model, int32_t room);
static int32_t shell_title_closer(const struct shell_item *items, unsigned count);
static unsigned shell_has_menu(struct kwl_object *surface);
static unsigned shell_crumb_field(struct kwl_object *surface, const struct kwl_titlebar_control *control);
static unsigned shell_field_held(struct kwl_object *surface, const struct kwl_titlebar_control *control);
static unsigned shell_crumb_boxed(struct kwl_object *surface, uint32_t id);
static void shell_draw_crumb_box(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, unsigned docked, const struct kwl_titlebar_control *control, int32_t x, int32_t y, int32_t width, int32_t size, const float *ink, float fade, unsigned recording);
static int32_t shell_crumb_least(struct kwl_server *server, struct kwl_object *surface, const struct kwl_titlebar_control *control);
static int32_t shell_narrow_search(struct shell_item *items, unsigned count, unsigned compact_search, int32_t lacking);
static int32_t shell_item_width(struct kwl_server *server, const struct kwl_titlebar_control *control, int32_t size, unsigned compact_search);
static unsigned shell_side(const struct kwl_titlebar_control *control);
static int32_t shell_crumb_full(struct kwl_server *server, const struct kwl_titlebar_control *control);
static void shell_draw_controls(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, unsigned docked, const struct kwl_menu_area *area, const float *ink, float fade);
static void shell_draw_button(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, unsigned docked, const struct kwl_titlebar_control *control, int32_t x, int32_t y, int32_t width, int32_t size, unsigned kind, const float *ink, float fade, unsigned recording);
static void shell_draw_search(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, unsigned docked, const struct kwl_titlebar_control *control, int32_t x, int32_t y, int32_t width, int32_t size, const float *ink, float fade, unsigned recording);
static void shell_draw_crumbs(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, unsigned docked, const struct kwl_titlebar_control *control, int32_t x, int32_t y, int32_t width, int32_t size, const float *ink, float fade, unsigned recording);
static void shell_draw_field_text(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t baseline, int32_t width, const float *ink, float fade);
static void shell_field_scroll(struct kwl_server *server, int32_t room);
static size_t shell_field_end(struct kwl_server *server, int32_t width);
static int32_t shell_field_block_width(struct kwl_server *server);
static void shell_draw_field_block(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t baseline, int32_t width, const float *ink);
static int32_t shell_field_char_width(struct kwl_server *server, size_t at, size_t *next);
static void shell_draw_progress(struct kwl_server *server, struct kwl_list *command, const struct kwl_titlebar_control *control, int32_t x, int32_t y, int32_t size, float fade);
static int32_t shell_tab_natural(struct kwl_server *server, const struct kwl_titlebar_tab *tab);
static int32_t shell_tabs_need(struct kwl_server *server, struct kwl_object *surface, const struct kwl_titlebar_model *model);
static unsigned shell_tabs_layout(struct kwl_server *server, struct kwl_titlebar_model *model, const struct kwl_menu_area *area, int32_t size, unsigned has_menu, struct shell_tab *tabs, struct shell_strip *strip);
static void shell_draw_tabs(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, unsigned docked, const struct kwl_menu_area *area, const float *ink, float fade);
static void shell_draw_tab(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, unsigned docked, const struct shell_tab *tab, int32_t y, int32_t size, const float *ink, float fade, unsigned recording, int32_t *close_x);
static void shell_act_tabs(struct kwl_server *server, const struct shell_hit *hit, struct kwl_titlebar_model *model, struct kwl_object *titlebar);
static void shell_log_strip(struct kwl_object *surface, unsigned docked, const struct shell_tab *tabs, unsigned count, const int32_t *closes, int32_t y, int32_t size, const int32_t *buttons, uint32_t checksum);
static unsigned shell_icon(uint32_t role);
static int shell_hovered(struct kwl_server *server, int32_t x, int32_t y, int32_t width, int32_t height);
static void shell_draw_drop_part(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, uint32_t id, uint32_t detail, int32_t x, int32_t y, int32_t width, int32_t size, float fade);
static void shell_add_hit(struct kwl_object *surface, unsigned docked, unsigned kind, uint32_t id, uint32_t detail, int32_t x, int32_t y, int32_t width, int32_t height);
static void shell_add_field(struct kwl_object *surface, unsigned docked, uint32_t id, int32_t x, int32_t y, int32_t width, int32_t height, int32_t text_x);
static void shell_release(struct kwl_server *server);
static size_t shell_field_at(struct kwl_server *server, int32_t text_x, int32_t x);
static const struct shell_hit *shell_hit_at(int32_t x, int32_t y);
static void shell_act(struct kwl_server *server, const struct shell_hit *hit);
static void shell_focus(struct kwl_server *server, struct kwl_object *surface, const struct kwl_titlebar_control *control, unsigned edit, unsigned raise);
static void shell_field_done(struct kwl_server *server, uint32_t how);
static void shell_field_drop(struct kwl_server *server, const char *why);
static int shell_field_press(struct kwl_server *server, uint32_t key);
static unsigned shell_field_operation(uint32_t key, uint32_t modifiers);
static void shell_field_edit(struct kwl_server *server, unsigned operation);
static int shell_field_copy(struct kwl_server *server);
static void shell_field_paste(struct kwl_server *server);
static size_t shell_paste_put(struct kwl_server *server, const char *text, size_t length);
static void shell_paste_drop(struct kwl_server *server);
static void shell_paste_follow(size_t start, size_t end, size_t length);
static void shell_field_log(const char *what, size_t bytes);
static void shell_wipe(char *bytes, size_t length);
static void shell_repeat_start(struct kwl_server *server, uint32_t key);
static void shell_repeat_stop(void);
static void shell_repeat_fired(void *context, struct kwl_timer *timer);
static unsigned shell_key_modifier(uint32_t key);
static unsigned shell_key_repeats(uint32_t key);
static void shell_field_changed(struct kwl_server *server);
static void shell_field_give(const char *text);
static void shell_field_follow(struct kwl_server *server, const struct kwl_titlebar_control *control);
static void shell_field_insert(const char *text, size_t length);
static void shell_field_erase(int forward);
static size_t shell_field_step(size_t at, int step);
static void shell_suggest_clear(struct kwl_server *server);
static int shell_suggest_at(int32_t x, int32_t y);
static int32_t shell_suggest_place(const struct kwl_server *server);
static void shell_suggest_apply(struct kwl_server *server, int index);
static void shell_log_layout(struct kwl_object *surface, unsigned docked, const struct shell_item *items, unsigned count, int32_t y, int32_t size, int32_t overflow_x, uint32_t checksum);
static uint32_t shell_mix(uint32_t checksum, uint32_t value);
static void shell_colour(float *colour, const float *ink, float alpha);
static void shell_ground(const struct kwl_server *server, float alpha, float *ground);
static void shell_lit_ground(struct kwl_server *server, unsigned pressed, float fade, float *ground);

/*
 * Starts a frame: the controls are hit-tested where this frame draws them.
 */
void
kwl_titlebar_frame(
	struct kwl_server *server)
{
	/* The server is the one this file's state belongs to. */
	(void)server;

	/* The last frame's places are forgotten. */
	shell_titlebar.hit_count = 0;
}

/*
 * Tells how wide a window's title may be drawn: the menu's share in menu
 * mode, a fifth of the room with controls or tabs, more when nothing else
 * can use what is left, less when they would not fit beside it (the title
 * gives way first, down to its least).
 */
int32_t
kwl_titlebar_title_limit(
	struct kwl_server *server,
	struct kwl_object *surface,
	int32_t available)
{
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	int32_t limit;
	int32_t giving;
	int32_t least;
	int32_t name;
	int32_t need;
	unsigned crumb;
	unsigned mode;

	/* In menu mode, the menu decides. */
	mode = shell_mode(surface, &model, &titlebar);
	if (mode == KWL_TITLEBAR_MENU) {
		limit = kwl_menu_title_limit(server, surface, available);
		return limit;
	}

	/*
	 * Otherwise the controls or the tabs take most of the room; the title is
	 * the window's name, a fifth of it, and the room they would like.
	 */
	limit = available / 5;
	giving = 0;
	crumb = 0;
	if (mode == KWL_TITLEBAR_TABS) {
		need = shell_tabs_need(server, surface, model);
	} else if (mode == KWL_TITLEBAR_CONTROLS) {
		need = shell_controls_need(server, surface, model, &giving, &crumb);
	} else {
		return limit;
	}

	/* Controls or tabs that fit as they would like leave the title its fifth, or all that is left when no path or tab can use it. */
	if (available - TITLE_GAP - need >= limit) {
		if (mode == KWL_TITLEBAR_CONTROLS && crumb == 0U)
			limit = available - TITLE_GAP - need;
		return limit;
	}

	/*
	 * Otherwise the title gives them its room, down to its least (never more
	 * than the fifth), before any control gives way (ws074-p229: the
	 * browser's address field in a narrow window).  The controls of the
	 * second rank and the search field's width give way before the name is
	 * too short to tell (they stay in "...").
	 */
	least = TITLE_LEAST;
	if (least > limit)
		least = limit;
	name = TITLE_NAME;
	if (name > limit)
		name = limit;
	limit = available - TITLE_GAP - need;
	if (limit < name) {
		limit += giving;
		if (limit > name)
			limit = name;
	}

	/* Never less than its least. */
	if (limit < least)
		limit = least;

	/* The room no control can use once some have gone into "..." is the title's again. */
	if (mode == KWL_TITLEBAR_CONTROLS && crumb == 0U)
		limit += shell_controls_spare(server, surface, model, available - TITLE_GAP - limit);

	/* Succeeded: the title's share beside the controls or the tabs. */
	return limit;
}

/*
 * Draws a window's presentation in the area after its title (in its
 * titlebar, or in the system bar when docked): its menu, or its controls.
 */
void
kwl_titlebar_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	unsigned docked,
	const struct kwl_menu_area *area,
	const float *ink,
	float fade)
{
	enum kwl_titlebar_focus_verdict verdict;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	unsigned mode;
	int has_keyboard;

	/* The window's mode. */
	mode = shell_mode(surface, &model, &titlebar);

	/*
	 * A focus the client asked for is taken now that the controls are drawn,
	 * if its window has the keyboard; a window the user has left does not get
	 * its field selected back, and a new window waits for the keyboard.
	 */
	if (model != NULL) {
		has_keyboard = server->focus == surface;
		if (model->focus_id != 0U) {
			verdict = kwl_titlebar_focus_verdict(has_keyboard, model->keyboard_seen);
			if (verdict == KWL_TITLEBAR_FOCUS_RUN)
				shell_focus(server, surface, kwl_titlebar_control(&model->shown, model->focus_id), model->focus_mode, 0U);
			if (verdict == KWL_TITLEBAR_FOCUS_DROP)
				printf("KWL TITLEBAR focus dropped client=%llu surface=%u id=%u\n", (unsigned long long)surface->client->number, surface->id, model->focus_id);
			if (verdict != KWL_TITLEBAR_FOCUS_KEEP)
				model->focus_id = 0;
		}
		if (has_keyboard != 0)
			model->keyboard_seen = 1U;
	}

	/* A field of a window that shows no controls any more stops being edited. */
	if (mode != KWL_TITLEBAR_CONTROLS && shell_titlebar.field.surface == surface)
		shell_field_done(server, KWL_TEXT_LEFT);

	/* The menu mode is the menus' to draw. */
	if (mode == KWL_TITLEBAR_MENU) {
		kwl_menu_draw_bar(server, command, surface, docked, area, ink, fade);
		return;
	}

	/* The controls, or the tabs. */
	if (mode == KWL_TITLEBAR_CONTROLS) {
		shell_draw_controls(server, command, surface, docked, area, ink, fade);
	} else if (mode == KWL_TITLEBAR_TABS) {
		shell_draw_tabs(server, command, surface, docked, area, ink, fade);
	}
}

/*
 * Handles a pointer button for the controls: a left press on one is taken
 * and the control acts on the release over it, or moves the window when it
 * goes far enough first (kwl_titlebar_motion); the search field's release
 * gives it the keyboard; a press on the field with the
 * keyboard puts its cursor; a press elsewhere ends the editing of a field.
 * Returns 1 when the button was the controls'.
 */
int
kwl_titlebar_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	const struct shell_hit *hit;
	struct shell_field *field;
	struct kwl_object *top;
	int suggestion;

	/* Only the left button. */
	if (button != KWL_BUTTON_LEFT)
		return 0;

	/* The release of a press on a suggestion is taken too. */
	if (state == 0U && shell_titlebar.suggestion_pressed != 0U) {
		shell_titlebar.suggestion_pressed = 0;
		return 1;
	}

	/* A release ends the press, and acts when it is over the pressed region. */
	if (state == 0U) {
		if (shell_titlebar.pressing == 0U)
			return 0;
		shell_release(server);
		return 1;
	}

	/* A press on a suggestion submits its text immediately (without re-querying). */
	suggestion = shell_suggest_at(server->pointer_x, server->pointer_y);
	if (suggestion >= 0) {
		size_t length = strlen(shell_titlebar.suggestions.texts[suggestion]);
		if (length > shell_titlebar.field.most)
			length = shell_titlebar.field.most;
		memcpy(shell_titlebar.field.text, shell_titlebar.suggestions.texts[suggestion], length);
		shell_titlebar.field.text[length] = '\0';
		shell_titlebar.field.length = length;
		shell_titlebar.field.cursor = length;
		shell_titlebar.field.anchor = length;
		shell_titlebar.suggestion_pressed = 1;

		/* What was composed does not join the chosen text when the field ends. */
		shell_titlebar.field.preedit[0] = '\0';

		/* Choosing a suggestion is the person's press in the field's window (key-ask.c). */
		if (shell_titlebar.field.surface != NULL)
			kwl_key_ask_pressed(shell_titlebar.field.surface);

		/* The field's text goes to its window. */
		shell_field_done(server, KWL_TEXT_SUBMITTED);
		return 1;
	}

	/* A press on a control is taken. */
	hit = shell_hit_at(server->pointer_x, server->pointer_y);

	/*
	 * A floating titlebar's control counts only where its window is the one
	 * on top: another window's title bar, body or frame over it takes the
	 * press (BUG-121: the frame's band of a window above, where the pointer
	 * shows the resize arrow, raised the window under it instead).
	 */
	if (hit != NULL && hit->docked == 0U) {
		top = kwl_glass_window_at(server, server->pointer_x, server->pointer_y);
		if (top != hit->surface)
			hit = NULL;
	}

	/* No control of a window on top is under the press. */
	if (hit == NULL) {
		struct kwl_titlebar_model *focus_model;
		struct kwl_object *focus_titlebar;

		/* Dismiss any client menu on the focused titlebar when clicking elsewhere. */
		if (server->focus != NULL &&
		    shell_mode(server->focus, &focus_model, &focus_titlebar) == KWL_TITLEBAR_CONTROLS)
			kwl_titlebar_send_activated(focus_titlebar, 0U, 0U, "dismiss");

		/* A press anywhere but on the field ends its editing, and goes on to what it is on. */
		if (shell_titlebar.field.surface != NULL)
			shell_field_done(server, KWL_TEXT_LEFT);
		return 0;
	}

	/* Dismiss client menus when pressing any titlebar control other than KL_CONTROL_MENU. */
	{
		struct kwl_titlebar_model *hit_model;
		struct kwl_object *hit_titlebar;
		const struct kwl_titlebar_control *hit_control;

		if (shell_mode(hit->surface, &hit_model, &hit_titlebar) == KWL_TITLEBAR_CONTROLS) {
			hit_control = kwl_titlebar_control(&hit_model->shown, hit->id);
			if (hit_control == NULL || hit_control->role != KWL_CONTROL_MENU)
				kwl_titlebar_send_activated(hit_titlebar, 0U, 0U, "dismiss");
		}
	}

	/* A press outside the field (on another control, or on another window's field of the same ID) ends its editing too. */
	if (shell_titlebar.field.surface != NULL &&
	    (hit->kind != KIND_FIELD || hit->surface != shell_titlebar.field.surface || hit->id != shell_titlebar.field.id))
		shell_field_done(server, KWL_TEXT_LEFT);

	/* A press on a window's title bar is the person's press there: a program refused asks again after it (key-ask.c). */
	kwl_key_ask_pressed(hit->surface);

	/* The window of a floating titlebar comes to the top; the press waits for its release. */
	if (hit->docked == 0U)
		kwl_glass_raise(server, hit->surface);
	shell_titlebar.pressed = *hit;
	shell_titlebar.pressing = 1;
	shell_titlebar.press_x = server->pointer_x;
	shell_titlebar.press_y = server->pointer_y;
	shell_titlebar.press_source = server->shell_source;
	shell_titlebar.waiting = 0;
	shell_titlebar.selecting = 0;
	server->dirty = 1;

	/*
	 * Buttons (such as the menu, back, forward, reload, tab close) do not
	 * start a window move on drag, so a tap-and-move right after opening a
	 * menu moves the pointer into the menu instead of dragging the window.
	 */
	if (hit->kind == KIND_BUTTON || hit->kind == KIND_FACE ||
	    hit->kind == KIND_TAB_CLOSE || hit->kind == KIND_NEW_TAB ||
	    hit->kind == KIND_SCROLL)
		return 1;

	/*
	 * Any other control than a field waits to be a click or a move, as the
	 * search field does: a press anywhere on the title bar that goes far
	 * enough moves the window (BUG-178, ws099-p030).
	 */
	if (hit->kind != KIND_FIELD) {
		shell_titlebar.waiting = 1;
		return 1;
	}

	/*
	 * The search field without the keyboard—or pressed again right after
	 * taking focus (e.g. touchpad tap-and-drag)—waits to be a click or a
	 * window move rather than starting text selection immediately.
	 */
	field = &shell_titlebar.field;
	if (field->surface != hit->surface ||
	    field->id != hit->id ||
	    kwl_milliseconds() - shell_titlebar.field_focus_ms < 500U) {
		shell_titlebar.waiting = 1;
		return 1;
	}

	/* Succeeded: on the field with the keyboard the cursor goes to the press, and a drag selects from there. */
	field->cursor = shell_field_at(server, hit->text_x, server->pointer_x);
	field->anchor = field->cursor;
	shell_titlebar.selecting = 1;
	return 1;
}

/*
 * Follows the pointer while a press on a control waits or one on the search
 * field selects: a waiting press that goes far enough moves the window
 * (shell.c) from the pressed point, and a selecting one moves the field's
 * cursor, its selection's other end staying where it was pressed.  Returns
 * 1 when the motion is the control's.
 */
int
kwl_titlebar_motion(
	struct kwl_server *server)
{
	struct shell_field *field;
	struct shell_hit pressed;
	size_t cursor;
	int moved;

	/* Only a press on a control. */
	if (shell_titlebar.pressing == 0U)
		return 0;

	/* A press whose release went elsewhere (a screen that opened over it) is over. */
	if ((server->buttons_down & 1U) == 0U) {
		shell_titlebar.pressing = 0;
		shell_titlebar.waiting = 0;
		shell_titlebar.selecting = 0;
		return 0;
	}

	/* A selecting press moves the cursor under the pointer (its field must still have the keyboard). */
	pressed = shell_titlebar.pressed;
	field = &shell_titlebar.field;
	if (shell_titlebar.selecting != 0U) {
		if (field->surface != pressed.surface || field->id != pressed.id)
			return 1;
		cursor = shell_field_at(server, pressed.text_x, server->pointer_x);
		if (cursor != field->cursor)
			server->dirty = 1;
		field->cursor = cursor;
		return 1;
	}

	/* Any other press but a waiting one lets the motion go on. */
	if (shell_titlebar.waiting == 0U)
		return 0;

	/* Not far enough yet: the press keeps the pointer. */
	moved = kwl_glass_press_moved(server, shell_titlebar.press_x, shell_titlebar.press_y, shell_titlebar.press_source);
	if (!moved)
		return 1;

	/* The press is no click any more: end any field editing and move the window. */
	shell_titlebar.pressing = 0;
	shell_titlebar.waiting = 0;
	if (shell_titlebar.field.surface != NULL)
		shell_field_done(server, KWL_TEXT_LEFT);
	server->dirty = 1;
	printf("KWL TITLEBAR press moves client=%llu surface=%u id=%u docked=%u\n", (unsigned long long)pressed.surface->client->number, pressed.surface->id, pressed.id, pressed.docked);
	kwl_glass_press_move(server, pressed.surface, pressed.docked, shell_titlebar.press_x, shell_titlebar.press_y);

	/* Succeeded: the motion goes on to the move (shell.c). */
	return 0;
}

/*
 * Handles a key for a field with the keyboard: the keys edit it, Enter,
 * Esc and Tab end it, and Down without suggestions ends it and goes on to
 * the window.  Keys with Alt or Super, and Ctrl keys other than the
 * editing ones, go on (to the compositor's shortcuts and the menus).  A key
 * the field took repeats while it is held (shell_repeat_fired).  Returns 1
 * when the key was the field's.
 */
int
kwl_titlebar_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	unsigned modifier;
	int taken;

	/* The release of the key being repeated ends its repeat. */
	if (state == 0U && key == shell_titlebar.repeat_key)
		shell_repeat_stop();

	/* A held clipboard key may be pressed again once released (a virtual keyboard's release comes here only). */
	if (state == 0U && key == shell_titlebar.clip_key)
		shell_titlebar.clip_key = 0;

	/* The release of a key the field took is its too. */
	if (state == 0U) {
		if (shell_titlebar.eaten_key == 0U || key != shell_titlebar.eaten_key)
			return 0;
		shell_titlebar.eaten_key = 0;
		return 1;
	}

	/*
	 * A press of any other key than a modifier ends the repeat of the key
	 * held before, as an application's repeat does; a modifier pressed while
	 * an arrow is held (Shift, to select) leaves it repeating.
	 */
	modifier = shell_key_modifier(key);
	if (modifier == 0U)
		shell_repeat_stop();

	/* The press edits the field, moves in it or ends it; a key the field does not take goes on. */
	taken = shell_field_press(server, key);
	if (taken == 0)
		return 0;

	/* A key that edits or moves repeats while it is held. */
	if (modifier == 0U)
		shell_repeat_start(server, key);

	/* Succeeded: the key was the field's. */
	return 1;
}

/*
 * Follows a key's release before anything takes it (seat.c): the release
 * of the key the field repeats ends the repeat, whatever the release goes
 * to (a menu or App Home that opened over the field while it was held).
 */
void
kwl_titlebar_key_released(
	uint32_t key)
{
	/* A held clipboard key may be pressed again once released. */
	if (key == shell_titlebar.clip_key)
		shell_titlebar.clip_key = 0;

	/* Only the key being repeated. */
	if (shell_titlebar.repeat_key == 0U || key != shell_titlebar.repeat_key)
		return;

	/* The hold is over. */
	shell_repeat_stop();
}

/*
 * Stops editing the field with the keyboard when its control has been
 * removed or disabled (the client committed a change, titlebar.c): neither
 * takes typing.  A breadcrumb's path follows the client's text until it is
 * edited (a new tab's address comes after its field has the keyboard).
 */
void
kwl_titlebar_field_check(
	struct kwl_server *server)
{
	const struct kwl_titlebar_control *control;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	unsigned mode;

	/* Only a field with the keyboard; a window with no controls ends it when drawn. */
	if (shell_titlebar.field.surface == NULL)
		return;
	mode = shell_mode(shell_titlebar.field.surface, &model, &titlebar);
	if (mode != KWL_TITLEBAR_CONTROLS)
		return;

	/* Its control, as the window shows it now. */
	control = kwl_titlebar_control(&model->shown, shell_titlebar.field.id);
	if (control != NULL && control->enabled != 0U) {
		shell_field_follow(server, control);
		return;
	}

	/* Succeeded: the editing is over. */
	shell_field_drop(server, control != NULL ? "disabled" : "removed");
}

/*
 * Handles the tabs' keys of the focused window when it shows tabs (after
 * its menu's shortcuts, which come first): Ctrl+Tab and Ctrl+PageDown
 * activate the next tab, Ctrl+Shift+Tab and Ctrl+PageUp the one before
 * (around the ends).  Ctrl+W and Ctrl+T stay the application's (a
 * terminal's shell uses them; its menu gives its own keys for tabs).
 * Returns 1 when the key was the tabs'.
 */
int
kwl_titlebar_tab_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	const struct kwl_titlebar_state *shown;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	uint32_t modifiers;
	unsigned mode;
	unsigned count;
	unsigned active;
	unsigned index;
	unsigned shift;
	int step;

	/* Only a press, for a focused window. */
	if (state == 0U || server->focus == NULL)
		return 0;

	/* Only with Ctrl, and without Alt or Super. */
	modifiers = server->modifiers;
	if ((modifiers & SEAT_CTRL) == 0U || (modifiers & (SEAT_ALT | SEAT_META)) != 0U)
		return 0;

	/* Only for a window that shows tabs. */
	mode = shell_mode(server->focus, &model, &titlebar);
	if (mode != KWL_TITLEBAR_TABS || titlebar == NULL)
		return 0;

	/* The tabs, and the active one (count when none is). */
	shown = &model->shown;
	count = shown->tab_count;
	active = count;
	for (index = 0; index < count; index++) {
		if ((shown->tabs[index].flags & KWL_TAB_ACTIVE) != 0U && active == count)
			active = index;
	}

	/* Which way a key goes, or its request. */
	shift = 0;
	if ((modifiers & SEAT_SHIFT) != 0U)
		shift = 1;
	step = 0;
	switch (key) {
	case TAB_KEY_TAB:
		step = 1;
		if (shift != 0U)
			step = -1;
		break;
	case TAB_KEY_PAGEDOWN:
		step = 1;
		break;
	case TAB_KEY_PAGEUP:
		step = -1;
		break;
	default:
		return 0;
	}

	/* The key and its release are the tabs' even when there is no tab to go to. */
	shell_titlebar.eaten_key = key;
	server->dirty = 1;
	if (count == 0U)
		return 1;

	/* The neighbour around the ends (the first or the last when none is active). */
	if (active == count) {
		index = 0;
		if (step < 0)
			index = count - 1U;
	} else if (step > 0) {
		index = (active + 1U) % count;
	} else {
		index = (active + count - 1U) % count;
	}

	/* It is activated as its click would (the client's next commit shows it). */
	if (index != active)
		kwl_titlebar_send_tab(titlebar, shown->tabs[index].id, KWL_TAB_EVENT_ACTIVATED);

	/* Succeeded: the key was the tabs'. */
	return 1;
}

/*
 * Handles the wheel over a tab strip: a strip that scrolls moves one tab
 * each way a notch goes (down or right to the tabs after), as its arrows
 * would.  Returns 1 when the wheel was over a strip.
 */
int
kwl_titlebar_axis(
	struct kwl_server *server,
	int32_t vertical,
	int32_t horizontal)
{
	const struct shell_hit *hit;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	unsigned direction;
	unsigned index;
	unsigned mode;
	int32_t amount;

	/* Only over a tab strip's region (a tab, its close button, "+" or an arrow). */
	hit = shell_hit_at(server->pointer_x, server->pointer_y);
	if (hit == NULL)
		return 0;
	if (hit->kind != KIND_TAB && hit->kind != KIND_TAB_CLOSE && hit->kind != KIND_NEW_TAB && hit->kind != KIND_SCROLL)
		return 0;
	mode = shell_mode(hit->surface, &model, &titlebar);
	if (mode != KWL_TITLEBAR_TABS)
		return 0;

	/* The way it goes: the vertical wheel, or else the horizontal one. */
	amount = vertical;
	if (amount == 0)
		amount = horizontal;
	if (amount == 0)
		return 1;
	direction = 0;
	if (amount > 0)
		direction = 1;

	/* The strip moves only while its arrow that way is live (drawn and recorded this frame). */
	for (index = 0; index < shell_titlebar.hit_count; index++) {
		if (shell_titlebar.hits[index].surface != hit->surface || shell_titlebar.hits[index].docked != hit->docked)
			continue;
		if (shell_titlebar.hits[index].kind != KIND_SCROLL || shell_titlebar.hits[index].detail != direction)
			continue;

		/* One tab that way (the layout keeps it within the tabs). */
		if (direction == 0U && model->tab_first > 0U)
			model->tab_first--;
		if (direction != 0U)
			model->tab_first++;
		printf("KWL TITLEBAR strip scroll client=%llu surface=%u first=%u by=wheel\n", (unsigned long long)hit->surface->client->number, hit->surface->id, model->tab_first);
		server->dirty = 1;
		break;
	}

	/* The wheel was the strip's. */
	return 1;
}

/*
 * Finds the part of a breadcrumb at a point, where the last frame drew it,
 * for a drag and drop (data.c): its window, the window's titlebar, the
 * control and the part.  A floating titlebar counts only where its window
 * is the one on top.  Returns 1 when there is one.
 */
int
kwl_titlebar_drop_at(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	struct kwl_object **surface,
	struct kwl_object **titlebar,
	uint32_t *id,
	uint32_t *detail)
{
	const struct shell_hit *hit;
	struct kwl_titlebar_model *model;
	struct kwl_object *top;
	unsigned mode;

	/* A breadcrumb's part under the point. */
	hit = shell_hit_at(x, y);
	if (hit == NULL || hit->kind != KIND_CRUMB)
		return 0;

	/* A floating one covered by another window is not there. */
	if (hit->docked == 0U) {
		top = kwl_glass_window_at(server, x, y);
		if (top != hit->surface)
			return 0;
	}

	/* The window's titlebar, showing its controls. */
	mode = shell_mode(hit->surface, &model, titlebar);
	if (mode != KWL_TITLEBAR_CONTROLS || *titlebar == NULL)
		return 0;

	/* Succeeded: the window, the control and the part. */
	*surface = hit->surface;
	*id = hit->id;
	*detail = hit->detail;
	return 1;
}

/*
 * Carries out a hidden control chosen from the "..." popup (menu-shell.c).
 */
void
kwl_titlebar_overflow_chosen(
	struct kwl_server *server,
	struct kwl_object *surface,
	uint32_t id)
{
	const struct kwl_titlebar_control *control;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	uint32_t detail;
	unsigned mode;
	unsigned index;

	/* A tab out of sight of a tab strip is chosen as its click would. */
	mode = shell_mode(surface, &model, &titlebar);
	if (mode == KWL_TITLEBAR_TABS) {
		for (index = 0; index < model->shown.tab_count; index++) {
			if (model->shown.tabs[index].id == id)
				kwl_titlebar_send_tab(titlebar, id, KWL_TAB_EVENT_ACTIVATED);
		}

		/* The tab is shown by the client's next commit. */
		server->dirty = 1;
		return;
	}

	/* The window's controls, and the control. */
	if (mode != KWL_TITLEBAR_CONTROLS)
		return;
	control = kwl_titlebar_control(&model->shown, id);
	if (control == NULL || control->enabled == 0U)
		return;

	/* A search takes the keyboard; a breadcrumb goes to its last part; any other acts. */
	if (control->role == KWL_CONTROL_SEARCH) {
		shell_focus(server, surface, control, 0U, 1U);
		return;
	}

	/* A breadcrumb goes to its last part; any other control has no detail. */
	detail = 0;
	if (control->role == KWL_CONTROL_BREADCRUMB && control->segment_count > 0U)
		detail = control->segment_count - 1U;

	/* The event. */
	kwl_titlebar_send_activated(titlebar, id, detail, "overflow");
}

/*
 * Tells the client of a window with controls that its "..." popup opened.
 */
void
kwl_titlebar_overflow_opened(
	struct kwl_object *surface)
{
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	unsigned mode;

	/* Only a window with a titlebar presentation hears it. */
	mode = shell_mode(surface, &model, &titlebar);
	if (titlebar == NULL || mode == KWL_TITLEBAR_MENU)
		return;

	/* The event. */
	kwl_titlebar_send_overflow(titlebar);
}

/*
 * Forgets an object that goes: its regions, a press or a field on its
 * window, and its logged layouts.  No event is sent.
 */
void
kwl_titlebar_forget(
	struct kwl_server *server,
	struct kwl_object *object)
{
	unsigned index;
	unsigned kept;

	/* The window's regions. */
	kept = 0;
	for (index = 0; index < shell_titlebar.hit_count; index++) {
		if (shell_titlebar.hits[index].surface == object)
			continue;
		shell_titlebar.hits[kept] = shell_titlebar.hits[index];
		kept++;
	}

	/* The table keeps the others. */
	shell_titlebar.hit_count = kept;

	/* A press or a field on it. */
	if (shell_titlebar.pressed.surface == object) {
		shell_titlebar.pressing = 0;
		shell_titlebar.waiting = 0;
		shell_titlebar.selecting = 0;
	}

	/* The field on it stops being edited, without telling the client that goes; the input method stops serving it. */
	if (shell_titlebar.field.surface == object) {
		shell_paste_drop(server);
		shell_titlebar.field.surface = NULL;
		shell_titlebar.field.preedit[0] = '\0';
		memset(shell_titlebar.field.text, 0, sizeof(shell_titlebar.field.text));
		shell_titlebar.field.length = 0;
		shell_titlebar.field.anchor = 0;
		shell_titlebar.field.cursor = 0;
		kwl_ime_field_changed(server);
	}

	/* Its logged layouts. */
	for (index = 0; index < SHELL_LOGGED; index++) {
		if (shell_titlebar.logged[index].surface == object)
			shell_titlebar.logged[index].surface = NULL;
	}
}

/*
 * Gives the window whose title bar field has the keyboard (BUG-177: the
 * input method serves it), or NULL when none has (or the lock screen, the
 * login screen or App Home takes the keys).
 */
struct kwl_object *
kwl_titlebar_field_surface(
	struct kwl_server *server)
{
	struct kwl_object *surface;

	/* A field, on the window with the keyboard. */
	surface = shell_titlebar.field.surface;
	if (surface == NULL || server->focus != surface)
		return NULL;

	/* Not while the lock screen, the login screen or App Home takes the keys. */
	if (server->locked || server->greeter)
		return NULL;
	if (server->home > 0.0f)
		return NULL;

	/* Succeeded: the window. */
	return surface;
}

/*
 * Copies the field's state for the input method: its text (a window of it
 * around the cursor, on character boundaries, when it is longer than size),
 * the cursor and the selection's other end (byte offsets within what is
 * copied; an end outside it is at the window's edge), and its box relative to
 * the window (x, y, width, height), where the candidate window goes under.
 * Returns 0 when no field has the keyboard.
 */
int
kwl_titlebar_field_state(
	struct kwl_server *server,
	char *text,
	size_t size,
	int32_t *cursor,
	int32_t *anchor,
	int32_t *rectangle)
{
	struct shell_field *field;
	struct kwl_object *surface;
	size_t room;
	size_t start;
	size_t end;
	size_t at;

	/* The field with the keyboard. */
	surface = kwl_titlebar_field_surface(server);
	if (surface == NULL || size == 0U)
		return 0;

	/* The whole text, unless it is longer than the room given. */
	field = &shell_titlebar.field;
	room = size - 1U;
	start = 0U;
	end = field->length;
	if (field->length > room) {
		/* Half the room before the cursor, as far as the text's end lets the window be full. */
		if (field->cursor > room / 2U)
			start = field->cursor - room / 2U;
		if (start > field->length - room)
			start = field->length - room;

		/* On to a character's start, and the end back to one. */
		while (start < field->length && ((unsigned char)field->text[start] & 0xc0U) == 0x80U)
			start++;
		end = start + room;
		if (end > field->length)
			end = field->length;
		while (end > start && end < field->length && ((unsigned char)field->text[end] & 0xc0U) == 0x80U)
			end--;
	}

	/* The text copied. */
	memcpy(text, field->text + start, end - start);
	text[end - start] = '\0';

	/* The cursor within it. */
	at = field->cursor;
	if (at < start)
		at = start;
	if (at > end)
		at = end;
	*cursor = (int32_t)(at - start);

	/* The selection's other end, at the window's edge when it lies outside. */
	at = field->anchor;
	if (at < start)
		at = start;
	if (at > end)
		at = end;
	*anchor = (int32_t)(at - start);

	/* The box where it was drawn, relative to the window (above it: the title bar). */
	rectangle[0] = 0;
	rectangle[1] = 0;
	rectangle[2] = 0;
	rectangle[3] = 0;
	if (field->box_known) {
		rectangle[0] = field->box_x - surface->x;
		rectangle[1] = field->box_y - surface->y;
		rectangle[2] = field->box_width;
		rectangle[3] = field->box_height;
	}

	/* Succeeded: the state. */
	return 1;
}

/*
 * Applies what the input method made to the field with the keyboard: the
 * text around the cursor deleted (bytes before and after), the committed
 * text in place of the selection, and the preedit shown at the cursor (NULL
 * or empty for none) with its cursor or segment (artwork/compose.h).  A
 * change of the text goes to the client as typing does.
 */
void
kwl_titlebar_field_input(
	struct kwl_server *server,
	const char *preedit,
	int32_t begin,
	int32_t end,
	const char *commit,
	uint32_t before,
	uint32_t after)
{
	struct shell_field *field;
	char commit_room[TYPED_LOG_ROOM];
	char preedit_room[TYPED_LOG_ROOM];
	char text_room[TYPED_LOG_ROOM];
	const char *said_commit;
	const char *said_preedit;
	const char *said_text;
	size_t length;
	unsigned changed;

	/*
	 * Only the field being edited: the input method gives to it only while it
	 * serves it, and what it composed there is committed to it even after the
	 * keyboard left its window.
	 */
	field = &shell_titlebar.field;
	if (field->surface == NULL)
		return;

	/* The text around the cursor (within the text) goes. */
	changed = 0;
	if (before != 0U || after != 0U) {
		field->anchor = 0;
		if (before < field->cursor)
			field->anchor = field->cursor - before;
		field->cursor += after;
		if (field->cursor > field->length)
			field->cursor = field->length;
		shell_field_insert("", 0U);
		changed = 1;
	}

	/* The committed text in place of the selection. */
	if (commit != NULL && commit[0] != '\0') {
		length = strlen(commit);
		shell_field_insert(commit, length);
		changed = 1;
	}

	/* The preedit shown, or none. */
	field->preedit[0] = '\0';
	if (preedit != NULL)
		(void)snprintf(field->preedit, sizeof(field->preedit), "%s", preedit);

	/* Its cursor or segment, fitted to what was kept (a character the room cut short goes). */
	length = ka_compose_trim(field->preedit);
	ka_compose_range_of(field->preedit, length, begin, end, &field->preedit_range);
	server->dirty = 1;

	/* Logged for the tests: the texts only when asked for, else their lengths. */
	said_commit = typed_log_text(commit_room, commit);
	said_preedit = typed_log_text(preedit_room, field->preedit);
	said_text = typed_log_text(text_room, field->text);
	printf("KWL TITLEBAR ime commit=%s preedit=%s text=%s\n", said_commit, said_preedit, said_text);

	/* The client and the input method hear a changed text. */
	if (changed)
		shell_field_changed(server);
}

/*
 * Carries out an editing operation (KWL_EDIT_*) in the field, for the
 * on-screen keyboard, the clipboard's history and the window's menu (edit.c,
 * menu-shell.c).  Returns 0, ENOENT when no field has the keyboard (the
 * operation is the window's then), or ENOTSUP for one the field does not
 * carry out (which the window does not get either).
 */
int
kwl_titlebar_field_edit(
	struct kwl_server *server,
	unsigned action)
{
	struct kwl_object *surface;

	/* A field with the keyboard. */
	surface = kwl_titlebar_field_surface(server);
	if (surface == NULL)
		return ENOENT;

	/* The clipboard's operations and select all. */
	if (action != KWL_EDIT_COPY &&
	    action != KWL_EDIT_CUT &&
	    action != KWL_EDIT_PASTE &&
	    action != KWL_EDIT_SELECT_ALL)
		return ENOTSUP;

	/* Succeeded: done in the field (what it could not do is logged there). */
	server->dirty = 1;
	shell_field_edit(server, action);
	return 0;
}

/*
 * Tells which editing operations the field with the keyboard can take now
 * (bit 1 << action set): select all always, copy and cut with a selection,
 * paste when the clipboard holds something.  Returns 0 without a field.
 */
uint32_t
kwl_titlebar_field_edits(
	struct kwl_server *server)
{
	struct kwl_object *surface;
	uint32_t edits;

	/* A field with the keyboard. */
	surface = kwl_titlebar_field_surface(server);
	if (surface == NULL)
		return 0U;

	/* What the field's text and the clipboard allow. */
	edits = 1U << KWL_EDIT_SELECT_ALL;
	if (shell_titlebar.field.anchor != shell_titlebar.field.cursor)
		edits |= (1U << KWL_EDIT_COPY) | (1U << KWL_EDIT_CUT);
	if (server->selection != NULL || server->selection_offered != 0U)
		edits |= 1U << KWL_EDIT_PASTE;

	/* Succeeded: the operations. */
	return edits;
}

/*
 * Takes the text a paste into the field waited for (clipboard.c): error 0
 * with the text, or why there is none.  It goes in only while the field
 * still has the keyboard; an Enter pressed meanwhile then submits it.
 */
void
kwl_titlebar_field_pasted(
	struct kwl_server *server,
	const char *text,
	size_t length,
	int error)
{
	struct kwl_object *surface;
	unsigned submit;
	size_t made;

	/* Only a paste that still waits. */
	if (shell_titlebar.paste.waiting == 0U)
		return;

	/* The paste is over, whatever came. */
	submit = shell_titlebar.paste.submit;
	shell_titlebar.paste.waiting = 0U;
	shell_titlebar.paste.submit = 0U;

	/* A text over the clipboard's limit is over the field's too. */
	if (error == EMSGSIZE) {
		printf("KWL TITLEBAR paste over limit\n");
		return;
	}

	/* No text came. */
	if (error != 0) {
		printf("KWL TITLEBAR paste error=%d\n", error);
		return;
	}

	/* The keyboard left the field meanwhile (another window, the lock screen, App Home). */
	surface = kwl_titlebar_field_surface(server);
	if (surface == NULL) {
		printf("KWL TITLEBAR paste error=%d\n", ECANCELED);
		return;
	}

	/* The text goes in, and the Enter pressed meanwhile submits it. */
	made = shell_paste_put(server, text, length);
	if (made != 0U && submit != 0U)
		shell_field_done(server, KWL_TEXT_SUBMITTED);
}

/*
 * Takes a text field's suggestions from its client (titlebar.c): shown
 * under the field when it is the one with the keyboard, else not kept.
 * strings holds count pairs, each a label and the text it puts in the
 * field.
 */
void
kwl_titlebar_suggestions(
	struct kwl_server *server,
	struct kwl_object *titlebar,
	uint32_t id,
	const char *const *strings,
	size_t count)
{
	struct shell_suggestions *suggestions;
	struct kwl_titlebar_model *model;
	struct kwl_object *owner;
	size_t index;

	/* Only the field with the keyboard, of this titlebar's window. */
	if (shell_titlebar.field.surface == NULL || shell_titlebar.field.id != id)
		return;
	(void)shell_mode(shell_titlebar.field.surface, &model, &owner);
	if (owner != titlebar)
		return;

	/* The list, none lit. */
	suggestions = &shell_titlebar.suggestions;
	if (count > KWL_TITLEBAR_SUGGESTIONS_MAX)
		count = KWL_TITLEBAR_SUGGESTIONS_MAX;
	for (index = 0; index < count; index++) {
		(void)snprintf(suggestions->labels[index], sizeof(suggestions->labels[index]), "%s", strings[2U * index]);
		(void)snprintf(suggestions->texts[index], sizeof(suggestions->texts[index]), "%s", strings[2U * index + 1U]);
	}

	/* How many, none lit, to be drawn and logged. */
	suggestions->count = count;
	suggestions->lit = -1;
	suggestions->drawn = 0;
	suggestions->logged = 0;
	server->dirty = 1;
	printf("KWL TITLEBAR suggestions id=%u count=%u\n", id, (unsigned)count);
}

/*
 * Places the suggestions under the field, as wide as it or the least,
 * within the output.  Returns the list's height.
 */
static int32_t
shell_suggest_place(
	const struct kwl_server *server)
{
	struct shell_suggestions *suggestions;
	const struct shell_field *field;

	suggestions = &shell_titlebar.suggestions;
	field = &shell_titlebar.field;
	suggestions->x = field->box_x;
	suggestions->y = field->box_y + field->box_height + SUGGEST_GAP;
	suggestions->width = field->box_width;
	if (suggestions->width < SUGGEST_LEAST)
		suggestions->width = SUGGEST_LEAST;
	if (suggestions->x + suggestions->width > (int32_t)server->width - 8)
		suggestions->x = (int32_t)server->width - 8 - suggestions->width;
	if (suggestions->x < 8)
		suggestions->x = 8;

	/* Succeeded: a row each, and the padding. */
	return (int32_t)suggestions->count * SUGGEST_ROW + 2 * SUGGEST_PADDING;
}

/*
 * Gives the place on the desktop the suggestions cover.  Returns 0 when no
 * list draws.
 */
int
kwl_titlebar_suggestions_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	const struct shell_suggestions *suggestions;
	const struct shell_field *field;
	int32_t height;

	/* Only a list for a field that was drawn, as the draw. */
	memset(box, 0, sizeof(*box));
	suggestions = &shell_titlebar.suggestions;
	field = &shell_titlebar.field;
	if (suggestions->count == 0U || field->surface == NULL || field->box_known == 0U)
		return 0;

	height = shell_suggest_place(server);
	kwl_overlay_box_add_shadowed(box, suggestions->x, suggestions->y, (uint32_t)suggestions->width, (uint32_t)height, 0, 0);

	/* Succeeded: the list's place. */
	return 1;
}

/*
 * Draws the suggestions of the field with the keyboard under it, over
 * everything (shell.c calls it after the menus' popups): the row lit by
 * the keys, or else the one under the pointer, in the accent.
 */
void
kwl_titlebar_draw_suggestions(
	struct kwl_server *server,
	struct kwl_list *command)
{
	static const float ink[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	struct shell_suggestions *suggestions;
	struct shell_field *field;
	struct glass_shape shape;
	float lit_ground[4];
	float lit_ink[4];
	unsigned kept;
	int32_t height;
	int32_t row_y;
	int lit;
	int under;
	size_t index;

	/* Only a list for a field that was drawn. */
	suggestions = &shell_titlebar.suggestions;
	field = &shell_titlebar.field;
	suggestions->drawn = 0;
	if (suggestions->count == 0U || field->surface == NULL || field->box_known == 0U)
		return;

	/* Its place under the field. */
	height = shell_suggest_place(server);

	/* Its glass, as white as the menus' popups. */
	glass_shape_init(&shape, (float)suggestions->x, (float)suggestions->y, (float)suggestions->width, (float)height);
	shape.mode = MODE_GLASS;
	shape.radius = 10.0f;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.92f;
	shape.edge = 0.85f;
	glass_shape_draw(server, command, &shape);

	/* The list's place, once, for the tests that click its rows. */
	if (suggestions->logged == 0U) {
		suggestions->logged = 1;
		printf("KWL TITLEBAR suggestions shown x=%d y=%d width=%d row=%d first=%d count=%u\n", suggestions->x, suggestions->y, suggestions->width, SUGGEST_ROW, suggestions->y + SUGGEST_PADDING, (unsigned)suggestions->count);
	}

	/* The lit row's ground and ink: the accent the user chose, on the popup's ground (ws179-p001). */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, lit_ground);
	kwl_accent_colour(server, server->dark, KWL_ACCENT_INK, 1.0f, lit_ink);

	/* Each row: lit by the keys, or under the pointer when none is. */
	suggestions->drawn = 1;
	under = shell_suggest_at(server->pointer_x, server->pointer_y);
	for (index = 0; index < suggestions->count; index++) {
		row_y = suggestions->y + SUGGEST_PADDING + (int32_t)index * SUGGEST_ROW;
		kwl_hover_probe(server, suggestions->x, row_y, suggestions->width, SUGGEST_ROW);
		lit = 0;
		if ((int)index == suggestions->lit || (suggestions->lit < 0 && (int)index == under))
			lit = 1;

		/* A row not lit: its label in the popup's ink. */
		if (!lit) {
			glass_draw_text(server, command, SIZE_BAR, suggestions->x + 14, row_y + SUGGEST_ROW / 2 + 5, suggestions->labels[index], suggestions->width - 28, ink);
			continue;
		}

		/* The lit row: the accent's ground and its ink, drawn as they are. */
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)(suggestions->x + 4), (float)row_y, (float)(suggestions->width - 8), (float)SUGGEST_ROW, 7.0f, lit_ground);
		glass_draw_text(server, command, SIZE_BAR, suggestions->x + 14, row_y + SUGGEST_ROW / 2 + 5, suggestions->labels[index], suggestions->width - 28, lit_ink);
		kwl_accent_done(server, kept);
	}
}

/*
 * Finds a window's presentation mode, its model and its kl_titlebar_v1
 * (menu mode, and NULLs, for a window without one).
 */
static unsigned
shell_mode(
	struct kwl_object *surface,
	struct kwl_titlebar_model **model,
	struct kwl_object **titlebar)
{
	/* The window's model. */
	*model = kwl_titlebar_of_surface(surface, titlebar);
	if (*model == NULL)
		return KWL_TITLEBAR_MENU;

	/* The mode it shows. */
	return (*model)->shown.mode;
}

/*
 * Lays out a window's controls in an area: each control's side, width and
 * whether it is shown, and the breadcrumb's width; reports how many items
 * there are, whether "..." is needed, and whether the search became a
 * button.  The breadcrumb is at most as wide as its parts, but as a field
 * -- while its path is edited, or always for a box (KWL_BREADCRUMB_BOXED)
 * -- it takes all the room left (ws074-p229: the browser's address) and
 * does not give way.
 */
static unsigned
shell_layout(
	struct kwl_server *server,
	struct kwl_object *surface,
	const struct kwl_titlebar_state *state,
	unsigned docked,
	const struct kwl_menu_area *area,
	unsigned has_menu,
	struct shell_item *items,
	int32_t *crumb_width,
	unsigned *overflow,
	unsigned *compact_search)
{
	const struct kwl_titlebar_control *control;
	unsigned count;
	unsigned index;
	unsigned unit;
	unsigned hidden;
	unsigned victim;
	unsigned pass;
	unsigned crumb;
	unsigned as_field;
	unsigned held;
	int32_t size;
	int32_t needed;
	int32_t available;
	int32_t crumb_least;
	int32_t full;

	/* Each control, its side and its unit (a segmented group is one). */
	size = CONTROL_SIZE;
	if (docked != 0U)
		size = CONTROL_SIZE_DOCKED;
	unit = 0;
	crumb = SHELL_ITEMS;
	for (count = 0; count < state->control_count; count++) {
		control = &state->controls[count];
		items[count].control = control;
		items[count].side = shell_side(control);
		items[count].shown = 1;
		items[count].x = 0;
		if (count == 0U || control->group == 0U || control->group != state->controls[count - 1U].group)
			unit++;
		items[count].unit = unit;
		if (items[count].side == SIDE_CRUMB && crumb == SHELL_ITEMS)
			crumb = count;
	}

	/* The room, the least the breadcrumb needs, and whether it is a field (edited, or a box). */
	available = area->right - area->x + shell_title_closer(items, count);
	*compact_search = 0;
	crumb_least = 0;
	as_field = 0;
	if (crumb != SHELL_ITEMS) {
		crumb_least = shell_crumb_least(server, surface, items[crumb].control);
		as_field = shell_crumb_field(surface, items[crumb].control);
	}

	/* What is shown is measured again after each step of giving way. */
	for (pass = 0; pass < 2U * SHELL_ITEMS + 2U; pass++) {
		needed = 0;
		hidden = 0;
		for (index = 0; index < count; index++) {
			if (items[index].shown == 0U) {
				hidden = 1;
				continue;
			}

			/* The breadcrumb is measured on its own. */
			if (items[index].side == SIDE_CRUMB)
				continue;
			items[index].width = shell_item_width(server, items[index].control, size, *compact_search);
			needed += items[index].width + CONTROL_GAP;
		}

		/* The breadcrumb's least, the gaps between the sides, and "..." when it has something to hold. */
		if (crumb != SHELL_ITEMS && items[crumb].shown != 0U)
			needed += crumb_least + 2 * SIDE_GAP;
		*overflow = 0;
		if (has_menu != 0U || hidden != 0U) {
			*overflow = 1;
			needed += size + SIDE_GAP;
		}

		/* It fits. */
		if (needed <= available)
			break;

		/* The first step: the search field becomes a button (unless it has the keyboard). */
		if (*compact_search == 0U && shell_titlebar.field.surface == NULL) {
			*compact_search = 1;
			continue;
		}

		/* Then the last shown unit of the lowest priority there is, on the right; the breadcrumb after the normal ones. */
		victim = SHELL_ITEMS;
		for (index = count; index > 0U; index--) {
			control = items[index - 1U].control;
			if (items[index - 1U].shown == 0U || items[index - 1U].side != SIDE_RIGHT)
				continue;
			if (control->priority == KWL_PRIORITY_SECONDARY) {
				victim = index - 1U;
				break;
			}
		}

		/* Else the last normal one, but not the field being typed in. */
		for (index = count; victim == SHELL_ITEMS && index > 0U; index--) {
			control = items[index - 1U].control;
			if (items[index - 1U].shown == 0U || items[index - 1U].side != SIDE_RIGHT)
				continue;
			held = shell_field_held(surface, control);
			if (control->priority == KWL_PRIORITY_NORMAL && held == 0U)
				victim = index - 1U;
		}

		/* Else the breadcrumb, unless it is a field (one with the keyboard stays, and so does the box that is one). */
		if (victim == SHELL_ITEMS &&
		    crumb != SHELL_ITEMS &&
		    items[crumb].shown != 0U &&
		    as_field == 0U)
			victim = crumb;

		/* Only the primary controls are left: they stay, and a search field open among them takes the room there is. */
		if (victim == SHELL_ITEMS) {
			needed -= shell_narrow_search(items, count, *compact_search, needed - available);
			break;
		}

		/* The victim's whole unit gives way. */
		unit = items[victim].unit;
		for (index = 0; index < count; index++) {
			if (items[index].unit == unit)
				items[index].shown = 0;
		}
	}

	/* The breadcrumb takes what is left: as much as its parts need, all of it as a field. */
	*crumb_width = 0;
	if (crumb != SHELL_ITEMS && items[crumb].shown != 0U) {
		*crumb_width = available - needed + crumb_least;
		full = shell_crumb_full(server, items[crumb].control);
		if (*crumb_width > full && as_field == 0U)
			*crumb_width = full;
		if (*crumb_width < 0)
			*crumb_width = 0;
		items[crumb].width = *crumb_width;
	}

	/* Succeeded: the items. */
	return count;
}

/*
 * Narrows the open search field of a layout by the room it lacks, down to
 * SEARCH_LEAST, so that it does not cover the controls beside it.  Returns
 * how much narrower the field became (0 when the search is a button).
 */
static int32_t
shell_narrow_search(
	struct shell_item *items,
	unsigned count,
	unsigned compact_search,
	int32_t lacking)
{
	unsigned index;

	/* A button does not get narrower. */
	if (compact_search != 0U)
		return 0;

	/* The field gives what is lacking, no more than it has over its least. */
	for (index = 0; index < count; index++) {
		if (items[index].shown == 0U || items[index].control->role != KWL_CONTROL_SEARCH)
			continue;
		if (lacking > items[index].width - SEARCH_LEAST)
			lacking = items[index].width - SEARCH_LEAST;
		items[index].width -= lacking;
		return lacking;
	}

	/* No search field shown. */
	return 0;
}

/* Measures a control that is not a breadcrumb: a button's square, a segment's face, a field, a label. */
static int32_t
shell_item_width(
	struct kwl_server *server,
	const struct kwl_titlebar_control *control,
	int32_t size,
	unsigned compact_search)
{
	int32_t width;

	/* A search field, or its button. */
	if (control->role == KWL_CONTROL_SEARCH) {
		if (compact_search != 0U)
			return size;
		return SEARCH_WIDTH;
	}

	/* A label's pill. */
	if (control->role == KWL_CONTROL_GENERIC) {
		width = glass_text_width(server, SIZE_BAR, control->label) + 2 * LABEL_PADDING;
		return width;
	}

	/* Anything else is a square. */
	return size;
}

/* Tells which side a control goes on. */
static unsigned
shell_side(
	const struct kwl_titlebar_control *control)
{
	/* The navigation (with a page's reload) on the left, the breadcrumb between, the rest on the right. */
	switch (control->role) {
	case KWL_CONTROL_BACK:
	case KWL_CONTROL_FORWARD:
	case KWL_CONTROL_UP:
	case KWL_CONTROL_HOME:
	case KWL_CONTROL_RELOAD:
		return SIDE_LEFT;
	case KWL_CONTROL_BREADCRUMB:
		return SIDE_CRUMB;
	default:
		break;
	}

	/* The right. */
	return SIDE_RIGHT;
}

/* Measures a breadcrumb with all its parts. */
static int32_t
shell_crumb_full(
	struct kwl_server *server,
	const struct kwl_titlebar_control *control)
{
	unsigned part;
	int32_t width;

	/* Each part and the arrows between them. */
	width = 0;
	for (part = 0; part < control->segment_count; part++) {
		width += glass_text_width(server, SIZE_BAR, control->segments[part]) + 2 * CRUMB_PADDING;
		if (part + 1U < control->segment_count)
			width += CRUMB_ARROW;
	}

	/* Reports the width. */
	return width;
}

/*
 * Tells the room a window's controls would like before any gives way: each
 * control at its width (the search a field), the breadcrumb at its least
 * with the gaps beside it, and "..." for a window with a menu (a floating
 * titlebar's buttons, the larger of the two).  Also what of that room may
 * give way before the window's name does, and whether there is a
 * breadcrumb.
 */
static int32_t
shell_controls_need(
	struct kwl_server *server,
	struct kwl_object *surface,
	const struct kwl_titlebar_model *model,
	int32_t *giving,
	unsigned *crumb)
{
	const struct kwl_titlebar_control *control;
	unsigned has_menu;
	unsigned index;
	unsigned side;
	int32_t need;
	int32_t width;

	/* Each control and the gap after it; the first breadcrumb at its least (shell_layout gives no other one room). */
	need = 0;
	*giving = 0;
	*crumb = 0;
	for (index = 0; index < model->shown.control_count; index++) {
		control = &model->shown.controls[index];
		side = shell_side(control);

		/* A control at its width; the first breadcrumb at its least, with the gaps between the sides. */
		if (side != SIDE_CRUMB) {
			width = shell_item_width(server, control, CONTROL_SIZE, 0U);
			need += width + CONTROL_GAP;

			/* What gives way first: the second rank whole, the search field down to its button. */
			if (control->priority == KWL_PRIORITY_SECONDARY)
				*giving += width + CONTROL_GAP;
			else
				*giving += width - shell_item_width(server, control, CONTROL_SIZE, 1U);
		} else if (*crumb == 0U) {
			need += shell_crumb_least(server, surface, control) + 2 * SIDE_GAP;
			*crumb = 1;
		}
	}

	/* "..." for the window's menu. */
	has_menu = shell_has_menu(surface);
	if (has_menu != 0U)
		need += CONTROL_SIZE + SIDE_GAP;

	/* Succeeded: the room the controls would like. */
	return need;
}

/*
 * Tells how much nearer to the title than TITLE_GAP a window's controls may
 * come: to the gap between two sides when they are all on the right, where
 * the gap before the first of them is not drawn either, and not at all when
 * some follow the title.
 */
static int32_t
shell_title_closer(
	const struct shell_item *items,
	unsigned count)
{
	unsigned index;

	/* A control or a breadcrumb that follows the title keeps the gap. */
	for (index = 0; index < count; index++) {
		if (items[index].side != SIDE_RIGHT)
			return 0;
	}

	/* Succeeded: what the gap may close by. */
	return TITLE_GAP + CONTROL_GAP - SIDE_GAP;
}

/*
 * Tells how much of a room in a title bar its controls leave empty, as
 * shell_layout fits them in it: what the ones that went into "..." would
 * have taken is not used by the others.
 */
static int32_t
shell_controls_spare(
	struct kwl_server *server,
	struct kwl_object *surface,
	const struct kwl_titlebar_model *model,
	int32_t room)
{
	struct shell_item items[SHELL_ITEMS];
	struct kwl_menu_area area;
	unsigned has_menu;
	unsigned overflow;
	unsigned compact;
	unsigned count;
	unsigned index;
	int32_t crumb_width;

	/* The controls as they are drawn in the room. */
	memset(&area, 0, sizeof(area));
	area.right = room;
	has_menu = shell_has_menu(surface);
	count = shell_layout(server, surface, &model->shown, 0U, &area, has_menu, items, &crumb_width, &overflow, &compact);

	/* Takes each one shown, with the gap after it, and "...", from the room. */
	room += shell_title_closer(items, count);
	for (index = 0; index < count; index++) {
		if (items[index].shown != 0U)
			room -= items[index].width + CONTROL_GAP;
	}
	if (overflow != 0U)
		room -= CONTROL_SIZE + SIDE_GAP;

	/* Controls that must stay may take more than the room. */
	if (room < 0)
		return 0;

	/* Succeeded: what is left. */
	return room;
}

/* Tells whether a window has a menu, which "..." at the right end of its titlebar holds. */
static unsigned
shell_has_menu(
	struct kwl_object *surface)
{
	const struct kwl_menu_item *tops[1];
	const struct kwl_menu_model *menu;
	struct kwl_object *place;
	unsigned has_menu;

	/* A menu with a top item. */
	has_menu = 0;
	menu = kwl_menu_of_surface(surface, &place);
	if (menu != NULL)
		has_menu = kwl_menu_children(menu, KWL_MENU_ROOT, tops, 1U);

	/* Succeeded: whether there is one. */
	return has_menu;
}

/*
 * Tells whether a window's breadcrumb is laid out as a field: its path
 * being edited (the field with the keyboard), or a box always
 * (KWL_BREADCRUMB_BOXED, the browser's address).
 */
static unsigned
shell_crumb_field(
	struct kwl_object *surface,
	const struct kwl_titlebar_control *control)
{
	/* A box always. */
	if ((control->value & KWL_BREADCRUMB_BOXED) != 0U)
		return 1;

	/* Otherwise only while the field is this window's and this control's. */
	if (shell_titlebar.field.surface != surface || shell_titlebar.field.id != control->id)
		return 0;

	/* Succeeded: the path is being edited. */
	return 1;
}

/* Tells whether a window's control is the field that has the keyboard. */
static unsigned
shell_field_held(
	struct kwl_object *surface,
	const struct kwl_titlebar_control *control)
{
	/* Another window's field, or another control's. */
	if (shell_titlebar.field.surface != surface || shell_titlebar.field.id != control->id)
		return 0;

	/* Succeeded: the control is being typed in. */
	return 1;
}

/* Tells whether a window's control is a breadcrumb shown as a box always (KWL_BREADCRUMB_BOXED). */
static unsigned
shell_crumb_boxed(
	struct kwl_object *surface,
	uint32_t id)
{
	const struct kwl_titlebar_control *control;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	unsigned mode;

	/* The control as the window shows it. */
	mode = shell_mode(surface, &model, &titlebar);
	if (mode != KWL_TITLEBAR_CONTROLS)
		return 0;
	control = kwl_titlebar_control(&model->shown, id);
	if (control == NULL || control->role != KWL_CONTROL_BREADCRUMB)
		return 0;

	/* A breadcrumb with the box's value. */
	if ((control->value & KWL_BREADCRUMB_BOXED) == 0U)
		return 0;

	/* Succeeded: a box. */
	return 1;
}

/*
 * Tells the least width a breadcrumb gives way at: its parts' width up to
 * CRUMB_LEAST, and CRUMB_LEAST as a field (edited, or a box: it shows the
 * whole path, not the parts).
 */
static int32_t
shell_crumb_least(
	struct kwl_server *server,
	struct kwl_object *surface,
	const struct kwl_titlebar_control *control)
{
	int32_t least;
	unsigned as_field;

	/* A field. */
	as_field = shell_crumb_field(surface, control);
	if (as_field != 0U)
		return CRUMB_LEAST;

	/* The parts, when they are narrower than the least. */
	least = shell_crumb_full(server, control);
	if (least > CRUMB_LEAST)
		least = CRUMB_LEAST;

	/* Succeeded: the least. */
	return least;
}

/* Draws a window's controls in an area, and records where they are. */
static void
shell_draw_controls(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	unsigned docked,
	const struct kwl_menu_area *area,
	const float *ink,
	float fade)
{
	static struct shell_item items[SHELL_ITEMS];
	const struct kwl_menu_item *tops[1];
	const struct kwl_titlebar_control *control;
	const struct kwl_menu_model *menu;
	const char *labels[SHELL_ITEMS];
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	struct kwl_object *place;
	uint32_t ids[SHELL_ITEMS];
	uint32_t checksum;
	unsigned has_menu;
	unsigned overflow;
	unsigned compact;
	unsigned recording;
	unsigned count;
	unsigned index;
	unsigned hidden;
	int32_t crumb_width;
	int32_t size;
	int32_t left;
	int32_t right;
	int32_t y;
	int32_t unit_start;
	int32_t unit_end;
	int32_t overflow_x;
	unsigned face;
	float pill[4];

	/* The model, and whether the window has a menu for "...". */
	(void)shell_mode(surface, &model, &titlebar);
	has_menu = 0;
	menu = kwl_menu_of_surface(surface, &place);
	if (menu != NULL)
		has_menu = kwl_menu_children(menu, KWL_MENU_ROOT, tops, 1U);

	/*
	 * Places are recorded only where they are seen as they are: not while
	 * the desktop layer is moved or the window docks or fades.
	 */
	recording = 0;
	if (!server->layer_on && server->anim == NULL && fade >= 1.0f)
		recording = 1;

	/* The layout. */
	count = shell_layout(server, surface, &model->shown, docked, area, has_menu, items, &crumb_width, &overflow, &compact);
	size = CONTROL_SIZE;
	if (docked != 0U)
		size = CONTROL_SIZE_DOCKED;
	y = area->top + (area->height - size) / 2;

	/* The left side, then the breadcrumb, from the area's start. */
	left = area->x;
	for (index = 0; index < count; index++) {
		if (items[index].shown == 0U || items[index].side != SIDE_LEFT)
			continue;
		items[index].x = left;
		left += items[index].width + CONTROL_GAP;
	}

	/* The breadcrumb after a wider gap. */
	left += SIDE_GAP - CONTROL_GAP;
	for (index = 0; index < count; index++) {
		if (items[index].shown == 0U || items[index].side != SIDE_CRUMB)
			continue;
		items[index].x = left;
		left += items[index].width + SIDE_GAP;
	}

	/* The right side, from the area's end ("..." last), in their order. */
	right = area->right;
	if (overflow != 0U)
		right -= size + SIDE_GAP;
	for (index = count; index > 0U; index--) {
		if (items[index - 1U].shown == 0U || items[index - 1U].side != SIDE_RIGHT)
			continue;
		right -= items[index - 1U].width;
		items[index - 1U].x = right;
		right -= CONTROL_GAP;
	}

	/* Each shown control. */
	checksum = shell_mix(2166136261U, docked);
	for (index = 0; index < count; index++) {
		control = items[index].control;
		checksum = shell_mix(checksum, control->id);
		checksum = shell_mix(checksum, items[index].shown);
		if (items[index].shown == 0U)
			continue;
		checksum = shell_mix(checksum, (uint32_t)(items[index].x - area->origin));
		checksum = shell_mix(checksum, (uint32_t)items[index].width);

		/* A segmented group's pill lies under all its faces, drawn with the first. */
		if (control->group != 0U && (index == 0U || items[index - 1U].unit != items[index].unit)) {
			unit_start = items[index].x;
			unit_end = unit_start + items[index].width;
			for (face = index + 1U; face < count && items[face].unit == items[index].unit; face++)
				unit_end = items[face].x + items[face].width;
			shell_ground(server, 0.35f * fade, pill);
			glass_draw_solid(server, command, (float)(unit_start - GROUP_PADDING), (float)(y - GROUP_PADDING), (float)(unit_end - unit_start + 2 * GROUP_PADDING), (float)(size + 2 * GROUP_PADDING), (float)(size / 2 + GROUP_PADDING), pill);
		}

		/* Each kind of control. */
		if (control->role == KWL_CONTROL_SEARCH && compact == 0U) {
			shell_draw_search(server, command, surface, docked, control, items[index].x, y, items[index].width, size, ink, fade, recording);
		} else if (control->role == KWL_CONTROL_BREADCRUMB) {
			shell_draw_crumbs(server, command, surface, docked, control, items[index].x, y, items[index].width, size, ink, fade, recording);
		} else if (control->role == KWL_CONTROL_PROGRESS) {
			shell_draw_progress(server, command, control, items[index].x, y, size, fade);
			if (recording != 0U)
				shell_add_hit(surface, docked, KIND_BUTTON, control->id, 0U, items[index].x, y, size, size);
		} else if (control->group != 0U) {
			shell_draw_button(server, command, surface, docked, control, items[index].x, y, items[index].width, size, KIND_FACE, ink, fade, recording);
		} else {
			shell_draw_button(server, command, surface, docked, control, items[index].x, y, items[index].width, size, KIND_BUTTON, ink, fade, recording);
		}
	}

	/* "..." at the right end: the menus' overflow, holding the hidden controls and the window's menu (menu-shell.c). */
	overflow_x = -1;
	hidden = 0;
	for (index = 0; index < count; index++) {
		if (items[index].shown != 0U)
			continue;
		ids[hidden] = items[index].control->id;
		labels[hidden] = items[index].control->label;
		hidden++;
	}

	/* "..." itself, when it holds something. */
	if (overflow != 0U) {
		overflow_x = area->right - size;
		shell_draw_button(server, command, surface, docked, NULL, overflow_x, y, size, size, KIND_BUTTON, ink, fade, 0U);
		if (recording != 0U)
			kwl_menu_add_overflow(surface, docked, area, area->right - size, size, ids, labels, hidden);
		checksum = shell_mix(checksum, 0xffffffffU);
	}

	/* A new layout is logged for the tests that click the controls. */
	if (recording != 0U)
		shell_log_layout(surface, docked, items, count, y, size, overflow_x, checksum);
}

/*
 * Draws a round button (or a segmented group's face, or "..." for no
 * control) with its icon or label: lit under the pointer, darker while
 * pressed, a white knob when checked, pale when disabled; records it.
 */
static void
shell_draw_button(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	unsigned docked,
	const struct kwl_titlebar_control *control,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t size,
	unsigned kind,
	const float *ink,
	float fade,
	unsigned recording)
{
	float accent[4];
	float ground[4];
	float colour[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	unsigned icon;
	unsigned enabled;
	unsigned checked;
	unsigned labelled;
	unsigned part;
	unsigned pressed;
	unsigned kept;
	int32_t label_width;
	int hovered;

	/* The control's state ("..." is always usable). */
	enabled = 1;
	checked = 0;
	icon = GLASS_ICON_OVERFLOW;
	if (control != NULL) {
		enabled = control->enabled;
		checked = control->checked;
		icon = shell_icon(control->role);
	}

	/* A wide generic or primary control shows its label, any other its icon. */
	labelled = 0;
	if (control != NULL && (control->role == KWL_CONTROL_GENERIC || control->role == KWL_CONTROL_PRIMARY_ACTION) && width > size)
		labelled = 1;

	/* A checked control sits on a knob of its own ground. */
	if (checked != 0U) {
		shell_ground(server, 0.95f * fade, ground);
		glass_draw_solid(server, command, (float)x + 1.0f, (float)y + 1.0f, (float)width - 2.0f, (float)size - 2.0f, (float)(size / 2 - 1), ground);
	}

	/* Under the pointer it is lit, and darker while pressed. */
	hovered = shell_hovered(server, x, y, width, size);
	if (enabled != 0U && hovered != 0 && checked == 0U) {
		pressed = 0;
		if (shell_titlebar.pressing != 0U && control != NULL && shell_titlebar.pressed.id == control->id)
			pressed = 1;
		shell_lit_ground(server, pressed, fade, ground);
		glass_draw_solid(server, command, (float)x, (float)y, (float)width, (float)size, (float)(size / 2), ground);
	}

	/* A checked label on the dark appearance's ground is in the accent made for text, which reads on it. */
	part = KWL_ACCENT_FILL;
	if (labelled != 0U && server->dark != 0)
		part = KWL_ACCENT_TEXT;

	/* The icon (the accent the user chose when checked, as it is), or a label, pale when it does nothing. */
	shell_colour(colour, ink, fade);
	kept = server->keep_colours;
	if (checked != 0U) {
		kwl_accent_colour(server, server->dark, part, 1.0f, accent);
		shell_colour(colour, accent, fade);
		kept = kwl_accent_as_is(server);
	}
	if (enabled == 0U)
		colour[3] *= 0.35f;
	if (labelled != 0U) {
		label_width = glass_text_width(server, SIZE_BAR, control->label);
		glass_draw_text(server, command, SIZE_BAR, x + (width - label_width) / 2, y + size / 2 + 5, control->label, width, colour);
	} else {
		glass_draw_icon(server, command, icon, x + (width - (int32_t)ICON_PIXELS) / 2, y + (size - (int32_t)ICON_PIXELS) / 2, ICON_PIXELS, colour);
	}
	kwl_accent_done(server, kept);

	/* A control (not "...", which the menus record) can be pressed. */
	if (recording != 0U && control != NULL)
		shell_add_hit(surface, docked, kind, control->id, 0U, x, y, width, size);
}

/*
 * Draws a search field: a rounded field with a magnifier and its text (the
 * placeholder when empty), with the accent edge and the cursor while it has
 * the keyboard; records it.
 */
static void
shell_draw_search(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	unsigned docked,
	const struct kwl_titlebar_control *control,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t size,
	const float *ink,
	float fade,
	unsigned recording)
{
	float accent[4];
	float ground[4];
	float colour[4];
	const char *text;
	int32_t baseline;
	int32_t height;
	int32_t top;
	unsigned focused;
	unsigned kept;

	/* The field is a little lower than a button, in the middle. */
	height = size - 4;
	top = y + 2;
	baseline = top + height / 2 + 5;

	/* Whether it has the keyboard. */
	focused = 0;
	if (shell_titlebar.field.surface == surface && shell_titlebar.field.id == control->id)
		focused = 1;

	/* The edge in the accent the user chose (as it is) while it has the keyboard, and the field's ground. */
	if (focused != 0U) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, accent);
		shell_colour(colour, accent, fade);
		colour[3] *= 0.8f;
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)x - 1.5f, (float)top - 1.5f, (float)width + 3.0f, (float)height + 3.0f, (float)(height / 2) + 1.5f, colour);
		kwl_accent_done(server, kept);
	}

	/* The ground, whiter while it has the keyboard. */
	shell_ground(server, 0.55f * fade, ground);
	if (focused != 0U)
		ground[3] = 0.95f * fade;
	glass_draw_solid(server, command, (float)x, (float)top, (float)width, (float)height, (float)(height / 2), ground);

	/* The magnifier. */
	shell_colour(colour, ink, fade);
	colour[3] *= 0.7f;
	glass_draw_icon(server, command, GLASS_ICON_SEARCH, x + 8, top + (height - (int32_t)ICON_PIXELS) / 2, ICON_PIXELS, colour);

	/* The text being typed, with its cursor. */
	if (focused != 0U) {
		shell_draw_field_text(server, command, x + SEARCH_TEXT_INSET, baseline, width - 40, ink, fade);
	} else {
		/* The client's text, or the placeholder, paler. */
		text = control->text;
		shell_colour(colour, ink, fade);
		if (text == NULL || text[0] == '\0') {
			text = control->placeholder;
			colour[3] *= 0.45f;
		}

		/* The text, when there is one. */
		if (text != NULL)
			glass_draw_text(server, command, SIZE_BAR, x + SEARCH_TEXT_INSET, baseline, text, width - 40, colour);
	}

	/* It can be pressed. */
	if (recording != 0U)
		shell_add_field(surface, docked, control->id, x, y, width, size, x + SEARCH_TEXT_INSET);
}

/*
 * Draws a breadcrumb in its width: as many of its last parts as fit (the
 * leading ones as "..."), arrows between them, the last one darker, each
 * lit under the pointer; or, while its path is edited, a field; or, for a
 * box always (KWL_BREADCRUMB_BOXED), its text in a box.  Records the parts
 * (the box as a field).
 */
static void
shell_draw_crumbs(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	unsigned docked,
	const struct kwl_titlebar_control *control,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t size,
	const float *ink,
	float fade,
	unsigned recording)
{
	static const char ellipsis[] = "\xe2\x80\xa6";
	int32_t widths[KWL_TITLEBAR_SEGMENTS_MAX];
	float ground[4];
	float colour[4];
	unsigned first;
	unsigned part;
	int32_t total;
	int32_t more;
	int32_t pen;
	int32_t baseline;
	int hovered;

	/* A breadcrumb being edited is a field in its place. */
	baseline = y + size / 2 + 5;
	if (shell_titlebar.field.surface == surface && shell_titlebar.field.id == control->id) {
		shell_ground(server, 0.95f * fade, ground);
		glass_draw_solid(server, command, (float)x, (float)y + 2.0f, (float)width, (float)size - 4.0f, 8.0f, ground);
		shell_draw_field_text(server, command, x + CRUMB_TEXT_INSET, baseline, width - 20, ink, fade);
		if (recording != 0U)
			shell_add_field(surface, docked, control->id, x, y, width, size, x + CRUMB_TEXT_INSET);
		return;
	}

	/* A box always shows its text in the box, whatever its parts are. */
	if ((control->value & KWL_BREADCRUMB_BOXED) != 0U) {
		shell_draw_crumb_box(server, command, surface, docked, control, x, y, width, size, ink, fade, recording);
		return;
	}

	/* Nothing to show. */
	if (control->segment_count == 0U || width <= 0)
		return;

	/* The parts' widths, and as many from the last as fit (with "..." before them when not all do). */
	for (part = 0; part < control->segment_count; part++)
		widths[part] = glass_text_width(server, SIZE_BAR, control->segments[part]) + 2 * CRUMB_PADDING;
	more = glass_text_width(server, SIZE_BAR, ellipsis) + CRUMB_PADDING + CRUMB_ARROW;
	first = control->segment_count - 1U;
	total = widths[first];
	while (first > 0U) {
		if (total + CRUMB_ARROW + widths[first - 1U] + more > width && first > 1U)
			break;
		if (first == 1U && total + CRUMB_ARROW + widths[0] > width)
			break;
		first--;
		total += CRUMB_ARROW + widths[first];
	}

	/* "..." for the parts left out; it goes to the nearest of them (lit when a drag and drop is over it). */
	pen = x;
	if (first > 0U) {
		shell_draw_drop_part(server, command, surface, control->id, first - 1U, pen, y, more - CRUMB_ARROW, size, fade);
		shell_colour(colour, ink, fade);
		colour[3] *= 0.6f;
		glass_draw_text(server, command, SIZE_BAR, pen + CRUMB_PADDING / 2, baseline, ellipsis, more, colour);
		if (recording != 0U)
			shell_add_hit(surface, docked, KIND_CRUMB, control->id, first - 1U, pen, y, more - CRUMB_ARROW, size);
		pen += more - CRUMB_ARROW;
		glass_draw_glyph(server, command, SIZE_BAR, GLASS_ARROW_GLYPH, pen + 2, baseline, colour);
		pen += CRUMB_ARROW;
	}

	/* Each part: lit under the pointer, the last one dark, the others quieter, an arrow after each but the last. */
	for (part = first; part < control->segment_count; part++) {
		hovered = shell_hovered(server, pen, y, widths[part], size);
		if (hovered != 0 && control->enabled != 0U) {
			shell_lit_ground(server, 0U, fade, ground);
			glass_draw_solid(server, command, (float)pen, (float)y + 2.0f, (float)widths[part], (float)size - 4.0f, 8.0f, ground);
		}

		/* The part a drag and drop is over, lit as a target. */
		shell_draw_drop_part(server, command, surface, control->id, part, pen, y, widths[part], size, fade);

		/* The label. */
		shell_colour(colour, ink, fade);
		if (part + 1U < control->segment_count)
			colour[3] *= 0.65f;
		glass_draw_text(server, command, SIZE_BAR, pen + CRUMB_PADDING, baseline, control->segments[part], x + width - pen - CRUMB_PADDING, colour);
		if (recording != 0U)
			shell_add_hit(surface, docked, KIND_CRUMB, control->id, part, pen, y, widths[part], size);
		pen += widths[part];

		/* The arrow before the next part. */
		if (part + 1U < control->segment_count) {
			shell_colour(colour, ink, fade);
			colour[3] *= 0.4f;
			glass_draw_glyph(server, command, SIZE_BAR, GLASS_ARROW_GLYPH, pen + 2, baseline, colour);
			pen += CRUMB_ARROW;
		}
	}
}

/*
 * Draws a breadcrumb that is a box always (KWL_BREADCRUMB_BOXED, the
 * browser's address) while it is not edited: a rounded box, paler than the
 * field it becomes and lighter under the pointer, filled from the left as
 * far as a load of its address has come (KWL_BREADCRUMB_PROGRESS_MASK), with the client's text
 * (its URL) where the field's text goes, or the placeholder, paler.  The
 * whole box is a field to press (shell_act edits it).
 */
static void
shell_draw_crumb_box(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	unsigned docked,
	const struct kwl_titlebar_control *control,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t size,
	const float *ink,
	float fade,
	unsigned recording)
{
	const char *text;
	float ground[4];
	float colour[4];
	float load[4];
	unsigned share;
	int32_t baseline;
	int hovered;

	/* Nothing in no room. */
	if (width <= 0)
		return;

	/* The box, lighter under the pointer (when the control works). */
	baseline = y + size / 2 + 5;
	hovered = shell_hovered(server, x, y, width, size);
	shell_ground(server, 0.55f * fade, ground);
	if (hovered != 0 && control->enabled != 0U)
		ground[3] = 0.72f * fade;
	glass_draw_solid(server, command, (float)x, (float)y + 2.0f, (float)width, (float)size - 4.0f, 8.0f, ground);

	/* A load under way fills the box from the left, in the ink's colour, faintly. */
	share = (control->value & KWL_BREADCRUMB_PROGRESS_MASK) >> KWL_BREADCRUMB_PROGRESS_SHIFT;
	if (share > 1U) {
		shell_colour(load, ink, fade);
		load[3] *= 0.16f;
		glass_draw_solid(server, command, (float)x, (float)y + 2.0f, (float)width * (float)(share - 1U) / 1000.0f, (float)size - 4.0f, 8.0f, load);
	}

	/* The client's text, or the placeholder, paler. */
	text = control->text;
	shell_colour(colour, ink, fade);
	if (text == NULL || text[0] == '\0') {
		text = control->placeholder;
		colour[3] *= 0.45f;
	}

	/* The text, when there is one, where the field's starts. */
	if (text != NULL)
		glass_draw_text(server, command, SIZE_BAR, x + CRUMB_TEXT_INSET, baseline, text, width - 20, colour);

	/* It can be pressed. */
	if (recording != 0U)
		shell_add_field(surface, docked, control->id, x, y, width, size, x + CRUMB_TEXT_INSET);
}

/*
 * Draws the field's text from x on a baseline within a width: the
 * selection's tint, the text and the cursor.  A text wider than the field
 * is drawn from its first character shown (shell_field_scroll), as many
 * whole characters as fit, so that the cursor stays in sight.  Text being
 * composed is drawn at the cursor on its ground (compose-text.c), between
 * the text before it and the text after it.  With nothing composed, a line
 * with right-to-left text shown has its cursor and its selection where its
 * characters are drawn, in the order it is read.  In kana input the cursor
 * is a block over the next character, redrawn inside it in the ink's
 * opposite, also while a text is composed (at the input method's cursor).
 */
static void
shell_draw_field_text(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t baseline,
	int32_t width,
	const float *ink,
	float fade)
{
	struct kwl_compose_place place;
	struct kwl_line_span spans[KWL_LINE_SPANS];
	struct shell_field *field;
	size_t used;
	size_t preedit_length;
	size_t shown_length;
	size_t first;
	size_t at;
	size_t next;
	int32_t preedit_width;
	int32_t shown_width;
	int32_t character_width;
	float colour[4];
	size_t start;
	size_t end;
	int32_t start_x;
	int32_t end_x;
	int32_t cursor_x;
	int32_t after_x;
	int32_t cell;
	int32_t block;
	size_t shown_end;
	unsigned span_count;
	unsigned span;
	unsigned kept;
	int kana;

	/* Kana input draws a block, by the compositor's own field's mode. */
	kana = 0;
	if (server->ime != NULL && server->ime->field_mode == KWL_IME_MODE_KANA)
		kana = 1;

	/* The input method's preedit, and the first character shown: the text to the cursor and the preedit fit. */
	field = &shell_titlebar.field;
	preedit_length = strlen(field->preedit);
	preedit_width = glass_text_width(server, SIZE_BAR, field->preedit);

	/* The block of kana input takes room past the cursor, as the preedit does. */
	cell = shell_field_block_width(server);
	shell_field_scroll(server, width - preedit_width - cell);
	first = field->scroll;

	/* The selection's ends in order, an end before the first character shown at it. */
	start = field->anchor;
	end = field->cursor;
	if (start > end) {
		start = field->cursor;
		end = field->anchor;
	}

	/* A selection that starts out of sight is tinted from the field's start. */
	if (start < first)
		start = first;
	if (end < first)
		end = first;

	/* With nothing composed, the line shown, and where the cursor and the selection are when it has right-to-left text. */
	cursor_x = -1;
	span_count = 0U;
	shown_end = first;
	used = 1U;
	if (preedit_length == 0U) {
		shown_end = shell_field_end(server, width);
		memcpy(shell_field_line, field->text + first, shown_end - first);
		shell_field_line[shown_end - first] = '\0';
		used = shown_end - first + 1U;
		cursor_x = glass_text_caret(server, SIZE_BAR, shell_field_line, field->cursor - first);

		/* A line with right-to-left text also places the selection's parts. */
		if (cursor_x >= 0)
			span_count = glass_text_spans(server, SIZE_BAR, shell_field_line, start - first, end - first, spans);
	}

	/* Such a line has a bar for kana input too: the block's character is not the one beside it on the screen. */
	if (cursor_x >= 0) {
		cell = 0;
	} else {
		/* Where the selection's ends and the cursor are: the widths of the text shown before them. */
		memcpy(shell_field_line, field->text + first, start - first);
		shell_field_line[start - first] = '\0';
		start_x = glass_text_width(server, SIZE_BAR, shell_field_line);
		memcpy(shell_field_line, field->text + first, end - first);
		shell_field_line[end - first] = '\0';
		end_x = glass_text_width(server, SIZE_BAR, shell_field_line);
		memcpy(shell_field_line, field->text + first, field->cursor - first);
		shell_field_line[field->cursor - first] = '\0';
		cursor_x = glass_text_width(server, SIZE_BAR, shell_field_line);

		/* The longest line written is wiped below. */
		if (end - first + 1U > used)
			used = end - first + 1U;

		/* The selection is one part. */
		if (end > start) {
			spans[0].left = start_x;
			spans[0].right = end_x;
			span_count = 1U;
		}
	}

	/*
	 * The selection's tint, within the field's width as the text is
	 * (BUG-181: the selection of a long URL was drawn past the field, out of
	 * the title bar).
	 */
	for (span = 0; span < span_count; span++) {
		start_x = spans[span].left;
		end_x = spans[span].right;
		if (start_x > width)
			start_x = width;
		if (end_x > width)
			end_x = width;

		/* Nothing of a part past the field shows. */
		if (end_x <= start_x)
			continue;
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.25f * fade, colour);
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)(x + start_x), (float)(baseline - 14), (float)(end_x - start_x), 18.0f, 2.0f, colour);
		kwl_accent_done(server, kept);
	}

	shell_colour(colour, ink, fade);

	/* While text is composed: the text before the cursor, then the composed text at the cursor, and the line then holds what follows. */
	if (preedit_length != 0U) {
		shown_length = field->cursor - first;
		memcpy(shell_field_line, field->text + first, shown_length);
		shell_field_line[shown_length] = '\0';
		if (shown_length + 1U > used)
			used = shown_length + 1U;

		/* Draws it, when there is some. */
		if (shown_length != 0U)
			glass_draw_text(server, command, SIZE_BAR, x, baseline, shell_field_line, width, colour);

		/* The composed text at the cursor, on its ground. */
		place.size = SIZE_BAR;
		place.x = x + cursor_x;
		place.baseline = baseline;
		place.room = width - cursor_x;
		place.ground_above = 14;
		place.ground_height = 18;
		place.caret_above = 13;
		place.caret_height = 16;
		place.kana = kana;
		(void)kwl_compose_text_draw(server, command, &place, field->preedit, &field->preedit_range, colour);
		shown_length = 0U;

		/* What is drawn so far ends past the composed text. */
		shown_width = cursor_x + preedit_width;

		/* The characters after the cursor, as many as fit whole (no dots: the cursor may be at the field's end). */
		at = field->cursor;
		while (at < field->length) {
			character_width = shell_field_char_width(server, at, &next);

			/* A character that would pass the field's end is the first one not shown. */
			if (shown_width + character_width > width)
				break;
			memcpy(shell_field_line + shown_length, field->text + at, next - at);
			shown_length += next - at;
			shown_width += character_width;
			at = next;
		}
	} else {
		/* The line shown, again: measuring may have cut it. */
		shown_length = shown_end - first;
		memcpy(shell_field_line, field->text + first, shown_length);
		at = shown_end;
	}

	/* Where what is shown ends, for a click. */
	field->shown = at;

	/* The whole line (or, while text is composed, what follows it from the composed text's right end). */
	shell_field_line[shown_length] = '\0';
	if (shown_length + 1U > used)
		used = shown_length + 1U;

	/* What follows the composed text starts past it. */
	after_x = 0;
	if (preedit_length != 0U)
		after_x = cursor_x + preedit_width;

	/* Draws it, unless the composed text left nothing after it. */
	if (preedit_length == 0U || shown_length != 0U)
		glass_draw_text(server, command, SIZE_BAR, x + after_x, baseline, shell_field_line, width - after_x, colour);

	/* The line drawn holds the text: it does not stay. */
	shell_wipe(shell_field_line, used);

	/*
	 * The field's cursor.  While text is composed, the input method's was
	 * drawn with it, but for a block of kana input after its last character,
	 * which goes where the text after it was drawn (only now, so that the
	 * block stays on top of it).
	 */
	if (preedit_length != 0U) {
		if (!kana || !field->preedit_range.caret)
			return;
		if (field->preedit_range.begin != preedit_length || preedit_width >= width - cursor_x)
			return;
		cursor_x += preedit_width;
	} else if (cursor_x > width) {
		return;
	}

	/* A block of kana input, within the field; a bar otherwise. */
	block = cell;
	if (block > width - cursor_x)
		block = width - cursor_x;

	/* The block, with the character under it. */
	if (block > 0) {
		shell_draw_field_block(server, command, x + cursor_x, baseline, block, colour);
		return;
	}

	/* The bar. */
	glass_draw_solid(server, command, (float)(x + cursor_x), (float)(baseline - 13), 1.5f, 16.0f, 0.0f, colour);
}

/*
 * The width of the field's block caret: the next character's, or one em at
 * the text's end, in kana input with nothing selected, or with a text
 * composed and the input method's cursor shown; else 0 (the bar, or no
 * cursor while a segment is converted), as for a character of no width.
 */
static int32_t
shell_field_block_width(
	struct kwl_server *server)
{
	const struct shell_field *field;
	size_t next;
	int32_t width;

	/* Kana input only (the compositor's own field's mode, kept by the input mode's tick). */
	if (server->ime == NULL || server->ime->field_mode != KWL_IME_MODE_KANA)
		return 0;

	/* A composed text takes the selection's place, and has a cursor only where the input method shows one. */
	field = &shell_titlebar.field;
	if (field->preedit[0] != '\0') {
		if (!field->preedit_range.caret)
			return 0;
	} else if (field->anchor != field->cursor) {
		return 0;
	}

	/* At the end, one full-width character; else the next character, as the right arrow passes it. */
	if (field->cursor >= field->length)
		return FIELD_EM;

	/* The next character's width. */
	width = shell_field_char_width(server, field->cursor, &next);
	return width;
}

/* Draws the block caret at x in the field's ink, and the character under it in the ink's opposite. */
static void
shell_draw_field_block(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t baseline,
	int32_t width,
	const float *ink)
{
	const struct shell_field *field;
	float opposite[4];
	float light;
	size_t next;
	size_t length;
	int32_t character_width;

	/* The block, where the bar would stand. */
	glass_draw_solid(server, command, (float)x, (float)(baseline - 13), (float)width, 16.0f, 0.0f, ink);

	/* Past the end nothing is under it. */
	field = &shell_titlebar.field;
	if (field->cursor >= field->length)
		return;

	/* A block cut narrower than its character leaves it covered. */
	character_width = shell_field_char_width(server, field->cursor, &next);
	if (character_width > width)
		return;

	/* White on a dark ink, black on a light one. */
	light = 0.299f * ink[0] + 0.587f * ink[1] + 0.114f * ink[2];
	opposite[0] = light < 0.5f ? 1.0f : 0.0f;
	opposite[1] = opposite[0];
	opposite[2] = opposite[0];
	opposite[3] = ink[3];

	/* The character again, inside the block; the copy is wiped, the text may be secret. */
	length = next - field->cursor;
	memcpy(shell_field_line, field->text + field->cursor, length);
	shell_field_line[length] = '\0';
	glass_draw_text(server, command, SIZE_BAR, x, baseline, shell_field_line, width, opposite);
	shell_wipe(shell_field_line, length);
}

/*
 * Moves the field's first character shown so that the text from it to the
 * cursor fits in a room (the field's width less the preedit's): forward
 * when the cursor went past the field's end, to the cursor when it went
 * before the first one, and back while the text from there to its end
 * still fits (a text that got shorter shows as much as it can).
 */
static void
shell_field_scroll(
	struct kwl_server *server,
	int32_t room)
{
	struct shell_field *field;
	size_t previous;
	size_t next;
	size_t at;
	int32_t before;
	int32_t tail;
	int32_t character_width;

	/* Within the text (a suggestion or the client's text may have made it shorter). */
	field = &shell_titlebar.field;
	if (field->scroll > field->length)
		field->scroll = field->length;

	/* On a character's first byte. */
	while (field->scroll > 0U && ((unsigned char)field->text[field->scroll] & 0xc0U) == 0x80U)
		field->scroll--;

	/* A cursor before the first character shown brings the text back to it. */
	if (field->scroll > field->cursor)
		field->scroll = field->cursor;

	/* The width of the text from the first character shown to the cursor. */
	before = 0;
	at = field->scroll;
	while (at < field->cursor) {
		character_width = shell_field_char_width(server, at, &next);
		before += character_width;
		at = next;
	}

	/* Forward, a character at a time, until the text before the cursor fits. */
	while (before > room && field->scroll < field->cursor) {
		character_width = shell_field_char_width(server, field->scroll, &next);
		before -= character_width;
		field->scroll = next;
	}

	/* The width of the text from the first character shown to its end, as far as it may still fit (a long text is not measured whole). */
	tail = before;
	at = field->cursor;
	while (at < field->length && tail <= room) {
		character_width = shell_field_char_width(server, at, &next);
		tail += character_width;
		at = next;
	}

	/* Back, a character at a time, while the text from there to its end still fits. */
	while (field->scroll > 0U) {
		previous = shell_field_step(field->scroll, -1);
		character_width = shell_field_char_width(server, previous, &next);

		/* The character before would push the cursor or the text's end out of the room. */
		if (tail + character_width > room)
			break;
		tail += character_width;
		field->scroll = previous;
	}
}

/*
 * Finds where the text shown from the field's first character ends: after as
 * many whole characters as fit in the width, but never before the cursor.
 */
static size_t
shell_field_end(
	struct kwl_server *server,
	int32_t width)
{
	const struct shell_field *field;
	size_t at;
	size_t next;
	int32_t shown_width;
	int32_t character_width;

	/* A character at a time from the first one shown. */
	field = &shell_titlebar.field;
	at = field->scroll;
	shown_width = 0;
	while (at < field->length) {
		character_width = shell_field_char_width(server, at, &next);

		/* Past the cursor, a character that would pass the field's end is the first one not shown. */
		if (at >= field->cursor && shown_width + character_width > width)
			break;
		shown_width += character_width;
		at = next;
	}

	/* Succeeded: the offset after the last one shown. */
	return at;
}

/* Measures the field's character at a byte offset, and finds the offset after it. */
static int32_t
shell_field_char_width(
	struct kwl_server *server,
	size_t at,
	size_t *next)
{
	char character[8];
	size_t length;
	int32_t width;

	/* The character's bytes (a broken sequence's first few). */
	*next = shell_field_step(at, 1);
	length = *next - at;
	if (length >= sizeof(character))
		length = sizeof(character) - 1U;
	memcpy(character, shell_titlebar.field.text + at, length);
	character[length] = '\0';

	/* Its width as the field's text draws it. */
	width = glass_text_width(server, SIZE_BAR, character);

	/* Succeeded: the width. */
	return width;
}

/* Draws a progress control: a short bar with the share done in the accent (a third of it when the share is not known). */
static void
shell_draw_progress(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_titlebar_control *control,
	int32_t x,
	int32_t y,
	int32_t size,
	float fade)
{
	static const float track[4] = { 0.12f, 0.16f, 0.24f, 0.14f };
	float colour[4];
	float share;
	unsigned kept;

	/* The share done. */
	share = (float)control->value / 1000.0f;
	if (control->value > 1000U)
		share = 0.33f;

	/* The track and the share over it. */
	memcpy(colour, track, sizeof(colour));
	colour[3] *= fade;
	glass_draw_solid(server, command, (float)x + 4.0f, (float)(y + size / 2 - 3), (float)size - 8.0f, 6.0f, 3.0f, colour);
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, fade, colour);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)x + 4.0f, (float)(y + size / 2 - 3), ((float)size - 8.0f) * share, 6.0f, 3.0f, colour);
	kwl_accent_done(server, kept);
}

/*
 * Lays out a window's tabs in an area: each tab's width and whether it is
 * shown, and the strip's arrows, "+" and "...".  The tabs get the width
 * they would like when all fit, the same narrower width (not below the
 * least) when they do not, and otherwise the strip scrolls: as many least
 * tabs as fit, from the first the arrows chose, brought to the active tab
 * once after each commit.  Returns how many tabs there are.
 */
static unsigned
shell_tabs_layout(
	struct kwl_server *server,
	struct kwl_titlebar_model *model,
	const struct kwl_menu_area *area,
	int32_t size,
	unsigned has_menu,
	struct shell_tab *tabs,
	struct shell_strip *strip)
{
	const struct kwl_titlebar_state *state;
	const struct kwl_titlebar_tab *tab;
	unsigned count;
	unsigned index;
	unsigned active;
	int32_t room;
	int32_t total;
	int32_t width;
	int32_t x;

	/* Each tab and the width it would like. */
	state = &model->shown;
	count = state->tab_count;
	active = count;
	total = 0;
	for (index = 0; index < count; index++) {
		tab = &state->tabs[index];
		width = shell_tab_natural(server, tab);
		tabs[index].tab = tab;
		tabs[index].natural = width;
		tabs[index].shown = 1;
		tabs[index].width = width;
		tabs[index].x = 0;
		total += width + TAB_GAP;
		if ((tab->flags & KWL_TAB_ACTIVE) != 0U && active == count)
			active = index;
	}

	/* The room for the tabs: the area without "+" and "..." (when the window has a menu). */
	memset(strip, 0, sizeof(*strip));
	strip->shown = count;
	room = area->right - area->x;
	if ((state->options & KWL_TABS_NEW_BUTTON) != 0U) {
		strip->new_button = 1;
		room -= size + TAB_GAP;
	}

	/* "..." for the window's menu. */
	if (has_menu != 0U) {
		strip->overflow = 1;
		room -= size + SIDE_GAP;
	}

	/* All fit as they would like. */
	strip->start = area->x;
	if (total <= room + TAB_GAP)
		return count;

	/* All fit narrower, the same width each (none wider than it would like). */
	if (count > 0U && (int32_t)count * (TAB_LEAST + TAB_GAP) <= room + TAB_GAP) {
		width = (room + TAB_GAP) / (int32_t)count - TAB_GAP;
		for (index = 0; index < count; index++) {
			if (tabs[index].width > width)
				tabs[index].width = width;
		}

		/* The narrowed tabs. */
		return count;
	}

	/* Otherwise the strip scrolls between its arrows, and "..." holds the tabs out of sight. */
	strip->scrolling = 1;
	if (strip->overflow == 0U) {
		strip->overflow = 1;
		room -= size + SIDE_GAP;
	}

	/* The arrows at both ends, and as many least tabs as fit between them. */
	room -= 2 * (size + TAB_GAP);
	strip->start = area->x + size + TAB_GAP;
	strip->shown = 1;
	if (room > TAB_LEAST)
		strip->shown = (unsigned)((room + TAB_GAP) / (TAB_LEAST + TAB_GAP));
	if (strip->shown > count)
		strip->shown = count;

	/* The active tab comes into sight once after each commit; the arrows choose otherwise. */
	if (model->tab_seen != model->generation && active < count) {
		if (active < model->tab_first)
			model->tab_first = active;
		if (active >= model->tab_first + strip->shown)
			model->tab_first = active + 1U - strip->shown;
	}

	/* The commit is seen, and the strip does not scroll past its last tab. */
	model->tab_seen = model->generation;
	if (model->tab_first + strip->shown > count)
		model->tab_first = count - strip->shown;
	strip->first = model->tab_first;

	/* The tabs in sight share the room; the others are hidden. */
	width = TAB_LEAST;
	if (strip->shown > 0U)
		width = (room + TAB_GAP) / (int32_t)strip->shown - TAB_GAP;
	x = strip->start;
	for (index = 0; index < count; index++) {
		tabs[index].shown = 0;
		if (index < strip->first || index >= strip->first + strip->shown)
			continue;
		tabs[index].shown = 1;
		tabs[index].width = width;
		if (tabs[index].natural < width)
			tabs[index].width = tabs[index].natural;
		tabs[index].x = x;
		x += tabs[index].width + TAB_GAP;
	}

	/* The tabs of the scrolled strip. */
	return count;
}

/*
 * Tells the width a tab would like: its title, its padding, its close
 * button and its dot, within the widest and the least a tab is.
 */
static int32_t
shell_tab_natural(
	struct kwl_server *server,
	const struct kwl_titlebar_tab *tab)
{
	int32_t width;

	/* The title and its padding. */
	width = glass_text_width(server, SIZE_BAR, tab->title) + 2 * TAB_PADDING;

	/* The close button's room, and the dot's. */
	if ((tab->flags & KWL_TAB_CLOSABLE) != 0U)
		width += TAB_CLOSE;
	if ((tab->flags & KWL_TAB_ATTENTION) != 0U)
		width += TAB_ATTENTION;

	/* Within the widest and the least. */
	if (width > TAB_MOST)
		width = TAB_MOST;
	if (width < TAB_LEAST)
		width = TAB_LEAST;
	return width;
}

/*
 * Tells the room a window's tab strip would like: each tab as wide as it
 * would like, "+" when the client asks for it, and "..." for a window
 * with a menu (a floating titlebar's buttons, the larger of the two).
 */
static int32_t
shell_tabs_need(
	struct kwl_server *server,
	struct kwl_object *surface,
	const struct kwl_titlebar_model *model)
{
	unsigned has_menu;
	unsigned index;
	int32_t need;

	/* Each tab and the gap after it. */
	need = 0;
	for (index = 0; index < model->shown.tab_count; index++)
		need += shell_tab_natural(server, &model->shown.tabs[index]) + TAB_GAP;

	/* "+". */
	if ((model->shown.options & KWL_TABS_NEW_BUTTON) != 0U)
		need += CONTROL_SIZE + TAB_GAP;

	/* "..." for the window's menu. */
	has_menu = shell_has_menu(surface);
	if (has_menu != 0U)
		need += CONTROL_SIZE + SIDE_GAP;
	return need;
}

/* Draws a window's tabs in an area, with the strip's arrows, "+" and "...", and records where they are. */
static void
shell_draw_tabs(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	unsigned docked,
	const struct kwl_menu_area *area,
	const float *ink,
	float fade)
{
	static struct shell_tab tabs[SHELL_TABS];
	static int32_t closes[SHELL_TABS];
	static uint32_t ids[SHELL_TABS];
	static const char *labels[SHELL_TABS];
	struct kwl_titlebar_control button;
	const struct kwl_menu_item *tops[1];
	const struct kwl_menu_model *menu;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	struct kwl_object *place;
	struct shell_strip strip;
	uint32_t checksum;
	unsigned has_menu;
	unsigned recording;
	unsigned count;
	unsigned index;
	unsigned hidden;
	int32_t buttons[4];
	int32_t size;
	int32_t right;
	int32_t x;
	int32_t y;

	/* The model, and whether the window has a menu for "...". */
	(void)shell_mode(surface, &model, &titlebar);
	has_menu = 0;
	menu = kwl_menu_of_surface(surface, &place);
	if (menu != NULL)
		has_menu = kwl_menu_children(menu, KWL_MENU_ROOT, tops, 1U);

	/* Places are recorded only where they are seen as they are (as for the controls). */
	recording = 0;
	if (!server->layer_on && server->anim == NULL && fade >= 1.0f)
		recording = 1;

	/* The layout. */
	size = CONTROL_SIZE;
	if (docked != 0U)
		size = CONTROL_SIZE_DOCKED;
	y = area->top + (area->height - size) / 2;
	count = shell_tabs_layout(server, model, area, size, has_menu, tabs, &strip);

	/* The tabs one after another from the strip's start (a scrolled strip placed them already). */
	x = strip.start;
	for (index = 0; index < count && strip.scrolling == 0U; index++) {
		tabs[index].x = x;
		x += tabs[index].width + TAB_GAP;
	}

	/* Each tab in sight. */
	checksum = shell_mix(2166136261U, docked);
	checksum = shell_mix(checksum, 0x7ab5U);
	for (index = 0; index < count; index++) {
		closes[index] = -1;
		checksum = shell_mix(checksum, tabs[index].tab->id);
		checksum = shell_mix(checksum, tabs[index].shown);
		if (tabs[index].shown == 0U)
			continue;
		shell_draw_tab(server, command, surface, docked, &tabs[index], y, size, ink, fade, recording, &closes[index]);
		checksum = shell_mix(checksum, (uint32_t)(tabs[index].x - area->origin));
		checksum = shell_mix(checksum, (uint32_t)tabs[index].width);
		checksum = shell_mix(checksum, tabs[index].tab->flags);
		checksum = shell_mix(checksum, (uint32_t)(closes[index] + 1));
	}

	/* The buttons drawn as controls without events of their own: an arrow, "+". */
	memset(&button, 0, sizeof(button));
	button.enabled = 1;
	buttons[0] = -1;
	buttons[1] = -1;
	buttons[2] = -1;
	buttons[3] = -1;

	/* The arrows of a scrolled strip, pale at its ends. */
	if (strip.scrolling != 0U) {
		button.role = KWL_CONTROL_BACK;
		button.enabled = 0;
		if (strip.first > 0U)
			button.enabled = 1;
		buttons[0] = area->x;
		shell_draw_button(server, command, surface, docked, &button, buttons[0], y, size, size, KIND_SCROLL, ink, fade, 0U);
		if (recording != 0U && button.enabled != 0U)
			shell_add_hit(surface, docked, KIND_SCROLL, 0U, 0U, buttons[0], y, size, size);

		/* The right arrow after the last tab's room. */
		button.role = KWL_CONTROL_FORWARD;
		button.enabled = 0;
		if (strip.first + strip.shown < count)
			button.enabled = 1;
		right = area->right;
		if (strip.overflow != 0U)
			right -= size + SIDE_GAP;
		if (strip.new_button != 0U)
			right -= size + TAB_GAP;
		buttons[1] = right - size;
		shell_draw_button(server, command, surface, docked, &button, buttons[1], y, size, size, KIND_SCROLL, ink, fade, 0U);
		if (recording != 0U && button.enabled != 0U)
			shell_add_hit(surface, docked, KIND_SCROLL, 0U, 1U, buttons[1], y, size, size);
		checksum = shell_mix(checksum, strip.first);
	}

	/* "+" after the tabs (after the right arrow of a scrolled strip). */
	if (strip.new_button != 0U) {
		button.role = KWL_CONTROL_PRIMARY_ACTION;
		button.enabled = 1;
		buttons[2] = x;
		if (strip.scrolling != 0U)
			buttons[2] = buttons[1] + size + TAB_GAP;
		shell_draw_button(server, command, surface, docked, &button, buttons[2], y, size, size, KIND_NEW_TAB, ink, fade, 0U);
		if (recording != 0U)
			shell_add_hit(surface, docked, KIND_NEW_TAB, 0U, 0U, buttons[2], y, size, size);
		checksum = shell_mix(checksum, (uint32_t)(buttons[2] - area->origin));
	}

	/* The tabs out of sight, for "...". */
	hidden = 0;
	for (index = 0; index < count; index++) {
		if (tabs[index].shown != 0U)
			continue;
		ids[hidden] = tabs[index].tab->id;
		labels[hidden] = tabs[index].tab->title;
		hidden++;
	}

	/* "..." at the right end: the tabs out of sight, then the window's menu (menu-shell.c). */
	if (strip.overflow != 0U) {
		buttons[3] = area->right - size;
		shell_draw_button(server, command, surface, docked, NULL, buttons[3], y, size, size, KIND_BUTTON, ink, fade, 0U);
		if (recording != 0U)
			kwl_menu_add_overflow(surface, docked, area, buttons[3], size, ids, labels, hidden);
		checksum = shell_mix(checksum, 0xffffffffU);
	}

	/* A new layout is logged for the tests that click the tabs. */
	if (recording != 0U)
		shell_log_strip(surface, docked, tabs, count, closes, y, size, buttons, checksum);
}

/*
 * Draws one tab: a white face with a fine edge when active, otherwise a
 * faint wash of the ink (seen on the white system bar as on the glass)
 * that deepens under the pointer, a dot when it wants attention, its title
 * (cut in the middle), and its close button when it is closable and active
 * or under the pointer; records it and its close button (where that is
 * drawn).
 */
static void
shell_draw_tab(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	unsigned docked,
	const struct shell_tab *tab,
	int32_t y,
	int32_t size,
	const float *ink,
	float fade,
	unsigned recording,
	int32_t *close_x)
{
	float ground[4];
	float colour[4];
	unsigned active;
	unsigned closable;
	unsigned shows_close;
	unsigned kept;
	int32_t text_x;
	int32_t text_room;
	int32_t close;
	int hovered;
	int over_close;

	/* The tab's state, and whether the pointer is on it. */
	active = 0;
	if ((tab->tab->flags & KWL_TAB_ACTIVE) != 0U)
		active = 1;
	closable = 0;
	if ((tab->tab->flags & KWL_TAB_CLOSABLE) != 0U)
		closable = 1;
	hovered = shell_hovered(server, tab->x, y, tab->width, size);
	shows_close = 0;
	if (closable != 0U && (active != 0U || hovered != 0))
		shows_close = 1;

	/* An inactive tab's face: a faint wash of the ink, deeper under the pointer. */
	if (active == 0U) {
		shell_colour(ground, ink, 0.07f * fade);
		if (hovered != 0)
			shell_colour(ground, ink, 0.13f * fade);
		glass_draw_solid(server, command, (float)tab->x, (float)y, (float)tab->width, (float)size, (float)(size / 2), ground);
	}

	/* The active tab's: a fine edge of the ink, and white within it. */
	if (active != 0U) {
		shell_colour(ground, ink, 0.16f * fade);
		glass_draw_solid(server, command, (float)(tab->x - 1), (float)(y - 1), (float)(tab->width + 2), (float)(size + 2), (float)(size / 2 + 1), ground);
		shell_ground(server, 0.97f * fade, ground);
		glass_draw_solid(server, command, (float)tab->x, (float)y, (float)tab->width, (float)size, (float)(size / 2), ground);
	}

	/* A dot before the title of a tab that wants attention. */
	text_x = tab->x + TAB_PADDING;
	if ((tab->tab->flags & KWL_TAB_ATTENTION) != 0U) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, fade, colour);
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)text_x, (float)(y + size / 2 - 3), 6.0f, 6.0f, 3.0f, colour);
		kwl_accent_done(server, kept);
		text_x += TAB_ATTENTION;
	}

	/* The title, cut in the middle (names often differ only at their end), before the close button when it is drawn. */
	text_room = tab->x + tab->width - TAB_PADDING - text_x;
	if (shows_close != 0U)
		text_room -= TAB_CLOSE - TAB_PADDING / 2;
	shell_colour(colour, ink, fade);
	if (active == 0U)
		colour[3] *= 0.75f;
	glass_draw_text_middle(server, command, SIZE_BAR, text_x, y + size / 2 + 5, tab->tab->title, text_room, colour);

	/* The tab can be pressed. */
	if (recording != 0U)
		shell_add_hit(surface, docked, KIND_TAB, tab->tab->id, 0U, tab->x, y, tab->width, size);

	/* The close button of a closable tab that is active or under the pointer, recorded over the tab. */
	*close_x = -1;
	if (shows_close == 0U)
		return;
	close = tab->x + tab->width - TAB_CLOSE - 2;
	over_close = shell_hovered(server, close, y + (size - TAB_CLOSE) / 2, TAB_CLOSE, TAB_CLOSE);
	if (over_close != 0) {
		ground[3] = 0.9f * fade;
		ground[0] = 0.85f;
		ground[1] = 0.87f;
		ground[2] = 0.9f;
		glass_draw_solid(server, command, (float)close, (float)(y + (size - TAB_CLOSE) / 2), (float)TAB_CLOSE, (float)TAB_CLOSE, (float)(TAB_CLOSE / 2), ground);
	}

	/* The cross, recorded over the tab. */
	shell_colour(colour, ink, fade);
	glass_draw_icon(server, command, GLASS_ICON_CLOSE, close + (TAB_CLOSE - 12) / 2, y + (size - 12) / 2, 12U, colour);
	if (recording != 0U)
		shell_add_hit(surface, docked, KIND_TAB_CLOSE, tab->tab->id, 0U, close, y + (size - TAB_CLOSE) / 2, TAB_CLOSE, TAB_CLOSE);
	*close_x = close;
}

/* Carries out a released region of a tab strip: a tab, its close button, "+", or an arrow. */
static void
shell_act_tabs(
	struct kwl_server *server,
	const struct shell_hit *hit,
	struct kwl_titlebar_model *model,
	struct kwl_object *titlebar)
{
	/* Each region's event, or the arrows' scroll. */
	switch (hit->kind) {
	case KIND_TAB:
		kwl_titlebar_send_tab(titlebar, hit->id, KWL_TAB_EVENT_ACTIVATED);
		break;
	case KIND_TAB_CLOSE:
		kwl_titlebar_send_tab(titlebar, hit->id, KWL_TAB_EVENT_CLOSE);
		break;
	case KIND_NEW_TAB:
		kwl_titlebar_send_tab(titlebar, 0U, KWL_TAB_EVENT_NEW);
		break;
	case KIND_SCROLL:
		/* The strip moves one tab (the layout keeps it within the tabs). */
		if (hit->detail == 0U && model->tab_first > 0U)
			model->tab_first--;
		if (hit->detail != 0U)
			model->tab_first++;
		printf("KWL TITLEBAR strip scroll client=%llu surface=%u first=%u\n", (unsigned long long)hit->surface->client->number, hit->surface->id, model->tab_first);
		break;
	default:
		break;
	}

	/* A new frame shows it. */
	server->dirty = 1;
}

/* Returns the icon of a role. */
static unsigned
shell_icon(
	uint32_t role)
{
	/* Each role's icon. */
	switch (role) {
	case KWL_CONTROL_BACK:
		return GLASS_ICON_BACK;
	case KWL_CONTROL_FORWARD:
		return GLASS_ICON_FORWARD;
	case KWL_CONTROL_UP:
		return GLASS_ICON_UP;
	case KWL_CONTROL_HOME:
		return GLASS_ICON_HOME;
	case KWL_CONTROL_SEARCH:
		return GLASS_ICON_SEARCH;
	case KWL_CONTROL_VIEW_GRID:
		return GLASS_ICON_GRID;
	case KWL_CONTROL_VIEW_LIST:
		return GLASS_ICON_LIST;
	case KWL_CONTROL_VIEW_COLUMNS:
		return GLASS_ICON_COLUMNS;
	case KWL_CONTROL_SORT:
		return GLASS_ICON_SORT;
	case KWL_CONTROL_FILTER:
		return GLASS_ICON_FILTER;
	case KWL_CONTROL_SIDEBAR:
		return GLASS_ICON_SIDEBAR;
	case KWL_CONTROL_PREVIEW:
		return GLASS_ICON_PREVIEW;
	case KWL_CONTROL_PRIMARY_ACTION:
		return GLASS_ICON_PLUS;
	case KWL_CONTROL_RELOAD:
		return GLASS_ICON_RELOAD;
	case KWL_CONTROL_MENU:
		return GLASS_ICON_OVERFLOW;
	default:
		break;
	}

	/* Any other role. */
	return GLASS_ICON_OVERFLOW;
}

/* Tells whether the pointer is over a rectangle (and no menu is open). */
static int
shell_hovered(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	/* The drawing's answer depends on this rectangle (a hover probe, damage.c). */
	kwl_hover_probe(server, x, y, width, height);

	/* Outside it. */
	if (server->pointer_x < x || server->pointer_x >= x + width)
		return 0;
	if (server->pointer_y < y || server->pointer_y >= y + height)
		return 0;

	/* Inside. */
	return 1;
}

/*
 * Lights the part of a breadcrumb a drag and drop is over (data.c) as a
 * target: a pale blue face with a blue edge.  Other parts are left alone.
 */
static void
shell_draw_drop_part(
	struct kwl_server *server,
	struct kwl_list *command,
	struct kwl_object *surface,
	uint32_t id,
	uint32_t detail,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t size,
	float fade)
{
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	float colour[4];
	unsigned kept;

	/* Only the part the drag is over, of this window's titlebar. */
	if (!server->dnd_active || server->dnd_titlebar == NULL)
		return;
	if (server->dnd_part_id != id || server->dnd_part_detail != detail)
		return;
	(void)shell_mode(surface, &model, &titlebar);
	if (titlebar != server->dnd_titlebar)
		return;

	/* The edge in the accent the user chose, as it is. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.9f * fade, colour);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)x - 1.0f, (float)y + 1.0f, (float)width + 2.0f, (float)size - 2.0f, 9.0f, colour);
	kwl_accent_done(server, kept);

	/* The face within it: a control's ground, tinted with the accent. */
	shell_ground(server, 0.95f * fade, colour);
	glass_draw_solid(server, command, (float)x + 1.0f, (float)y + 3.0f, (float)width - 2.0f, (float)size - 6.0f, 7.0f, colour);
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.16f * fade, colour);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)x + 1.0f, (float)y + 3.0f, (float)width - 2.0f, (float)size - 6.0f, 7.0f, colour);
	kwl_accent_done(server, kept);
}

/* Records a region of the frame, when there is room. */
static void
shell_add_hit(
	struct kwl_object *surface,
	unsigned docked,
	unsigned kind,
	uint32_t id,
	uint32_t detail,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	struct shell_hit *hit;

	/* The table is full (it is not in practice). */
	if (shell_titlebar.hit_count == SHELL_HITS)
		return;

	/* The region. */
	hit = &shell_titlebar.hits[shell_titlebar.hit_count];
	hit->surface = surface;
	hit->docked = docked;
	hit->kind = kind;
	hit->id = id;
	hit->detail = detail;
	hit->x = x;
	hit->y = y;
	hit->width = width;
	hit->height = height;
	hit->text_x = x;
	shell_titlebar.hit_count++;
}

/* Records a text field's region, with where its text starts. */
static void
shell_add_field(
	struct kwl_object *surface,
	unsigned docked,
	uint32_t id,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height,
	int32_t text_x)
{
	unsigned count;

	/* The region, as any control's. */
	count = shell_titlebar.hit_count;
	shell_add_hit(surface, docked, KIND_FIELD, id, 0U, x, y, width, height);

	/* Where its text starts, when the table had room for it. */
	if (shell_titlebar.hit_count > count)
		shell_titlebar.hits[count].text_x = text_x;

	/* The field with the keyboard is where its suggestions drop down from. */
	if (shell_titlebar.field.surface == surface && shell_titlebar.field.id == id) {
		shell_titlebar.field.box_known = 1;
		shell_titlebar.field.box_x = x;
		shell_titlebar.field.box_y = y;
		shell_titlebar.field.box_width = width;
		shell_titlebar.field.box_height = height;
	}
}

/* Finds the region of the last frame under a point; the latest drawn wins. */
static const struct shell_hit *
shell_hit_at(
	int32_t x,
	int32_t y)
{
	const struct shell_hit *hit;
	unsigned index;

	/* From the last recorded. */
	for (index = shell_titlebar.hit_count; index > 0U; index--) {
		hit = &shell_titlebar.hits[index - 1U];
		if (x < hit->x || x >= hit->x + hit->width)
			continue;
		if (y < hit->y || y >= hit->y + hit->height)
			continue;
		return hit;
	}

	/* None. */
	return NULL;
}

/*
 * Ends a press on a control with its release: a selection ends; a press
 * that went far enough moved the window and is no click; a press on the
 * search field gives it the keyboard with the cursor where it was pressed;
 * any other control acts when the release is over it.
 */
static void
shell_release(
	struct kwl_server *server)
{
	const struct shell_hit *hit;
	struct shell_field *field;
	struct shell_hit pressed;
	unsigned waiting;
	unsigned boxed;
	int moved;
	int shown;

	/* The press ends. */
	pressed = shell_titlebar.pressed;
	waiting = shell_titlebar.waiting;
	shell_titlebar.pressing = 0;
	shell_titlebar.waiting = 0;
	server->dirty = 1;

	/* A selection ends where the pointer let go. */
	field = &shell_titlebar.field;
	if (shell_titlebar.selecting != 0U) {
		shell_titlebar.selecting = 0;
		if (field->surface != pressed.surface || field->id != pressed.id)
			return;

		/* The log line the tests read: the ends tell the length, so they are said only when the texts are asked for. */
		shown = typed_log_shown();
		if (shown)
			printf("KWL TITLEBAR select client=%llu surface=%u id=%u anchor=%zu cursor=%zu\n", (unsigned long long)pressed.surface->client->number, pressed.surface->id, pressed.id, field->anchor, field->cursor);
		else
			printf("KWL TITLEBAR select client=%llu surface=%u id=%u\n", (unsigned long long)pressed.surface->client->number, pressed.surface->id, pressed.id);
		return;
	}

	/* A waiting press released far from where it was pressed (a finger's quick stroke) is no click. */
	if (waiting != 0U) {
		moved = kwl_glass_press_moved(server, shell_titlebar.press_x, shell_titlebar.press_y, shell_titlebar.press_source);
		if (moved)
			return;
	}

	/* The region under the release must be the one pressed. */
	hit = shell_hit_at(server->pointer_x, server->pointer_y);
	if (hit == NULL)
		return;
	if (hit->surface != pressed.surface || hit->id != pressed.id || hit->kind != pressed.kind || hit->detail != pressed.detail)
		return;

	/* The control acts. */
	shell_act(server, hit);

	/* A field that did not take the keyboard is done. */
	if (waiting == 0U ||
	    pressed.kind != KIND_FIELD ||
	    field->surface != pressed.surface ||
	    field->id != pressed.id)
		return;

	/*
	 * A breadcrumb's box keeps its whole text selected, the cursor at its
	 * start, as a browser's address field does on its first press; a
	 * second press puts the cursor (kwl_titlebar_button).
	 */
	shell_titlebar.field_focus_ms = kwl_milliseconds();
	boxed = shell_crumb_boxed(pressed.surface, pressed.id);
	if (boxed != 0U) {
		field->anchor = field->length;
		field->cursor = 0;
		return;
	}

	/* Succeeded: a search field that took the keyboard has its cursor where it was pressed. */
	shell_titlebar.field_focus_ms = kwl_milliseconds();
	field->cursor = shell_field_at(server, pressed.text_x, shell_titlebar.press_x);
	field->anchor = field->cursor;
	printf("KWL TITLEBAR caret client=%llu surface=%u id=%u cursor=%zu\n", (unsigned long long)pressed.surface->client->number, pressed.surface->id, pressed.id, field->cursor);
}

/*
 * Finds the place in the field's text nearest to a point across it: the
 * character boundary whose text before it, from the first character shown
 * (shell_field_scroll), is as wide as the point is from where the text
 * starts; or, when the line shown has right-to-left text, the one whose caret
 * stands nearest to the point.
 */
static size_t
shell_field_at(
	struct kwl_server *server,
	int32_t text_x,
	int32_t x)
{
	struct shell_field *field;
	int32_t target;
	int32_t width;
	int32_t previous;
	int32_t character_width;
	int32_t place;
	int32_t distance;
	int32_t nearest;
	size_t at;
	size_t next;
	size_t first;
	size_t end;
	size_t found;

	/* The first character shown and where what is shown ends (the text's end when not drawn, or changed since). */
	field = &shell_titlebar.field;
	first = field->scroll;
	if (first > field->length)
		first = field->length;
	end = field->shown;
	if (end == 0U || end <= first || end > field->length)
		end = field->length;
	while (end > first && end < field->length && ((unsigned char)field->text[end] & 0xc0U) == 0x80U)
		end--;

	/* The line shown, and its first caret when it has right-to-left text. */
	target = x - text_x;
	memcpy(shell_field_line, field->text + first, end - first);
	shell_field_line[end - first] = '\0';
	place = glass_text_caret(server, SIZE_BAR, shell_field_line, 0U);

	/* Then its characters are not in the order written: the boundary whose caret is nearest, the first of equals. */
	if (place >= 0) {
		found = first;
		nearest = -1;
		at = first;
		for (;;) {
			place = glass_text_caret(server, SIZE_BAR, shell_field_line, at - first);
			distance = place - target;
			if (distance < 0)
				distance = -distance;

			/* Nearer than any before it. */
			if (nearest < 0 || distance < nearest) {
				nearest = distance;
				found = at;
			}

			/* The line's end is the last boundary. */
			if (at >= end)
				break;
			at = shell_field_step(at, 1);
		}
		shell_wipe(shell_field_line, end - first + 1U);
		return found;
	}

	/* The line held the text: it does not stay. */
	shell_wipe(shell_field_line, end - first + 1U);

	/* Left of the text shown is its first character shown. */
	at = first;
	if (target <= 0)
		return at;

	/* Each character in turn, until the text before the next boundary reaches the point. */
	previous = 0;
	while (at < field->length) {
		/* The width of the text up to the next boundary. */
		character_width = shell_field_char_width(server, at, &next);
		width = previous + character_width;

		/* The point is within this character: the nearer of its two ends. */
		if (width >= target) {
			if (target - previous <= width - target)
				return at;
			return next;
		}

		/* The next character. */
		at = next;
		previous = width;
	}

	/* Succeeded: past the text is its end. */
	return field->length;
}

/* Carries out a released control: a field takes the keyboard, any other enabled control sends its event. */
static void
shell_act(
	struct kwl_server *server,
	const struct shell_hit *hit)
{
	const struct kwl_titlebar_control *control;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	unsigned mode;

	/* The tabs have their own regions. */
	mode = shell_mode(hit->surface, &model, &titlebar);
	if (mode == KWL_TITLEBAR_TABS) {
		shell_act_tabs(server, hit, model, titlebar);
		return;
	}

	/* The control, as the window shows it now. */
	if (mode != KWL_TITLEBAR_CONTROLS)
		return;
	control = kwl_titlebar_control(&model->shown, hit->id);
	if (control == NULL || control->enabled == 0U)
		return;

	/* A field takes the keyboard (a search field shown as a button too). */
	if (control->role == KWL_CONTROL_SEARCH) {
		if (shell_titlebar.field.surface != hit->surface || shell_titlebar.field.id != hit->id)
			shell_focus(server, hit->surface, control, 0U, 1U);
		return;
	}

	/* A breadcrumb's box takes the keyboard as the field of its path (ws074-p229); the field being edited stays as it is. */
	if (hit->kind == KIND_FIELD) {
		if (control->role == KWL_CONTROL_BREADCRUMB &&
		    (shell_titlebar.field.surface != hit->surface || shell_titlebar.field.id != hit->id))
			shell_focus(server, hit->surface, control, 1U, 1U);
		return;
	}

	/* Any other control, or a breadcrumb's part, sends its event. */
	kwl_titlebar_send_activated(titlebar, hit->id, hit->detail, "pointer");
}

/*
 * Gives the keyboard to a text control of a window: the field starts with
 * the control's text, all of it selected.  The window is raised when the
 * user asked (raise), not for a client's request.
 */
static void
shell_focus(
	struct kwl_server *server,
	struct kwl_object *surface,
	const struct kwl_titlebar_control *control,
	unsigned edit,
	unsigned raise)
{
	struct shell_field *field;
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;

	/* No control or a disabled one, nothing to focus; another field's editing ends first. */
	if (control == NULL || control->enabled == 0U)
		return;
	if (shell_titlebar.field.surface != NULL)
		shell_field_done(server, KWL_TEXT_LEFT);

	/* The field, with the control's text. */
	field = &shell_titlebar.field;
	field->surface = surface;
	field->id = control->id;
	field->edit = edit;

	/* It holds as much as the window's client takes. */
	(void)shell_mode(surface, &model, &titlebar);
	field->most = kwl_titlebar_text_max(titlebar);
	shell_field_give(control->text);
	field->box_known = 0;

	/* A search given the keyboard to go on editing (KL_FOCUS_EDIT, ws177-p043) has nothing selected, the cursor at its end. */
	if (edit != 0U && control->role == KWL_CONTROL_SEARCH)
		field->anchor = field->length;
	field->preedit[0] = '\0';
	shell_suggest_clear(server);

	/* The window has the keyboard (a window that has it already is not brought to the front for a client's request); the log line the tests read. */
	if (raise != 0U)
		kwl_glass_raise(server, surface);
	server->dirty = 1;
	printf("KWL TITLEBAR focus client=%llu surface=%u id=%u edit=%u\n", (unsigned long long)surface->client->number, surface->id, control->id, edit);

	/* The input method serves the field (BUG-177). */
	kwl_ime_field_changed(server);
}

/*
 * Carries out a press for the field with the keyboard (a key held pressed
 * again too): edits it, moves in it or ends it.  Returns 1 when the key
 * was the field's, 0 when it goes on.
 */
static int
shell_field_press(
	struct kwl_server *server,
	uint32_t key)
{
	struct shell_field *field;
	uint32_t modifiers;
	uint32_t keysym;
	char character;
	unsigned operation;
	int known;

	/* Only a field with the keyboard takes keys; a window that lost the keyboard leaves its field. */
	field = &shell_titlebar.field;
	if (field->surface == NULL)
		return 0;
	if (server->focus != field->surface) {
		shell_field_done(server, KWL_TEXT_LEFT);
		return 0;
	}

	/* Alt and Super keys are not the field's. */
	modifiers = server->modifiers;
	if ((modifiers & (SEAT_ALT | SEAT_META)) != 0U)
		return 0;

	/* A copy, cut or paste key held is done once (a repeat of it, whatever the modifiers now are, does nothing). */
	if (key == shell_titlebar.clip_key) {
		shell_titlebar.eaten_key = key;
		return 1;
	}

	/* Select all, undo and the clipboard's keys. */
	operation = shell_field_operation(key, modifiers);
	if (operation != KWL_EDIT_ACTIONS) {
		/* The key and its release are the field's. */
		shell_titlebar.eaten_key = key;
		server->dirty = 1;
		shell_field_edit(server, operation);
		if (operation != KWL_EDIT_SELECT_ALL && operation != KWL_EDIT_UNDO)
			shell_titlebar.clip_key = key;
		return 1;
	}

	/* Other Ctrl keys go on. */
	if ((modifiers & SEAT_CTRL) != 0U)
		return 0;

	/*
	 * Without suggestions, Down ends the field as Tab does and goes on to
	 * the window, which moves into what the field found (Settings' search
	 * results, ws089-p012): the key and its release are the window's.
	 */
	if (key == FIELD_KEY_DOWN && shell_titlebar.suggestions.count == 0U) {
		shell_field_done(server, KWL_TEXT_LEFT);
		return 0;
	}

	/* The press and its release are the field's from here on. */
	shell_titlebar.eaten_key = key;
	server->dirty = 1;

	/* With suggestions shown: Up and Down light one, Enter takes the lit one, Esc takes the list away. */
	if (shell_titlebar.suggestions.count != 0U) {
		/* Down lights the next one. */
		if (key == FIELD_KEY_DOWN) {
			if (shell_titlebar.suggestions.lit + 1 < (int)shell_titlebar.suggestions.count)
				shell_titlebar.suggestions.lit++;
			return 1;
		}

		/* Up the one before (none above the first). */
		if (key == FIELD_KEY_UP) {
			if (shell_titlebar.suggestions.lit >= 0)
				shell_titlebar.suggestions.lit--;
			return 1;
		}

		/* Enter takes the lit one. */
		if ((key == FIELD_KEY_ENTER || key == FIELD_KEY_KPENTER) && shell_titlebar.suggestions.lit >= 0) {
			shell_suggest_apply(server, shell_titlebar.suggestions.lit);
			return 1;
		}

		/* Esc takes the list away. */
		if (key == FIELD_KEY_ESC) {
			shell_suggest_clear(server);
			return 1;
		}
	}

	/* Each key that edits, moves or ends. */
	switch (key) {
	case FIELD_KEY_ESC:
		shell_field_done(server, KWL_TEXT_CANCELLED);
		return 1;
	case FIELD_KEY_ENTER:
	case FIELD_KEY_KPENTER:
		/* Enter while a paste waits submits once the text is in. */
		if (shell_titlebar.paste.waiting != 0U) {
			shell_titlebar.paste.submit = 1U;
			return 1;
		}
		shell_field_done(server, KWL_TEXT_SUBMITTED);
		return 1;
	case FIELD_KEY_TAB:
		shell_field_done(server, KWL_TEXT_LEFT);
		return 1;
	case FIELD_KEY_BACKSPACE:
		shell_field_erase(0);
		shell_field_changed(server);
		return 1;
	case FIELD_KEY_DELETE:
		shell_field_erase(1);
		shell_field_changed(server);
		return 1;
	case FIELD_KEY_LEFT:
		field->cursor = shell_field_step(field->cursor, -1);
		break;
	case FIELD_KEY_RIGHT:
		field->cursor = shell_field_step(field->cursor, 1);
		break;
	case FIELD_KEY_HOME:
		field->cursor = 0;
		break;
	case FIELD_KEY_END:
		field->cursor = field->length;
		break;
	default:
		/* A character of the US layout is typed; any other key does nothing. */
		known = kwl_menu_keysym(key, modifiers, &keysym);
		if (known == 0 || keysym < 0x20U || keysym > 0x7eU)
			return 1;
		character = (char)keysym;
		shell_field_insert(&character, 1U);
		shell_field_changed(server);
		return 1;
	}

	/* A move without Shift leaves no selection. */
	if ((modifiers & SEAT_SHIFT) == 0U)
		field->anchor = field->cursor;

	/* The input method hears where the cursor is. */
	kwl_ime_field_changed(server);

	/* Succeeded: the key moved the cursor. */
	return 1;
}

/*
 * Gives the operation a key asks of the field (KWL_EDIT_*), or
 * KWL_EDIT_ACTIONS for none: with Ctrl, select all, copy, cut, paste and
 * undo; with Shift and without Ctrl, Insert to paste and Delete to cut.
 */
static unsigned
shell_field_operation(
	uint32_t key,
	uint32_t modifiers)
{
	/* The keys held with Ctrl. */
	if ((modifiers & SEAT_CTRL) != 0U) {
		switch (key) {
		case FIELD_KEY_A:
			return KWL_EDIT_SELECT_ALL;
		case FIELD_KEY_C:
		case FIELD_KEY_INSERT:
			return KWL_EDIT_COPY;
		case FIELD_KEY_X:
			return KWL_EDIT_CUT;
		case FIELD_KEY_V:
			return KWL_EDIT_PASTE;
		case FIELD_KEY_Z:
			return KWL_EDIT_UNDO;
		default:
			return KWL_EDIT_ACTIONS;
		}
	}

	/* The old keys of the clipboard, with Shift. */
	if ((modifiers & SEAT_SHIFT) != 0U) {
		if (key == FIELD_KEY_INSERT)
			return KWL_EDIT_PASTE;
		if (key == FIELD_KEY_DELETE)
			return KWL_EDIT_CUT;
	}

	/* Succeeded: none. */
	return KWL_EDIT_ACTIONS;
}

/*
 * Carries out an operation of the field with the keyboard.  Nothing is done
 * while the lock screen, the login screen or App Home takes the keys.  Undo
 * does nothing (and is kept from the window, whose page it would undo).
 */
static void
shell_field_edit(
	struct kwl_server *server,
	unsigned operation)
{
	struct shell_field *field;
	struct kwl_object *surface;
	size_t selected;
	int error;

	/* Only while the field has the keyboard. */
	field = &shell_titlebar.field;
	surface = kwl_titlebar_field_surface(server);
	if (surface != field->surface)
		return;

	/* The bytes selected, for the log. */
	if (field->cursor > field->anchor) {
		selected = field->cursor - field->anchor;
	} else {
		selected = field->anchor - field->cursor;
	}

	/* Each operation. */
	switch (operation) {
	case KWL_EDIT_SELECT_ALL:
		field->anchor = 0;
		field->cursor = field->length;
		break;
	case KWL_EDIT_COPY:
		error = shell_field_copy(server);
		if (error == 0)
			shell_field_log("copy", selected);
		break;
	case KWL_EDIT_CUT:
		/* The text goes only once it is on the clipboard. */
		error = shell_field_copy(server);
		if (error != 0)
			break;
		shell_field_log("cut", selected);
		shell_field_insert("", 0U);
		shell_field_changed(server);
		break;
	case KWL_EDIT_PASTE:
		shell_field_paste(server);
		break;
	default:
		break;
	}
}

/* Makes the field's selection the clipboard's selection; 0, ENOENT without a selection, or the clipboard's error. */
static int
shell_field_copy(
	struct kwl_server *server)
{
	struct shell_field *field;
	size_t start;
	size_t end;
	int error;

	/* The selection's range. */
	field = &shell_titlebar.field;
	start = field->anchor;
	end = field->cursor;
	if (start > end) {
		start = field->cursor;
		end = field->anchor;
	}

	/* Nothing selected copies nothing. */
	if (start == end)
		return ENOENT;

	/* The compositor keeps the text itself. */
	error = kwl_clipboard_offer_text(server, field->text + start, end - start);
	if (error != 0)
		return error;

	/* Succeeded: it is on the clipboard. */
	return 0;
}

/*
 * Pastes the clipboard's text over the selection: at once when it is at
 * hand, else once the source has written it (kwl_titlebar_field_pasted).
 * One paste at a time.
 */
static void
shell_field_paste(
	struct kwl_server *server)
{
	struct shell_field *field;
	const char *text;
	size_t length;
	size_t start;
	size_t end;
	int error;

	/* A paste that still waits is the only one. */
	if (shell_titlebar.paste.waiting != 0U)
		return;

	/* The range the text replaces is the selection now. */
	field = &shell_titlebar.field;
	start = field->anchor;
	end = field->cursor;
	if (start > end) {
		start = field->cursor;
		end = field->anchor;
	}
	shell_titlebar.paste.start = start;
	shell_titlebar.paste.end = end;

	/* The text at hand goes in now. */
	error = kwl_clipboard_field_start(server, &text, &length);
	if (error == 0) {
		(void)shell_paste_put(server, text, length);
		return;
	}

	/* The text is being read: the paste waits. */
	if (error == EINPROGRESS) {
		shell_titlebar.paste.waiting = 1U;
		shell_titlebar.paste.submit = 0U;
		printf("KWL TITLEBAR paste wait\n");
		return;
	}

	/* Nothing to paste, or the read did not start. */
	printf("KWL TITLEBAR paste error=%d\n", error);
}

/*
 * Puts a pasted text, made one line, over the paste's range.  Returns the
 * bytes put in: 0 when there is nothing to put (the selection stays) or the
 * field would be longer than it holds (nothing changes).
 */
static size_t
shell_paste_put(
	struct kwl_server *server,
	const char *text,
	size_t length)
{
	struct shell_field *field;
	size_t start;
	size_t end;
	size_t kept;
	size_t made;
	size_t cursor;
	int error;

	/* The room is what the field holds beside the text the paste keeps. */
	field = &shell_titlebar.field;
	start = shell_titlebar.paste.start;
	end = shell_titlebar.paste.end;
	kept = field->length - (end - start);
	error = kwl_field_text_line(shell_field_line, field->most - kept, text, length, &made);
	if (error != 0) {
		shell_wipe(shell_field_line, KWL_TITLEBAR_TEXT_MAX);
		printf("KWL TITLEBAR paste over limit\n");
		return 0U;
	}

	/* A text of nothing but white and controls changes nothing. */
	if (made == 0U) {
		shell_wipe(shell_field_line, KWL_TITLEBAR_TEXT_MAX);
		shell_field_log("paste", 0U);
		return 0U;
	}

	/* Where the cursor goes: after the pasted text when it was in the range, else with the text around it. */
	cursor = field->cursor;
	if (cursor >= start && cursor <= end) {
		cursor = start + made;
	} else if (cursor > end) {
		cursor = cursor - (end - start) + made;
	}

	/* The range is replaced. */
	field->anchor = start;
	field->cursor = end;
	shell_field_insert(shell_field_line, made);
	field->cursor = cursor;
	field->anchor = cursor;

	/* The text may be secret: it does not stay in the line. */
	shell_wipe(shell_field_line, KWL_TITLEBAR_TEXT_MAX);

	/* The client and the input method hear the new text. */
	shell_field_log("paste", made);
	shell_field_changed(server);
	server->dirty = 1;

	/* Succeeded: the bytes put in. */
	return made;
}

/* Gives up a paste that waits: its read is closed, and nothing comes of it. */
static void
shell_paste_drop(
	struct kwl_server *server)
{
	/* Only a paste that waits. */
	if (shell_titlebar.paste.waiting == 0U)
		return;

	/* It and its read go. */
	shell_titlebar.paste.waiting = 0U;
	shell_titlebar.paste.submit = 0U;
	kwl_clipboard_field_cancel(server);
}

/*
 * Moves the range a waiting paste replaces through an edit that replaced
 * [start, end) with length bytes.  The range shrinks to one point: the text
 * typed meanwhile, or left, is not pasted over.
 */
static void
shell_paste_follow(
	size_t start,
	size_t end,
	size_t length)
{
	size_t point;

	/* Only while a paste waits. */
	if (shell_titlebar.paste.waiting == 0U)
		return;

	/* A point before the edit stays; one after it moves with the text; one inside goes to its start. */
	point = shell_titlebar.paste.start;
	if (point > start) {
		if (point >= end) {
			point = point - (end - start) + length;
		} else {
			point = start;
		}
	}

	/* The range is that point. */
	shell_titlebar.paste.start = point;
	shell_titlebar.paste.end = point;
}

/* Logs a clipboard operation of the field, its bytes only when the texts are asked for. */
static void
shell_field_log(
	const char *what,
	size_t bytes)
{
	int shown;

	/* The length tells something of the text. */
	shown = typed_log_shown();
	if (shown) {
		printf("KWL TITLEBAR %s bytes=%zu\n", what, bytes);
	} else {
		printf("KWL TITLEBAR %s\n", what);
	}
}

/* Zeroes bytes that held a text. */
static void
shell_wipe(
	char *bytes,
	size_t length)
{
	volatile char *byte;
	size_t index;

	/* Each byte, through a volatile pointer (not optimized away). */
	byte = bytes;
	for (index = 0; index < length; index++)
		byte[index] = 0;
}

/*
 * Starts the repeat of a key the field took while it is held: its first
 * press again comes after the keyboards' delay (shell_repeat_fired).
 */
static void
shell_repeat_start(
	struct kwl_server *server,
	uint32_t key)
{
	uint64_t now;
	unsigned repeats;

	/* A key that ended the field (Enter, Esc, Tab), one that must not be done again, or no repeat at all (rate 0) repeats nothing. */
	repeats = shell_key_repeats(key);
	if (shell_titlebar.field.surface == NULL ||
	    repeats == 0U ||
	    server->repeat_rate <= 0)
		return;

	/* The clock the loop's ticks are on; without it nothing repeats. */
	now = kwl_milliseconds();
	if (now == UINT64_MAX)
		return;

	/* The key repeats from the delay on (a negative delay is none). */
	shell_titlebar.repeat_key = key;
	shell_titlebar.repeat_next = now;
	if (server->repeat_delay_ms > 0)
		shell_titlebar.repeat_next += (uint64_t)server->repeat_delay_ms;
	shell_titlebar.repeat_count = 0;

	/* The first press again comes on its timer. */
	if (shell_repeat_timer.fire == NULL)
		kwl_timer_init(&shell_repeat_timer, "titlebar-repeat", shell_repeat_fired);
	kwl_timer_set(server, &shell_repeat_timer, shell_titlebar.repeat_next);
}

/*
 * Presses the key held in the field with the keyboard again when its next
 * press is due: after the keyboards' delay, then at their
 * rate, as wl_keyboard.repeat_info tells the applications to repeat.  Each
 * press arms the timer for the next one.
 */
static void
shell_repeat_fired(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;
	struct kwl_object *surface;
	uint64_t interval;
	uint64_t now;
	int taken;

	/* Only this part's own timer comes here. */
	(void)timer;

	/* Nothing is held (the hold ended after the timer was armed). */
	server = context;
	if (shell_titlebar.repeat_key == 0U)
		return;

	/*
	 * A field that lost the keyboard (or the lock screen, the login screen
	 * or App Home took the keys), or a repeat the settings turned off,
	 * ends the repeat.
	 */
	surface = kwl_titlebar_field_surface(server);
	if (surface == NULL || server->repeat_rate <= 0) {
		shell_repeat_stop();
		return;
	}

	/* Not due yet (a hold started again after the timer was armed): the timer comes back then. */
	now = kwl_milliseconds();
	if (now < shell_titlebar.repeat_next) {
		kwl_timer_set(server, &shell_repeat_timer, shell_titlebar.repeat_next);
		return;
	}

	/*
	 * The next press an interval after this one was due, from now when the
	 * loop fell a whole interval behind (as the input method repeats),
	 * so that a late pass does not type a burst.
	 */
	interval = 1000U / (uint64_t)server->repeat_rate;
	if (interval == 0U)
		interval = 1U;
	shell_titlebar.repeat_next += interval;
	if (shell_titlebar.repeat_next <= now)
		shell_titlebar.repeat_next = now + interval;

	/* The press again; a key the field no longer takes (with Alt held now) ends the repeat. */
	shell_titlebar.repeat_count++;
	taken = shell_field_press(server, shell_titlebar.repeat_key);
	if (taken == 0) {
		shell_repeat_stop();
		return;
	}

	/* The next press. */
	kwl_timer_set(server, &shell_repeat_timer, shell_titlebar.repeat_next);
}

/* Ends the repeat of a held key; a hold that repeated is logged (the tests read how often). */
static void
shell_repeat_stop(void)
{
	int shown;

	/* Nothing repeats. */
	if (shell_titlebar.repeat_key == 0U)
		return;

	/* The log line of a hold that was pressed again; the key, which tells what was typed, only when asked for. */
	if (shell_titlebar.repeat_count != 0U) {
		shown = typed_log_shown();
		if (shown)
			printf("KWL TITLEBAR repeat key=%u count=%u\n", shell_titlebar.repeat_key, shell_titlebar.repeat_count);
		else
			printf("KWL TITLEBAR repeat count=%u\n", shell_titlebar.repeat_count);
	}

	/* No key repeats any more. */
	shell_titlebar.repeat_key = 0;
	shell_titlebar.repeat_count = 0;
}

/* Tells whether a key is a modifier (or Caps Lock), whose press leaves a held key repeating. */
static unsigned
shell_key_modifier(
	uint32_t key)
{
	/* The modifiers. */
	switch (key) {
	case FIELD_KEY_LEFTCTRL:
	case FIELD_KEY_LEFTSHIFT:
	case FIELD_KEY_RIGHTSHIFT:
	case FIELD_KEY_LEFTALT:
	case FIELD_KEY_CAPSLOCK:
	case FIELD_KEY_RIGHTCTRL:
	case FIELD_KEY_RIGHTALT:
	case FIELD_KEY_LEFTMETA:
	case FIELD_KEY_RIGHTMETA:
		return 1;
	default:
		break;
	}

	/* Any other key. */
	return 0;
}

/* Tells whether a key the field took repeats while it is held: not the keys that end the field. */
static unsigned
shell_key_repeats(
	uint32_t key)
{
	/* Enter, Esc and Tab are done once (as the input method never repeats Enter and Esc). */
	switch (key) {
	case FIELD_KEY_ESC:
	case FIELD_KEY_ENTER:
	case FIELD_KEY_KPENTER:
	case FIELD_KEY_TAB:
		return 0;
	default:
		break;
	}

	/* The keys that edit or move, and the characters. */
	return 1;
}

/* Ends the field's editing and tells the client how; unless cancelled, what the input method composes in it is put into the text first. */
static void
shell_field_done(
	struct kwl_server *server,
	uint32_t how)
{
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;
	struct kwl_object *surface;

	/* A paste that waits, the field, its suggestions and a key it repeats go first (the event may make the client change its controls); the input method stops serving it. */
	shell_paste_drop(server);
	shell_repeat_stop();
	surface = shell_titlebar.field.surface;

	/* What is being composed is kept, as a commit would keep it (all of it or none of it goes in). */
	if (how != KWL_TEXT_CANCELLED && surface != NULL && shell_titlebar.field.preedit[0] != '\0')
		shell_field_insert(shell_titlebar.field.preedit, strlen(shell_titlebar.field.preedit));
	shell_titlebar.field.surface = NULL;
	shell_titlebar.field.preedit[0] = '\0';
	shell_suggest_clear(server);
	server->dirty = 1;
	if (surface == NULL)
		return;
	kwl_ime_field_changed(server);

	/* The client hears how it ended, with the text. */
	(void)shell_mode(surface, &model, &titlebar);
	if (titlebar != NULL)
		kwl_titlebar_send_text(titlebar, shell_titlebar.field.id, shell_titlebar.field.text, 1, how);

	/* The client has the text now; it may be secret (a paste), so it does not stay here. */
	memset(shell_titlebar.field.text, 0, sizeof(shell_titlebar.field.text));
	shell_titlebar.field.length = 0;
	shell_titlebar.field.anchor = 0;
	shell_titlebar.field.cursor = 0;
}

/*
 * Ends the field's editing without telling the client, its text thrown
 * away: what was typed into a field that no longer takes it goes nowhere.
 * The keys go to the window again, the input method stops serving the
 * field (dropping what it composes) and a key the field took keeps its
 * release.  why ("disabled" or "removed") goes into the log line.
 */
static void
shell_field_drop(
	struct kwl_server *server,
	const char *why)
{
	struct shell_field *field;
	struct kwl_object *surface;
	uint32_t id;

	/* A paste that waits, the field, its suggestions and a key it repeats go. */
	field = &shell_titlebar.field;
	shell_paste_drop(server);
	shell_repeat_stop();
	surface = field->surface;
	id = field->id;
	field->surface = NULL;
	memset(field->text, 0, sizeof(field->text));
	field->length = 0;
	field->anchor = 0;
	field->cursor = 0;
	field->preedit[0] = '\0';
	shell_titlebar.selecting = 0;
	shell_suggest_clear(server);
	server->dirty = 1;
	kwl_ime_field_changed(server);

	/* The log line the tests read. */
	printf("KWL TITLEBAR field %s client=%llu surface=%u id=%u\n", why, (unsigned long long)surface->client->number, surface->id, id);
}

/* Tells the client the field's text changed. */
static void
shell_field_changed(
	struct kwl_server *server)
{
	struct kwl_titlebar_model *model;
	struct kwl_object *titlebar;

	/* The suggestions were for the text before; the window's titlebar hears the new one. */
	shell_suggest_clear(server);
	(void)shell_mode(shell_titlebar.field.surface, &model, &titlebar);
	if (titlebar != NULL)
		kwl_titlebar_send_text(titlebar, shell_titlebar.field.id, shell_titlebar.field.text, 0, 0U);

	/* The input method hears the new text (BUG-177). */
	kwl_ime_field_changed(server);
}

/* Puts the client's text (NULL for none) in the field, the whole of it selected with the cursor at its end. */
static void
shell_field_give(
	const char *text)
{
	struct shell_field *field;
	size_t length;

	/* As much as the field holds. */
	field = &shell_titlebar.field;
	length = 0;
	if (text != NULL)
		length = strlen(text);
	if (length > field->most)
		length = field->most;

	/* The text, and what the field was given. */
	if (length != 0U)
		memcpy(field->text, text, length);
	field->text[length] = '\0';
	memcpy(field->given, field->text, length + 1U);

	/* Succeeded: all of it is selected, from its start. */
	field->length = length;
	field->anchor = 0;
	field->cursor = length;
	field->scroll = 0;
	field->shown = 0;
}

/*
 * Puts a breadcrumb's new text in the field that edits its path, when the
 * user has changed nothing in it: what was typed or is being composed, a
 * selection being dragged and a paste that waits stay as they are.
 */
static void
shell_field_follow(
	struct kwl_server *server,
	const struct kwl_titlebar_control *control)
{
	struct shell_field *field;
	const char *text;
	size_t anchor;
	size_t cursor;
	size_t length;

	/* Only a breadcrumb's path, not edited yet. */
	field = &shell_titlebar.field;
	if (control->role != KWL_CONTROL_BREADCRUMB ||
	    shell_titlebar.selecting != 0U ||
	    shell_titlebar.paste.waiting != 0U ||
	    field->preedit[0] != '\0')
		return;
	if (strcmp(field->text, field->given) != 0)
		return;

	/* The same text (a load's progress is a change too) leaves the field alone. */
	text = control->text;
	if (text == NULL)
		text = "";
	if (strcmp(text, field->given) == 0)
		return;

	/* The new text: a field whose text was not all selected has its cursor at the end, with nothing selected. */
	anchor = field->anchor;
	cursor = field->cursor;
	length = field->length;
	shell_field_give(text);
	if ((anchor != 0U || cursor != length) && (cursor != 0U || anchor != length))
		field->anchor = field->length;

	/* The suggestions were for the text before; the input method hears the new one. */
	shell_suggest_clear(server);
	kwl_ime_field_changed(server);
	server->dirty = 1;
}

/*
 * Replaces the field's selection with some bytes, when there is room; bytes
 * that would make the text longer than the field holds change nothing (the
 * selection stays).
 */
static void
shell_field_insert(
	const char *text,
	size_t length)
{
	struct shell_field *field;
	size_t start;
	size_t end;
	size_t at;

	/* The selection's ends in order. */
	field = &shell_titlebar.field;
	start = field->anchor;
	end = field->cursor;
	if (start > end) {
		start = field->cursor;
		end = field->anchor;
	}

	/* Bytes too long for the field go nowhere, and nothing moves (deleting alone always fits). */
	if (length != 0U && field->length - (end - start) + length > field->most)
		return;

	/* The bytes after the selection close up over it. */
	at = start;
	memmove(field->text + start, field->text + end, field->length - end + 1U);
	field->length -= end - start;

	/* The bytes in its place. */
	memmove(field->text + start + length, field->text + start, field->length - start + 1U);
	memcpy(field->text + start, text, length);
	field->length += length;
	start += length;

	/* The cursor after them. */
	field->cursor = start;
	field->anchor = start;

	/* A paste that waits keeps its place in the edited text. */
	shell_paste_follow(at, end, length);
}

/* Erases the selection, or the character before (forward zero) or after the cursor. */
static void
shell_field_erase(
	int forward)
{
	struct shell_field *field;

	/* Without a selection, the character next to the cursor is selected. */
	field = &shell_titlebar.field;
	if (field->anchor == field->cursor) {
		if (forward != 0)
			field->anchor = shell_field_step(field->cursor, 1);
		else
			field->anchor = shell_field_step(field->cursor, -1);
	}

	/* The selection goes. */
	shell_field_insert("", 0U);
}

/* Moves a byte offset of the field one character forward or back (over UTF-8's continuation bytes). */
static size_t
shell_field_step(
	size_t at,
	int step)
{
	struct shell_field *field;

	/* Back: to the start of the character before. */
	field = &shell_titlebar.field;
	if (step < 0) {
		if (at == 0U)
			return 0;
		at--;
		while (at > 0U && ((unsigned char)field->text[at] & 0xc0U) == 0x80U)
			at--;
		return at;
	}

	/* Forward: past the character's continuation bytes. */
	if (at >= field->length)
		return field->length;
	at++;
	while (at < field->length && ((unsigned char)field->text[at] & 0xc0U) == 0x80U)
		at++;

	/* Reports the new offset. */
	return at;
}

/* Logs a window's control layout when it changed: each control's place (or that it is hidden). */
static void
shell_log_layout(
	struct kwl_object *surface,
	unsigned docked,
	const struct shell_item *items,
	unsigned count,
	int32_t y,
	int32_t size,
	int32_t overflow_x,
	uint32_t checksum)
{
	static const char *const where[] = { "floating", "docked" };
	struct shell_logged *logged;
	unsigned index;
	unsigned slot;
	unsigned free_slot;

	/* The window's entry, or a free one. */
	logged = NULL;
	free_slot = SHELL_LOGGED;
	for (slot = 0; slot < SHELL_LOGGED; slot++) {
		if (shell_titlebar.logged[slot].surface == surface && shell_titlebar.logged[slot].docked == docked) {
			logged = &shell_titlebar.logged[slot];
			break;
		}

		/* The first free entry, for a window logged for the first time. */
		if (shell_titlebar.logged[slot].surface == NULL && free_slot == SHELL_LOGGED)
			free_slot = slot;
	}

	/* A window new to the table takes the free entry. */
	if (logged == NULL && free_slot != SHELL_LOGGED) {
		logged = &shell_titlebar.logged[free_slot];
		logged->surface = surface;
		logged->docked = docked;
		logged->checksum = 0;
	}

	/* The same layout is not logged again. */
	if (logged == NULL || logged->checksum == checksum)
		return;
	logged->checksum = checksum;

	/* Each control. */
	for (index = 0; index < count; index++) {
		printf("KWL TITLEBAR control client=%llu surface=%u where=%s id=%u x=%d y=%d width=%d height=%d shown=%u\n",
		       (unsigned long long)surface->client->number, surface->id, where[docked], items[index].control->id,
		       items[index].x, y, items[index].width, size, items[index].shown);
	}

	/* "..." as the control 0, when there is one. */
	if (overflow_x >= 0) {
		printf("KWL TITLEBAR control client=%llu surface=%u where=%s id=0 x=%d y=%d width=%d height=%d shown=1\n",
		       (unsigned long long)surface->client->number, surface->id, where[docked], overflow_x, y, size, size);
	}
}

/* Logs a window's tab strip when it changed: each tab's place (or that it is hidden) and the strip's buttons. */
static void
shell_log_strip(
	struct kwl_object *surface,
	unsigned docked,
	const struct shell_tab *tabs,
	unsigned count,
	const int32_t *closes,
	int32_t y,
	int32_t size,
	const int32_t *buttons,
	uint32_t checksum)
{
	static const char *const where[] = { "floating", "docked" };
	static const char *const names[] = { "left", "right", "new", "overflow" };
	struct shell_logged *logged;
	unsigned index;
	unsigned slot;
	unsigned free_slot;

	/* The window's entry, or a free one (shared with the controls' layouts). */
	logged = NULL;
	free_slot = SHELL_LOGGED;
	for (slot = 0; slot < SHELL_LOGGED; slot++) {
		if (shell_titlebar.logged[slot].surface == surface && shell_titlebar.logged[slot].docked == docked) {
			logged = &shell_titlebar.logged[slot];
			break;
		}

		/* The first free entry, for a window logged for the first time. */
		if (shell_titlebar.logged[slot].surface == NULL && free_slot == SHELL_LOGGED)
			free_slot = slot;
	}

	/* A window new to the table takes the free entry. */
	if (logged == NULL && free_slot != SHELL_LOGGED) {
		logged = &shell_titlebar.logged[free_slot];
		logged->surface = surface;
		logged->docked = docked;
		logged->checksum = 0;
	}

	/* The same layout is not logged again. */
	if (logged == NULL || logged->checksum == checksum)
		return;
	logged->checksum = checksum;

	/* Each tab. */
	for (index = 0; index < count; index++) {
		printf("KWL TITLEBAR strip client=%llu surface=%u where=%s id=%u x=%d y=%d width=%d height=%d shown=%u flags=%u close=%d\n",
		       (unsigned long long)surface->client->number, surface->id, where[docked], tabs[index].tab->id,
		       tabs[index].x, y, tabs[index].width, size, tabs[index].shown, tabs[index].tab->flags, closes[index]);
	}

	/* The arrows, "+" and "...", when they are there. */
	for (index = 0; index < 4U; index++) {
		if (buttons[index] < 0)
			continue;
		printf("KWL TITLEBAR strip client=%llu surface=%u where=%s button=%s x=%d y=%d width=%d height=%d\n",
		       (unsigned long long)surface->client->number, surface->id, where[docked], names[index], buttons[index], y, size, size);
	}
}

/* Mixes a value into a layout's checksum (FNV-1a over the value's bytes). */
static uint32_t
shell_mix(
	uint32_t checksum,
	uint32_t value)
{
	unsigned index;

	/* Each byte of the value. */
	for (index = 0; index < 4U; index++) {
		checksum ^= (value >> (index * 8U)) & 0xffU;
		checksum *= 16777619U;
	}

	/* Reports the checksum. */
	return checksum;
}

/* Makes a colour: an ink faded by an amount; with no ink, nothing (a group's pill uses its own). */
static void
shell_colour(
	float *colour,
	const float *ink,
	float alpha)
{
	/* No ink, nothing to make. */
	if (colour == NULL || ink == NULL)
		return;

	/* The ink with its opacity faded. */
	colour[0] = ink[0];
	colour[1] = ink[1];
	colour[2] = ink[2];
	colour[3] = ink[3] * alpha;
}

/*
 * Makes the colour of a control's ground at an opacity: white in the light
 * appearance; in the dark one the system bar's black once it is drawn, a
 * window docked in the bar included (titlebar-policy.h).
 */
static void
shell_ground(
	const struct kwl_server *server,
	float alpha,
	float *ground)
{
	kwl_titlebar_ground(server->dark, server->keep_colours, alpha, ground);
}

/*
 * Makes the colour of the ground of a control that is lit under the pointer,
 * deeper while it is pressed: a control's ground, or the bars' lit colour
 * where the title bar is solid white itself and white would not show.
 */
static void
shell_lit_ground(
	struct kwl_server *server,
	unsigned pressed,
	float fade,
	float *ground)
{
	struct glass_bar_colours colours;

	/* On the solid title bar of the light appearance: the bars' lit colour, or their line's while pressed. */
	if (server->dark == 0 && server->panels_opaque != 0U && server->keep_colours == 0U) {
		kwl_glass_bar_colours(server, &colours);
		memcpy(ground, colours.lit, sizeof(colours.lit));
		if (pressed != 0U)
			memcpy(ground, colours.line, sizeof(colours.line));
		ground[3] *= fade;
		return;
	}

	/* Anywhere else: a control's ground. */
	shell_ground(server, 0.62f * fade, ground);
	if (pressed != 0U)
		ground[3] = 0.9f * fade;
}

/* Takes the field's suggestions away. */
static void
shell_suggest_clear(
	struct kwl_server *server)
{
	/* A list shown needs a frame without it. */
	if (shell_titlebar.suggestions.count != 0U)
		server->dirty = 1;
	shell_titlebar.suggestions.count = 0;
	shell_titlebar.suggestions.lit = -1;
	shell_titlebar.suggestions.drawn = 0;
}

/* Finds the suggestion under a point of the list last drawn: its index, or -1. */
static int
shell_suggest_at(
	int32_t x,
	int32_t y)
{
	const struct shell_suggestions *suggestions;
	int32_t row;

	/* Only a list that is drawn. */
	suggestions = &shell_titlebar.suggestions;
	if (suggestions->count == 0U || suggestions->drawn == 0U)
		return -1;

	/* Outside its rows. */
	if (x < suggestions->x || x >= suggestions->x + suggestions->width)
		return -1;
	if (y < suggestions->y + SUGGEST_PADDING)
		return -1;
	row = (y - suggestions->y - SUGGEST_PADDING) / SUGGEST_ROW;
	if (row >= (int32_t)suggestions->count)
		return -1;

	/* Succeeded: the row under the point. */
	return (int)row;
}

/* Puts a suggestion's text in the field, the cursor at its end; the client hears the text changed. */
static void
shell_suggest_apply(
	struct kwl_server *server,
	int index)
{
	struct shell_field *field;
	size_t length;
	char room[TYPED_LOG_ROOM];
	const char *said;

	/* A paste that waits would go into the text chosen: it is given up. */
	shell_paste_drop(server);

	/* The text, as much as the field holds. */
	field = &shell_titlebar.field;
	length = strlen(shell_titlebar.suggestions.texts[index]);
	if (length > field->most)
		length = field->most;
	memcpy(field->text, shell_titlebar.suggestions.texts[index], length);
	field->text[length] = '\0';
	field->length = length;
	field->cursor = length;
	field->anchor = length;

	/* Logged for the tests: the text only when asked for. */
	said = typed_log_text(room, field->text);
	printf("KWL TITLEBAR suggestion chosen index=%d text=%s\n", index, said);

	/* The client hears it as typing (and the list goes with the old text). */
	shell_field_changed(server);
	server->dirty = 1;
}
