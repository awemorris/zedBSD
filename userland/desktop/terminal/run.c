/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The run of terminal, whichever program it is: a window whose tabs each
 * show the other end of a connection (connection.h), drawn by the display
 * the program was linked with (display.h).  It shows what the other end
 * writes and sends it the keys typed.  The window follows the size the
 * window system gives it, and each connection is told the grid's new
 * size.  The run ends when the last tab's connection ends or the window is
 * closed.
 *
 * Each tab of the window (tabs.c: the titlebar's tabs) is a
 * connection of its own with its own grid; the keys go to the active
 * tab's, and every connection is read so none of them waits.  A tab whose
 * connection ends closes; the last one ends the run.
 *
 * Its menus (menu.c) are drawn by the window system; what they choose is
 * carried out here: a new window (the program's), closing, the selection
 * and the clipboard (the window system's, shared with other clients,
 * clipboard.c), the font's size, fullscreen, keys for the other end,
 * clearing and resetting the screen, and a line about the terminal.
 *
 * The settings (settings-page.c) are a tab of their own, opened by Shell >
 * Settings (F12) or by a connection the user asked for them: a tab without
 * a connection (run_page_connection answers nothing) whose page of
 * widgets the drawing shows in the grid's place while it is active.
 *
 * A connection may also open tabs of pictures (connection.h: a remote
 * program's window): the run takes each new one's connection from the
 * connection that has it, shows what it draws in the grid's place while
 * its tab is active, gives it the window's keys, text and pointer as they
 * are, and tells it its size in pixels.
 *
 * Every outcome is one line on standard output (ZTERM ...), which the
 * tests read; the program says how the run ended before it is torn down.
 */

#include "run.h"
#include "connection.h"
#include "display.h"
#include "settings-page.h"

#include "userland/desktop/typed-log.h"
#include "../artwork/compose.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many redraws in a row may find the drawing out of date before the terminal gives up. */
#define RUN_STALE_LIMIT	8U

/* How often the program of the question before closing is looked at again (ms). */
#define RUN_CLOSE_CHECK_MS	500

/* The most text the clipboard holds: every cell as four UTF-8 bytes, and a line break per row. */
#define RUN_CLIPBOARD_MAX	(TERMINAL_MAX_COLUMNS * TERMINAL_MAX_ROWS * 4U + TERMINAL_MAX_ROWS)

/* What a bracketed paste is sent between (CSI ? 2004 h). */
#define RUN_PASTE_START		"\033[200~"
#define RUN_PASTE_END		"\033[201~"

/* The most bytes a paste sends: the clipboard's text and the brackets around it. */
#define RUN_PASTE_MAX		(RUN_CLIPBOARD_MAX + 16U)

/*
 * What the window's text input was last told (run_text_apply): not known
 * (the settings' page asks for it itself, and a tab change or the end of the
 * target display leaves it to be told again), off, or on for ordinary text
 * or for a secret.
 */
enum run_text_state {
	RUN_TEXT_UNKNOWN,
	RUN_TEXT_OFF,
	RUN_TEXT_NORMAL,
	RUN_TEXT_SECRET
};

/*
 * How the run is going: the active tab's connection, and what the error
 * line names when something fails.
 */
struct run_state {
	/* The active tab's connection (NULL when none runs). */
	struct terminal_connection *connection;

	/*
	 * The grid's size, as last told to the connections, the font's size in
	 * pixels at 96 dots an inch (the size the menus show and the settings
	 * keep) and the screen's scale in 96ths (the font is drawn at pixels
	 * times scale over 96).
	 */
	unsigned columns;
	unsigned rows;
	unsigned pixels;
	unsigned scale;

	/*
	 * Whether Ambiguous-width characters are wide (View > Treat
	 * Ambiguous-Width Characters as Wide): every tab's grid
	 * follows it, and the settings file keeps it for the next run.
	 */
	int ambiguous_wide;

	/*
	 * The font's size the settings file keeps (0: none yet; View > Zoom and
	 * Text Size keep theirs) and the colour theme (View > Theme).
	 */
	unsigned kept_pixels;
	unsigned theme;

	/* The size the display draws at, in pixels. */
	uint32_t width;
	uint32_t height;

	/* Nonzero while the last frame could not be shown because every window buffer was busy. */
	int present_busy;

	/* Whether the last round showed the question before closing, and when its program is looked at again (ms). */
	int close_shown;
	uint64_t close_check;

	/* What failed last, the display's result of it, and why the run ended normally. */
	const char *operation;
	int result;
	const char *reason;
};

/*
 * The terminal's parts, for the whole run.  They are file-scope because the
 * grid alone is too large for the stack.  The display is made with the
 * window and released at the run's end (NULL until it is made).
 */
static struct terminal_font run_font;
static struct terminal_window run_window;
static struct terminal_display *run_display;

/*
 * The touch screen (touch.c): the fingers' gestures and
 * scroller, made with the window (without them fingers do nothing).
 */
static struct terminal_touch run_touch;

/* A long press's finger is still where it held, and the place and cell it held. */
static int run_hold_still;
static int32_t run_hold_x;
static int32_t run_hold_y;
static unsigned run_hold_column;
static unsigned long run_hold_line;

/* In how many milliseconds the fingers want the next round (-1: none). */
static int run_touch_due = -1;

/*
 * One tab: its grid (allocated, too large for the stack), its connection
 * (the other end: a shell on a terminal of its own, or a remote one), its
 * ID in the titlebar and its title, whether it is the settings', and what
 * its connection draws when it is a picture's (NULL for a grid's; the
 * grid is then never shown, and its title is the picture's).
 */
struct run_tab {
	struct terminal_screen *screen;
	struct terminal_connection *connection;
	uint32_t id;
	char title[TERMINAL_TAB_TITLE];
	int settings;
	const struct terminal_picture_ops *picture;
	const struct terminal_view_ops *view;
};

/* The settings tab's title. */
#define RUN_SETTINGS_TITLE	"Settings"

/*
 * The tabs, in their order, how many there are, the active one (whose grid
 * is drawn and whose connection takes the keys) and the ID the next tab
 * gets.  run_screen is the active tab's grid; run->connection is the
 * active tab's connection.  They live as long as the terminal.
 */
static struct run_tab run_tabs[TERMINAL_TABS];
static unsigned run_tab_count;
static unsigned run_active;
static uint32_t run_tab_next = 1U;
static struct terminal_screen *run_screen;

/*
 * The clipboard's text and its length: the terminal's copy (Edit > Copy),
 * which its data source sends to other clients while it is the selection,
 * or another client's selection received for a paste; the text being
 * pasted into the shell (Edit > Paste) with how much of it was written,
 * between the brackets when the program asked for them; and the primary
 * selection or a drop received before it is pasted.  They live as long as
 * the terminal.
 */
static char run_clipboard[RUN_CLIPBOARD_MAX];
static size_t run_clipboard_length;
static char run_paste[RUN_PASTE_MAX];
static char run_received[RUN_CLIPBOARD_MAX];

/*
 * The pointer's selection: whether the left button is held
 * for a selection, or was pressed inside the range (a move then drags the
 * text out), where and with which serial, the press before (for double and
 * triple clicks: its time, its cell and how many clicks it made), and the
 * cell a drag of the range started at.  A cell is a column and a line
 * (screen.c numbers lines so they follow the text into the
 * scrollback).
 */
static int run_selecting;
static int run_drag_armed;
static int32_t run_press_x;
static int32_t run_press_y;
static uint32_t run_press_serial;
static uint32_t run_click_time;
static unsigned run_click_column;
static unsigned long run_click_line;
static unsigned run_clicks;
static unsigned run_anchor_column;
static unsigned long run_anchor_line;

/*
 * Whether the last click was a touch pad's tap: the compositor gives a
 * tap's press and release at once, with the same time (a button pressed
 * by a hand is held for some milliseconds).  A press soon after a tap may
 * be a double tap or a tap-and-drag, which the compositor gives as the
 * tap's click and then a held press; run_tap_drag says the press
 * held now came that way, so that its first move off the cell makes it the
 * drag of characters the user meant, not a double click's drag by words.
 */
static int run_last_tap;
static int run_tap_drag;

/*
 * A tap on the selected range (with a range selected, the first tap of
 * a double tap takes the selection away): the click of a
 * touch pad's tap does not clear the range at once but at run_tap_clear_at
 * (0: nothing waits), so that the tap-and-drag that may follow drags the
 * range out as a pressed pad does.  run_tap_second says the press held
 * now came within that time on the range: moved, it drags the range out;
 * let go, it was a double tap and selects the word.
 */
static uint64_t run_tap_clear_at;
static int run_tap_second;

/*
 * The unit a held selection grows by: 1 a cell (a click), 2 a
 * word (a double click), 3 a line (a triple click); the word or line the
 * double or triple click chose, which a drag keeps selected while it adds
 * whole words or lines on the side the pointer goes; and whether the drag
 * changed the range since the press.
 */
static unsigned run_unit;
static unsigned long run_unit_from[2];
static unsigned long run_unit_to[2];
static int run_unit_moved;

/*
 * The edge scrolling of a held selection: where the pointer
 * last was while the button selects, which way the view scrolls because
 * the pointer is past the grid's top (1, back into the scrollback) or
 * bottom (-1, toward the live screen) or 0 while it is on the grid, and
 * when the next step is due, in milliseconds.
 */
static int32_t run_pointer_x;
static int32_t run_pointer_y;
static int run_edge;
static uint64_t run_edge_at;

/*
 * The cells followed through a change of the grid's size: the anchor, the
 * last click, the two ends of the word or line held, and the first and
 * last cells of the search's match.
 */
#define RUN_PLACE_ANCHOR	0U
#define RUN_PLACE_CLICK		1U
#define RUN_PLACE_UNIT_FROM	2U
#define RUN_PLACE_UNIT_TO	3U
#define RUN_PLACE_MATCH_FIRST	4U
#define RUN_PLACE_MATCH_LAST	5U
#define RUN_PLACES		6U

/* How close in time a click makes a double or triple click, and how far a press moves before it drags, in milliseconds and pixels. */
#define RUN_CLICK_MS		400U
#define RUN_DRAG_DISTANCE	6

/* How long a tap's click on the range waits for a tap-and-drag before it clears the range: the compositor's tap-drag time (touchpad.c TAP_DRAG_MS) and a margin. */
#define RUN_TAP_DRAG_MS	350U

/* How often a selection held past the grid's edge scrolls, in milliseconds, and the most lines one step scrolls. */
#define RUN_EDGE_MS		60U
#define RUN_EDGE_LINES		8U

/* How many lines one notch of the wheel scrolls the view. */
#define RUN_WHEEL_LINES	3

/* The file of the fallback font the fonts' directory brings. */
#define RUN_BUNDLED_FALLBACK	"keiland-fallback.ttf"

/* The window's title as last set: the active tab's (OSC 0 or 2), or the program's. */
static char run_window_title[TERMINAL_TITLE];
static size_t run_paste_length;

/* The text selected with the pointer, which the primary selection sends (primary.c keeps a pointer to it). */
static char run_primary[RUN_CLIPBOARD_MAX];
static size_t run_paste_written;

/*
 * Whether the active connection reads a secret: its echo off on a whole
 * line, as a password prompt has it, and the ID of the tab that told so (a
 * connection that cannot tell its modes keeps what its own tab told, never
 * another tab's).  The window's text input is told it is secret meanwhile,
 * so the input method composes and learns nothing and the keys go as they
 * are.
 */
static int run_secret;
static uint32_t run_secret_tab;

/*
 * Whether the user turned the input method off with Session > Disable
 * Input Method (until the user turns it on again), and what the window's
 * text input was last told.  At the start the user has chosen nothing and
 * the text input, on as the window opened it, is not known yet.
 */
static int run_input_method_off;
static enum run_text_state run_text_state;

/*
 * Whether the text the pointer selects also goes to the clipboard, as
 * the settings keep it (Settings > Behavior changes it).
 */
static int run_copy_on_select;
static int run_hide_x11_keyboard;
static int run_target_display;
#ifdef __ANDROID__
static int run_target_saved_fullscreen;
#endif

/* The ID of the tab that was active before Shell > Settings chose the settings' tab (0: none), which the item chooses again. */
static uint32_t run_page_from;

/*
 * The ZTERM PAGE line's sums since it was last written (run_page_perf):
 * the settings' page's frames, why each was asked for, how each was shown
 * (whole, by parts, or not at all; refused by the window), the share of
 * the frame's pixels shown, the drawing's and the showing's total and
 * longest microseconds, and when the sums began.  Written only while the
 * environment's TERMINAL_PERF is 1, every RUN_PAGE_PERF_MS while the page
 * draws.
 */
#define RUN_PAGE_PERF_MS	1000U

struct run_page_sums {
	unsigned frames;
	unsigned dirty;
	unsigned moving;
	unsigned lit;
	unsigned whole;
	unsigned parts;
	unsigned none;
	unsigned refused;
	double area;
	uint64_t draw_total;
	uint64_t draw_most;
	uint64_t show_total;
	uint64_t show_most;
	uint64_t since;
};

static struct run_page_sums run_page_sums;

/*
 * The pixels the active picture's tab is drawn into (the drawing's size,
 * run_picture_count of them; NULL until the first is drawn), made larger
 * when the drawing grows and freed at the run's end.
 */
static uint32_t *run_picture_pixels;
static size_t run_picture_count;

/* The ID of the picture's or view's tab told it has the keyboard (0: none), which is told it lost it when another tab is chosen. */
static uint32_t run_picture_focused;

/* The ID of the program's view tab last told it is shown (0: none), which is told it is hidden when another tab is chosen. */
static uint32_t run_view_shown;

/*
 * The settings tab's connection: it has nothing to read, takes every key
 * without sending it anywhere and never ends (the tab closes when the
 * user closes it).  One for the run; it holds nothing.
 */
static size_t run_page_read(struct terminal_connection *connection, unsigned char *buffer, size_t size);
static int run_page_write(struct terminal_connection *connection, const unsigned char *bytes, size_t size, size_t *written);
static int run_page_resize(struct terminal_connection *connection, unsigned columns, unsigned rows, unsigned width, unsigned height);
static int run_page_mode(const struct terminal_connection *connection, unsigned *mode);
static unsigned run_page_event(struct terminal_connection *connection, const struct kl_app_event *event);
static unsigned run_page_pending(const struct terminal_connection *connection);
static void run_page_close(struct terminal_connection *connection);

/* The settings tab's connection's functions, and the connection. */
static const struct terminal_connection_ops run_page_ops = {
	run_page_read,
	run_page_write,
	run_page_resize,
	run_page_mode,
	run_page_event,
	run_page_pending,
	run_page_close,
	NULL,
	NULL,
	NULL
};
static struct terminal_connection run_page_connection = { &run_page_ops };

static int run_start(const struct terminal_run_options *options, struct run_state *run);
static int run_loop(const struct terminal_run_options *options, struct run_state *run);
static int run_resize(const struct terminal_run_options *options, struct run_state *run);
static int run_fallback_bundled(const char *fallback, const char *directory);
static void run_grid(unsigned width, unsigned height, unsigned *columns, unsigned *rows);
static void run_fit_tabs(const struct run_state *run);
static void run_tell_size(const struct run_state *run, struct terminal_connection *connection);
static int run_read_shell(struct terminal_connection *connection, struct terminal_screen *screen, unsigned ready);
static int run_write_shell(struct terminal_connection *connection);
static int run_menu_actions(const struct terminal_run_options *options, struct run_state *run);
static void run_menu_state(const struct terminal_run_options *options, const struct run_state *run, struct terminal_menu_state *state);
static void run_new_window(const struct terminal_run_options *options, const struct run_state *run);
static int run_zoom(const struct terminal_run_options *options, struct run_state *run, unsigned pixels);
static int run_rescale(const struct terminal_run_options *options, struct run_state *run);
static uint32_t run_window_units(const struct run_state *run, unsigned pixels);
static void run_ambiguous_wide(const struct terminal_run_options *options, struct run_state *run);
static int run_save_settings(const struct run_state *run);
static void run_theme(const struct terminal_run_options *options, struct run_state *run, unsigned theme);
static void run_find(int step);
static void run_search(const struct terminal_run_options *options);
static void run_copy(void);
static void run_start_paste(void);
static void run_drop_paste(void);
static void run_paste_begin(const char *text, size_t length, int lines);
static int run_tab_new(const struct terminal_run_options *options, struct run_state *run);
static int run_tab_connection_open(const struct terminal_run_options *options, struct run_state *run, struct terminal_connection *connection, const char *title);
static int run_open_vi_tab(const struct terminal_run_options *options, struct run_state *run, const char *path);
static void run_tab_switch(struct run_state *run, unsigned index);
static int run_tab_close(const struct terminal_run_options *options, struct run_state *run, unsigned index);
static int run_tab_find(uint32_t id);
static int run_tab_requests(const struct terminal_run_options *options, struct run_state *run);
static void run_tabs_show(const struct terminal_run_options *options);
static void run_title_copy(char *to, size_t size, const char *from);
static void run_pointer(void);
static void run_pointer_press(const struct terminal_pointer_event *event);
static void run_pointer_hold(const struct terminal_pointer_event *event);
static void run_primary_paste(void);
static void run_pointer_motion(const struct terminal_pointer_event *event);
static void run_pointer_release(const struct terminal_pointer_event *event);
static void run_pointer_let_go(const struct terminal_pointer_event *event);
static void run_tap_expire(uint64_t now);
static void run_range_clear(void);
static void run_select_word(unsigned column, unsigned long line);
static void run_cell(int32_t x, int32_t y, unsigned *column, unsigned long *line);
static void run_range(unsigned from_column, unsigned long from_line, unsigned to_column, unsigned long to_line);
static int run_word_character(unsigned column, unsigned long line);
static void run_unit_bounds(unsigned unit, unsigned column, unsigned long line, unsigned *from, unsigned *to);
static void run_unit_extend(unsigned column, unsigned long line);
static void run_selected_log(const char *how);
static void run_select_to_pointer(void);
static void run_edge_scroll(uint64_t now);
static void run_scroll(void);
static void run_view_log(const char *how);
static void run_touch_round(void);
static void run_text_cursor(void);
static unsigned run_preedit_cells(void);
static void run_secret_follow(struct terminal_connection *connection);
static void run_target_display_apply(int active);
static void run_text_apply(enum run_text_state state);
static void run_text_mode_follow(void);
static void run_text_secret_set(int secret);
static void run_text_picture(void);
static void run_text_surrounding(void);
static unsigned run_font_pixels(const struct run_state *run, unsigned pixels);
static unsigned run_padding(const struct run_state *run);
static void run_touch_queue(unsigned kind, const struct terminal_touch_pointer *made);
static int run_tab_settings(const struct terminal_run_options *options, struct run_state *run);
static int run_tab_settings_open(const struct terminal_run_options *options, struct run_state *run, unsigned from);
static int run_page_frame(struct run_state *run);
static void run_page_perf(unsigned wants, const struct terminal_page_parts *parts, int status, uint64_t frame_pixels, uint64_t draw_us, uint64_t show_us);
static void run_page_copy(void);
static void run_page_paste(void);
static void run_copy_on_select_switch(const struct terminal_run_options *options, struct run_state *run);
static void run_hide_x11_keyboard_switch(const struct terminal_run_options *options, struct run_state *run);
static void run_x11_keyboard_follow(void);
static int run_tabs_take(const struct terminal_run_options *options, struct run_state *run, const unsigned *ready, const uint32_t *told);
static int run_tab_picture_open(const struct terminal_run_options *options, struct run_state *run, struct terminal_connection *connection);
static void run_picture_output(unsigned index, unsigned ready);
static void run_picture_inputs(void);
static void run_picture_focus(unsigned index, int focused);
static int run_picture_frame(struct run_state *run);
static int run_tab_view_open(const struct terminal_run_options *options, struct run_state *run, struct terminal_connection *connection);
static void run_view_output(unsigned index, unsigned ready);
static void run_view_inputs(void);
static void run_view_drops(void);
static void run_view_focus(unsigned index, int focused);
static int run_view_frame(struct run_state *run);
static void run_view_copy(void);
static void run_view_paste(void);
static int run_confirm_tab_close(const struct terminal_run_options *options, struct run_state *run, unsigned index);
static int run_confirm_window_close(const struct terminal_run_options *options, struct run_state *run);
static int run_tab_busy(unsigned index);
static void run_close_ask(struct run_state *run, unsigned index, int whole);
static void run_close_follow(struct run_state *run, const unsigned *ready);

/*
 * Runs the terminal: opens the font, the window, the display and the first
 * tab, runs until the last tab or the window closes, tells the program how
 * the run ended (options->ended, before anything is torn down: a tab's
 * close is logged after it) and releases everything.
 *
 * Returns 0 for a normal end, or -1 when something failed; result says
 * which and why either way.
 */
int
terminal_run(
	const struct terminal_run_options *options,
	struct terminal_run_result *result)
{
	struct run_state run;
	int status;
	int error;

	/* Nothing has failed yet; the screen's scale is the options' (96ths, 96 by default). */
	memset(&run, 0, sizeof(run));
	run.connection = NULL;
	run.operation = "none";
	run.result = 0;
	run.reason = "closed";
	run.scale = options->scale;
	if (run.scale == 0U)
		run.scale = 96U;

	/* The font, the window, the drawing and the first tab; then the terminal runs until it ends. */
	status = run_start(options, &run);
	if (status == 0)
		status = run_loop(options, &run);

	/* How the run ended, for the program to say before the teardown. */
	error = errno;
	memset(result, 0, sizeof(*result));
	result->failed = 0;
	if (status != 0)
		result->failed = 1;
	result->operation = run.operation;
	result->result = run.result;
	result->error = error;
	result->reason = run.reason;

	/* The program hears how the run ended. */
	if (options->ended != NULL)
		options->ended(options->data, result);

	/* Each tab's connection, if it still runs, is hung up on. */
	while (run_tab_count > 0U)
		(void)run_tab_close(options, &run, run_tab_count - 1U);

	/* The pictures' pixels, the settings' page, the drawing before the window it draws into, then the font. */
	free(run_picture_pixels);
	run_picture_pixels = NULL;
	run_picture_count = 0U;
	terminal_page_close();
	terminal_display_close(run_display);
	run_display = NULL;
	terminal_touch_close(&run_touch);
	terminal_window_close(&run_window);
	terminal_font_close(&run_font);

	/* Reports a failed run. */
	if (status != 0)
		return -1;

	/* Succeeded: the run ended normally. */
	return 0;
}

/*
 * Reports whether a fallback font is the bundled one: the fonts' directory
 * (NULL for none) followed by a separator and the bundled file's name.  A
 * slash and a backslash count as the same separator.
 */
static int
run_fallback_bundled(
	const char *fallback,
	const char *directory)
{
	size_t index;
	int difference;

	/* Without the directory no file is the bundled one. */
	if (directory == NULL)
		return 0;

	/* The directory's part of the path. */
	for (index = 0U; directory[index] != '\0'; index++) {
		if (fallback[index] == directory[index])
			continue;
		if ((fallback[index] == '/' || fallback[index] == '\\') &&
		    (directory[index] == '/' || directory[index] == '\\'))
			continue;
		return 0;
	}

	/* A separator, then the bundled file's name. */
	if (fallback[index] != '/' && fallback[index] != '\\')
		return 0;
	difference = strcmp(fallback + index + 1U, RUN_BUNDLED_FALLBACK);
	return difference == 0;
}

/* Opens the font, the window and the drawing, sizes the grid and opens the first tab; returns nonzero on failure. */
static int
run_start(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	struct terminal_menu_state state;
	struct terminal_settings settings;
	unsigned pixels;
	int status;

	/* The settings kept from the last run (the defaults when there are none), and whether a selection is copied as well. */
	terminal_settings_load(&settings);
	run->ambiguous_wide = settings.ambiguous_wide;
	run->kept_pixels = settings.font_size;
	run->theme = settings.theme;
	run_copy_on_select = settings.copy_on_select;
	run_hide_x11_keyboard = settings.hide_x11_keyboard;
	printf("ZTERM SETTINGS run=%s ambiguous_wide=%d font_size=%u theme=%u copy_on_select=%d\n", options->token, run->ambiguous_wide, settings.font_size, settings.theme,
	       run_copy_on_select);

	/* The font's size: the one given on the command line, else the one kept, else the default. */
	pixels = options->pixels;
	if (!options->pixels_given && settings.font_size != 0U)
		pixels = settings.font_size;

	/* The font, at the screen's scale, which sets the cell's size. */
	run->operation = "terminal_font_open";
	status = terminal_font_open(&run_font, options->font, options->companion, run_font_pixels(run, pixels));

	/* A font that cannot be opened gives way to the program's own, when it has one. */
	if (status != 0 && options->font_default != NULL) {
		printf("ZTERM FONT font=refused error=%d\n", status);
		status = terminal_font_open(&run_font, options->font_default, options->companion, run_font_pixels(run, pixels));
	}

	/* Without a font there is no grid. */
	if (status != 0) {
		errno = status;
		return -1;
	}

	/* The fallback font for the characters the font has not got; without it they show the font's missing glyph. */
	status = ENOENT;
	if (options->fallback != NULL)
		status = terminal_font_fallback(&run_font, options->fallback);
	if (status != 0)
		printf("ZTERM FONT fallback=none error=%d\n", status);

	/* A fallback the user chose draws its characters before the scripts' fonts; the bundled one after them. */
	if (status == 0)
		run_font.fallback_chosen = !run_fallback_bundled(options->fallback, options->scripts);

	/* The colour emoji font for what neither has, read when a character first needs it, and the scripts' fonts likewise. */
	terminal_font_emoji(&run_font, options->emoji);
	run_font.script_directory = options->scripts;

	/* The grid's padding at the screen's scale. */
	run_font.padding = run_padding(run);

	/*
	 * The window, sized for the grid asked for: the grid's pixels at the
	 * scale, which the window's options take at 100 % (the window system
	 * makes them its screen's).
	 */
	run->operation = "terminal_window_open";
	status = terminal_window_open(&run_window,
				      options->display,
				      options->application,
				      options->title,
				      options->present,
				      run_window_units(run, options->columns * run_font.cell_width + 2U * run_font.padding),
				      run_window_units(run, options->rows * run_font.cell_height + 2U * run_font.padding));
	if (status != 0)
		return -1;
	run_window.open_sftp_item = options->open_sftp_menu;
	run_window.open_vi_item = options->open_vi_menu;
	run_window.hide_x11_keyboard_item = options->hide_x11_keyboard_menu;
	run_window.refuse_terminal_drop = options->refuse_terminal_drop;

	/* A window on a screen of another scale than the one asked has the font at its scale (a size the font cannot give keeps the old one). */
	if (run_window.scale != 0U && run_window.scale != run->scale) {
		run->scale = run_window.scale;
		status = terminal_font_resize(&run_font, run_font_pixels(run, pixels));
		if (status == ENOMEM) {
			run->operation = "terminal_font_resize";
			errno = status;
			return -1;
		}

		/* The padding at that scale too. */
		run_font.padding = run_padding(run);
	}

	/* The fingers; without memory for them they do nothing. */
	status = terminal_touch_open(&run_touch);
	if (status != 0)
		printf("ZTERM TOUCH none error=%d\n", status);

	/* The drawing, at the size the compositor gave. */
	status = terminal_display_open(&run_display, &run_window, &run_font);
	run->operation = terminal_display_operation(run_display, &run->result);
	if (status != 0)
		return -1;

	/* The grid that fits the window, and the theme it is drawn in. */
	run->pixels = pixels;
	run_window.theme = run->theme;
	terminal_display_size(run_display, &run->width, &run->height);
	run_grid(run->width, run->height, &run->columns, &run->rows);

	/* The menus, which the compositor draws (none from a compositor without the System Menu), with the item and the key the program asked for. */
	run_window.input_method_item = options->input_method_menu;
	run_window.ambiguous_wide_key = options->ambiguous_wide_key;
	run_window.fullscreen_alt_enter = options->fullscreen_alt_enter;
	run_window.forget_item = 0;
	if (options->forget_passphrases != NULL)
		run_window.forget_item = 1;
	run_window.settings_item = 0;
	if (options->page != NULL)
		run_window.settings_item = 1;
	run_window.new_window_item = 0;
	if (options->new_window != NULL)
		run_window.new_window_item = 1;
	run_menu_state(options, run, &state);
	run->operation = "terminal_menu_open";
	status = terminal_menu_open(&run_window, &state);
	if (status != 0)
		return -1;

	/* The first tab: its connection at that size. */
	run->operation = options->connector->operation;
	status = run_tab_new(options, run);
	if (status != 0)
		return -1;

	/* Succeeded: the terminal is up. */
	printf("ZTERM START run=%s columns=%u rows=%u cell=%ux%u window=%ux%u\n",
	       options->token, run->columns, run->rows, run_font.cell_width, run_font.cell_height,
	       run->width, run->height);
	fflush(stdout);
	return 0;
}

/* Runs until the last tab's connection ends or the window is closed; returns nonzero on a failure. */
static int
run_loop(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	struct terminal_menu_state state;
	uint64_t started;
	uint64_t now;
	unsigned stale;
	unsigned index;
	struct terminal_connection *connections[TERMINAL_TABS];
	unsigned ready[TERMINAL_TABS];
	unsigned pending[TERMINAL_TABS];
	uint32_t told[TERMINAL_TABS];
	int status;
	int timeout;
	int wait;
	int asked;
	int moving;
	int found;
	int error;

	/* One round per event: wait, read the shell, send the keys, redraw what changed. */
	started = terminal_clock();
	stale = 0U;
	for (;;) {
		/* Waits for the compositor or the shell (or less, until a held key repeats: the application's). */
		timeout = 1000;
		now = terminal_clock();

		/* The fingers' next round, when it comes first. */
		if (run_touch_due >= 0 && run_touch_due < timeout)
			timeout = run_touch_due;

		/* A tap's click on the range clears it when no tap-and-drag came in time. */
		if (run_tap_clear_at != 0U) {
			if (run_tap_clear_at <= now)
				timeout = 0;
			else if ((uint64_t)timeout > run_tap_clear_at - now)
				timeout = (int)(run_tap_clear_at - now);
		}

		/* A selection held past the grid's edge scrolls on its own time, even while the pointer rests. */
		if (run_selecting && run_edge != 0) {
			if (run_edge_at <= now)
				timeout = 0;
			else if ((uint64_t)timeout > run_edge_at - now)
				timeout = (int)(run_edge_at - now);
		}

		/*
		 * A change waiting for the compositor to take the last frame is
		 * drawn when it answers (which wakes the wait), or at the latest
		 * when the pace gives up waiting (pace.h).
		 */
		if (run_screen->changed && !run_window.page_active) {
			wait = terminal_window_frame_wait(&run_window, now);
			if (run->present_busy && wait == 0)
				wait = 16;
			if (wait < timeout)
				timeout = wait;
		}

		/* So is a frame of the settings' page (one that moves, or one an input asked for). */
		if (run_window.page_active) {
			moving = terminal_page_moving();
			if (moving) {
				wait = terminal_window_frame_wait(&run_window, now);
				if (run->present_busy && wait == 0)
					wait = 16;
				if (wait < timeout)
					timeout = wait;
			}
		}

		/* A picture's or view's frame waiting for a free window buffer wakes as soon as the compositor returns one. */
		if ((run_window.picture_active || run_window.view_active) && run_screen->changed && run->present_busy && timeout > 16)
			timeout = 16;

		/* The question before closing goes away once its program ends, looked at every so often. */
		if (run_window.close_open && timeout > RUN_CLOSE_CHECK_MS)
			timeout = RUN_CLOSE_CHECK_MS;

		/* A connection that still has something now (whatever events come) is not waited for. */
		for (index = 0; index < run_tab_count; index++) {
			connections[index] = run_tabs[index].connection;
			pending[index] = connections[index]->ops->pending(connections[index]);
			if (pending[index] != 0U)
				timeout = 0;
		}

		/* The keys are read in the modes the active tab's program asked for (DECCKM, DECKPAM). */
		run_window.key_modes = 0U;
		if (run_screen->cursor_keys_application)
			run_window.key_modes |= TERMINAL_KEYS_CURSOR;
		if (run_screen->keypad_application)
			run_window.key_modes |= TERMINAL_KEYS_KEYPAD;

		/* Runs the window system's events and learns what the connections told. */
		run->operation = "terminal_window_dispatch";
		status = terminal_window_dispatch(&run_window, connections, run_tab_count, timeout, ready);
		if (status != 0)
			return -1;

		/* What a connection still had counts as told, and which tab each place's bits are of. */
		for (index = 0; index < run_tab_count; index++) {
			ready[index] |= pending[index];
			told[index] = run_tabs[index].id;
		}

		/* The places no tab had are told nothing (a tab made later in the round is not given another's end). */
		for (;
		     index < TERMINAL_TABS;
		     index++) {
			ready[index] = 0U;
			told[index] = 0U;
		}

		/* The compositor closing the window ends the terminal unless a view or the program asks to confirm first. */
		if (run_window.closed) {
			run_window.closed = 0;
			if (run_confirm_window_close(options, run)) {
				run->reason = "closed";
				return 0;
			}
		}

		/* The question before closing answered by Enter: the window, or the tab. */
		if (run_window.close_answer) {
			run_window.close_answer = 0;
			run_window.close_open = 0;
			if (run_window.close_whole) {
				run->reason = "closed";
				return 0;
			}
			found = run_tab_find(run_window.close_tab);
			if (found >= 0) {
				status = run_tab_close(options, run, (unsigned)found);
				if (status != 0) {
					run->reason = "tabs-closed";
					return 0;
				}
			}
		}

		/* The menus' choices are carried out; Close Window (or closing the last tab) ends the terminal. */
		status = run_menu_actions(options, run);
		if (status < 0)
			return -1;
		if (status > 0) {
			run->reason = "menu-close";
			return 0;
		}

		/* What the titlebar asked of the tabs; closing the last one ends the terminal. */
		status = run_tab_requests(options, run);
		if (status < 0)
			return -1;
		if (status > 0) {
			run->reason = "tabs-closed";
			return 0;
		}

		/* A connection the user asked for the settings (on the active tab) opens them beside it, and goes on. */
		for (index = 0; index < run_tab_count && index < TERMINAL_TABS; index++) {
			/* The request, of the tab told, while it is the one the user works in. */
			if ((ready[index] & TERMINAL_READY_SETTINGS) == 0U || run_tabs[index].id != told[index])
				continue;
			if (index != run_active || run_tabs[index].settings)
				continue;

			/* The settings' tab, opened or chosen; one request a round. */
			status = run_tab_settings_open(options, run, index);
			if (status < 0)
				return -1;
			break;
		}

		/* The tabs of pictures the connections opened, each made the active one. */
		status = run_tabs_take(options, run, ready, told);
		if (status < 0)
			return -1;

		/* What each connection wrote goes on its grid, from the last tab so a closed one leaves the others' places; a connection's end closes its tab. */
		for (index = run_tab_count; index > 0U; index--) {
			/* A connection that told nothing to read and has not ended. */
			if (index - 1U >= TERMINAL_TABS || (ready[index - 1U] & (TERMINAL_READY_OUTPUT | TERMINAL_READY_EXIT)) == 0U)
				continue;

			/* A tab made or moved since the round's wait was not told this: it is read on the next round. */
			if (run_tabs[index - 1U].id != told[index - 1U])
				continue;

			/* A picture's or view's news: its title, and its pixels drawn again. */
			if (run_tabs[index - 1U].picture != NULL)
				run_picture_output(index - 1U, ready[index - 1U]);
			else if (run_tabs[index - 1U].view != NULL)
				run_view_output(index - 1U, ready[index - 1U]);

			/* Its bytes on its grid; its end closes its tab, and the last tab's ends the terminal. */
			status = run_read_shell(run_tabs[index - 1U].connection, run_tabs[index - 1U].screen, ready[index - 1U]);
			if (status != 0) {
				status = run_tab_close(options, run, index - 1U);
				if (status != 0) {
					run->reason = "shell-exited";
					return 0;
				}
			}
		}

		/* A drop on a non-view tab is refused when terminal drops are disabled. */
		if (run_window.view_drop_pending) {
			run_window.view_drop_pending = 0;
			kl_window_finish_drop(run_window.kui, 0U);
		}

		/* A drop on the window is pasted into the active shell (clipboard.c). */
		if (run_window.drop_pending)
			run_drop_paste();

		/* The fingers scroll the view, and their taps and long presses become the pointer's presses. */
		run_touch_round();

		/* The pointer selects, or drags the selected text out; a tap's wait on the range ends in time. */
		run_pointer();
		run_tap_expire(terminal_clock());

		/* The search bar's text and steps find their matches. */
		run_search(options);

		/* The question before closing: gone with its program, and drawn when it comes or goes. */
		run_close_follow(run, ready);

		/* The wheel and Shift+Page Up or Down scroll the view, and a selection past the edge scrolls it. */
		run_scroll();
		run_edge_scroll(terminal_clock());

		/* A key typed ends the selection (Edit > Select All, or the pointer's range). */
		if (run_window.input_length != 0U &&
		    (run_screen->selected ||
		     run_screen->range)) {
			run_screen->selected = 0;
			run_screen->range = 0;
			run_screen->changed = 1;
		}

		/* A key typed shows the live screen again, where the shell answers it, on whole lines. */
		if (run_window.input_length != 0U &&
		    (run_screen->view != 0U ||
		     run_screen->view_offset != 0)) {
			run_screen->view = 0U;
			run_screen->view_offset = 0;
			run_screen->changed = 1;
			run_view_log("key");
		}

		/* The window's input goes to the active picture's or view's tab as it came. */
		run_picture_inputs();
		run_view_inputs();
		run_view_drops();

		/* The keys typed and the text pasted go to the shell. */
		status = run_write_shell(run->connection);
		if (status != 0) {
			run->reason = "shell-exited";
			return 0;
		}

		/* A password prompt in the active connection tells the text input it is secret until it is answered. */
		run_secret_follow(run->connection);

		/* What an input method may take back: the grid's commits, while nothing came after them. */
		run_text_surrounding();

		/* The deadline, when one was given, ends the terminal. */
		now = terminal_clock();
		if (options->timeout != 0U && now - started >= (uint64_t)options->timeout * 1000U) {
			run->reason = "timeout";
			return 0;
		}

		/* Another scale draws the text at it (the new size, if any, follows). */
		if (run_window.rescaled) {
			status = run_rescale(options, run);
			if (status != 0)
				return -1;
		}

		/* A new size remakes the swapchain and the grid, and tells the shell. */
		if (run_window.resized) {
			status = run_resize(options, run);
			if (status != 0)
				return -1;
		}

		/* The menus show the terminal's state, and the titlebar its tabs (only a change is sent). */
		run_menu_state(options, run, &state);
		terminal_menu_refresh(&run_window, &state);
		run_tabs_show(options);

		/* The user's language changed: drawn again, the search bar and the question before closing in the new words. */
		if (run_window.language_changed) {
			run_window.language_changed = 0;
			run_screen->changed = 1;
		}

		/* The input method's text being composed changed: drawn again at the cursor. */
		if (run_window.preedit_changed) {
			run_window.preedit_changed = 0;
			run_screen->changed = 1;
		}

		/* What the keys type, read once a round: the cursor's shape and colour follow it. */
		run_text_mode_follow();

		/* The settings' page is drawn in the grid's place while its tab is active. */
		if (run_window.page_active) {
			status = run_page_frame(run);
			if (status != 0)
				return -1;
			if (options->open_vi != NULL && run_window.open_vi_requested) {
				run_window.open_vi_requested = 0;
				status = run_open_vi_tab(options, run, run_window.open_vi_path);
				if (status != 0)
					return -1;
			}
			continue;
		}

		/* So is the picture of a picture's tab. */
		if (run_window.picture_active) {
			status = run_picture_frame(run);
			if (status != 0)
				return -1;
			continue;
		}

		/* So is a program's view tab. */
		if (run_window.view_active) {
			status = run_view_frame(run);
			if (status != 0)
				return -1;
			continue;
		}

		/* Nothing changed: nothing to draw. */
		if (!run_screen->changed)
			continue;

		/*
		 * The compositor has not taken the last frame yet: the change
		 * waits for it, and whatever else changes meanwhile (a selection
		 * dragged on, the shell's output) is drawn in the same frame, as
		 * it is then, instead of a frame for each (pace.h).
		 */
		wait = terminal_window_frame_wait(&run_window, terminal_clock());
		if (wait != 0)
			continue;

		/* Draws the grid with the frame callback asked for it; a drawing out of date is remade and drawn again next round. */
		asked = terminal_window_frame_ask(&run_window, terminal_clock());
		status = terminal_display_draw(run_display, run_screen, &run_font, &run_window);
		run->operation = terminal_display_operation(run_display, &run->result);
		error = 0;
		if (status != 0)
			error = EIO;
		terminal_window_frame_shown(&run_window, asked, error);

		/* The window's buffers are all still with the compositor: keep the change and wait for one to return. */
		if (status == EBUSY) {
			run->present_busy = 1;
			continue;
		}

		/* A drawing out of date: the size is taken again, unless that keeps failing. */
		if (status == EAGAIN) {
			stale++;
			if (stale > RUN_STALE_LIMIT)
				return -1;
			run->present_busy = 0;
			run_window.resized = 1;
			continue;
		}

		/* Any other failure ends the terminal. */
		if (status != 0)
			return -1;

		/* The grid on the window is up to date. */
		stale = 0U;
		run->present_busy = 0;
		run_screen->changed = 0;

		/* The input method's candidates stay next to the cursor as drawn (only a change is sent). */
		run_text_cursor();
	}
}

/* Remakes the swapchain at the window's new size, fits the grid to it and tells the shell; returns nonzero on failure. */
static int
run_resize(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	int status;

	/* The drawing at the new size. */
	run_window.resized = 0;
	status = terminal_display_resize(run_display, run_window.width, run_window.height);
	run->operation = terminal_display_operation(run_display, &run->result);
	if (status != 0)
		return -1;

	/* The grid that fits it, for every tab, told to each connection. */
	terminal_display_size(run_display, &run->width, &run->height);
	run_grid(run->width, run->height, &run->columns, &run->rows);
	run_fit_tabs(run);

	/* The active grid, or the settings' page, is drawn again. */
	run_screen->changed = 1;
	if (run_window.page_active)
		terminal_page_shown(&run_window);

	/* Succeeded: the next frame is drawn at the new size. */
	printf("ZTERM RESIZE run=%s columns=%u rows=%u window=%ux%u\n", options->token, run->columns, run->rows, run->width, run->height);
	fflush(stdout);
	return 0;
}



/* Works out how many cells fit in the window, inside the padding. */
static void
run_grid(
	unsigned width,
	unsigned height,
	unsigned *columns,
	unsigned *rows)
{
	/* The window less the padding on both sides, in whole cells, at least one of each. */
	*columns = 1U;
	*rows = 1U;
	if (width > 2U * run_font.padding + run_font.cell_width)
		*columns = (width - 2U * run_font.padding) / run_font.cell_width;
	if (height > 2U * run_font.padding + run_font.cell_height)
		*rows = (height - 2U * run_font.padding) / run_font.cell_height;
	if (*columns > TERMINAL_MAX_COLUMNS)
		*columns = TERMINAL_MAX_COLUMNS;
	if (*rows > TERMINAL_MAX_ROWS)
		*rows = TERMINAL_MAX_ROWS;
}

/*
 * Gives every tab's grid the window's new size and tells each connection.
 * The long lines of a grid are laid out again, so the cells the pointer's
 * selection and the search remember in the active tab's grid go with their
 * characters; what the scrollback drops ends the selection or the match.
 */
static void
run_fit_tabs(
	const struct run_state *run)
{
	struct terminal_place places[RUN_PLACES];
	struct terminal_place *first;
	struct terminal_place *last;
	unsigned cells;
	unsigned index;

	/* The cells followed: the anchor, the click, the unit's ends, the match's first and last cells. */
	memset(places, 0, sizeof(places));
	places[RUN_PLACE_ANCHOR].column = run_anchor_column;
	places[RUN_PLACE_ANCHOR].line = run_anchor_line;
	places[RUN_PLACE_CLICK].column = run_click_column;
	places[RUN_PLACE_CLICK].line = run_click_line;
	places[RUN_PLACE_UNIT_FROM].column = (unsigned)run_unit_from[0];
	places[RUN_PLACE_UNIT_FROM].line = run_unit_from[1];
	places[RUN_PLACE_UNIT_TO].column = (unsigned)run_unit_to[0];
	places[RUN_PLACE_UNIT_TO].line = run_unit_to[1];
	first = &places[RUN_PLACE_MATCH_FIRST];
	last = &places[RUN_PLACE_MATCH_LAST];
	if (run_window.search_found) {
		first->column = run_window.search_column;
		first->line = run_window.search_line;
		last->column = run_window.search_column + run_window.search_cells - 1U;
		last->line = run_window.search_line;
	}

	/* Every tab's grid; the places go with the active one's. */
	for (index = 0U; index < run_tab_count; index++) {
		if (run_tabs[index].screen == run_screen) {
			terminal_screen_resize_places(run_screen, run->columns, run->rows, places, RUN_PLACES);
		} else {
			terminal_screen_resize(run_tabs[index].screen, run->columns, run->rows);
		}

		/* The connection is told after its grid is laid out. */
		run_tell_size(run, run_tabs[index].connection);
	}

	/* The places as they came back; what is gone ends the selection or the match. */
	run_anchor_column = places[RUN_PLACE_ANCHOR].column;
	run_anchor_line = places[RUN_PLACE_ANCHOR].line;
	run_click_column = places[RUN_PLACE_CLICK].column;
	run_click_line = places[RUN_PLACE_CLICK].line;
	run_unit_from[0] = places[RUN_PLACE_UNIT_FROM].column;
	run_unit_from[1] = places[RUN_PLACE_UNIT_FROM].line;
	run_unit_to[0] = places[RUN_PLACE_UNIT_TO].column;
	run_unit_to[1] = places[RUN_PLACE_UNIT_TO].line;

	/* Without the anchor or the click the next press is a first one. */
	if (places[RUN_PLACE_ANCHOR].gone || places[RUN_PLACE_CLICK].gone) {
		run_selecting = 0;
		run_clicks = 0U;
		run_unit = 1U;
	}

	/* Without a range there is nothing to drag out. */
	if (!run_screen->range) {
		run_drag_armed = 0;
		run_tap_second = 0;
		run_tap_clear_at = 0U;
	}

	/* No match to move. */
	if (!run_window.search_found)
		return;

	/* The match's first cell is no longer kept: there is no match. */
	if (first->gone) {
		run_window.search_found = 0;
		return;
	}

	/* A match the new width folds in two keeps the cells on its first row. */
	if (last->line == first->line) {
		cells = last->column - first->column + 1U;
	} else {
		cells = run_screen->columns - first->column;
	}
	run_window.search_column = first->column;
	run_window.search_line = first->line;
	run_window.search_cells = cells;
}

/*
 * Tells a connection the grid's size (a shell gets SIGWINCH), in cells and
 * in pixels; a picture's is told the drawing's pixels, with no cells.
 */
static void
run_tell_size(
	const struct run_state *run,
	struct terminal_connection *connection)
{
	unsigned width;
	unsigned height;
	int error;

	/* A picture or view fills the grid's place. */
	if (connection->ops->picture != NULL || connection->ops->view != NULL) {
		error = connection->ops->resize(connection, 0U, 0U, run->width, run->height);
		(void)error;
		return;
	}

	/* The grid's cells and the pixels they cover. */
	width = run->columns * run_font.cell_width;
	height = run->rows * run_font.cell_height;
	error = connection->ops->resize(connection, run->columns, run->rows, width, height);
	(void)error;
}

/*
 * Reads what a shell wrote and puts it on its grid; returns nonzero once
 * the shell has ended (what it wrote before its end is read first).
 */
static int
run_read_shell(
	struct terminal_connection *connection,
	struct terminal_screen *screen,
	unsigned ready)
{
	unsigned char buffer[8192];
	size_t count;
	int rounds;

	/* Reads bursts until nothing is left, at most a few before the grid is drawn again. */
	for (rounds = 0; rounds < 16; rounds++) {
		count = connection->ops->read(connection, buffer, sizeof(buffer));
		if (count == 0U)
			break;
		terminal_perf_step("read", (unsigned)count);
		terminal_screen_write(screen, buffer, count);
	}

	/* The shell ended and all it wrote is on the grid: it is gone. */
	if ((ready & TERMINAL_READY_EXIT) != 0U && count == 0U)
		return 1;

	/* More may follow (its end told again with what is left), read on the next round. */
	return 0;
}

/*
 * Follows the DisplaySink target display: while it is on the window takes no
 * keyboard nor text input, and when it ends they come back.
 */
static void
run_target_display_apply(
	int active)
{
	int state;

	state = (active != 0);
	if (state == run_target_display)
		return;
	run_target_display = state;
	if (state) {
#ifdef __ANDROID__
		run_target_saved_fullscreen = run_window.fullscreen;
#endif
		kl_window_suppress_keyboard(run_window.kui, 1);
		run_text_apply(RUN_TEXT_OFF);
#ifdef __ANDROID__
		terminal_window_set_fullscreen(&run_window, 1);
#endif
	} else {
		run_x11_keyboard_follow();
		/* A picture's or view's tab takes it at once; the grid's is told by run_secret_follow, which comes next. */
		if (!run_window.page_active) {
			if (run_window.picture_active || run_window.view_active) {
				run_text_picture();
			} else {
				run_text_state = RUN_TEXT_UNKNOWN;
			}
		}
#ifdef __ANDROID__
		if (!run_target_saved_fullscreen)
			terminal_window_set_fullscreen(&run_window, 0);
#endif
	}
}

/*
 * Keeps whether the keys type kana (the input method's mode), and draws the
 * grid or settings page again when it changes: the cursor is a blue block
 * then.
 */
static void
run_text_mode_follow(
	void)
{
	unsigned mode;
	int kana;

	/* The mode in the window's text input. */
	mode = kl_window_text_mode(run_window.kui);
	kana = 0;
	if (mode == KL_TEXT_MODE_KANA)
		kana = 1;

	/* Nothing changes to draw. */
	if (kana == run_window.kana)
		return;

	/* Records the new input mode and requests a redraw of the active view. */
	run_window.kana = kana;
	run_screen->changed = 1;
	if (run_window.page_active)
		terminal_page_shown(&run_window);
}

/*
 * Tells the window's text input what the grid, or a picture's or view's tab,
 * takes: nothing, ordinary text, or a secret.  The content type is told
 * before the text input is turned on, and it is turned on only when it was
 * not on already (Android would show the soft keyboard again).  The window
 * keeps whether it is secret too: it shows no text composed there and logs
 * none of what is typed.
 */
static void
run_text_apply(
	enum run_text_state state)
{
	int secret;

	/* The same as before: nothing to say. */
	if (state == run_text_state)
		return;

	/* The window keeps whether what is typed is a secret. */
	secret = 0;
	if (state == RUN_TEXT_SECRET)
		secret = 1;
	run_text_secret_set(secret);

	/* Off: the keys alone. */
	if (state == RUN_TEXT_OFF) {
		kl_window_text_input(run_window.kui, 0);
		run_text_state = state;
		return;
	}

	/* What the field is, before the text input is on. */
	if (secret) {
		kl_window_text_context(run_window.kui, NULL, 0U, 0U, KL_TEXT_HINT_HIDDEN | KL_TEXT_HINT_SENSITIVE, KL_TEXT_PURPOSE_PASSWORD);
	} else {
		kl_window_text_context(run_window.kui, NULL, 0U, 0U, 0U, KL_TEXT_PURPOSE_NORMAL);
	}

	/* On, unless it is already. */
	if (run_text_state == RUN_TEXT_OFF || run_text_state == RUN_TEXT_UNKNOWN)
		kl_window_text_input(run_window.kui, 1);
	run_text_state = state;
}

/*
 * Keeps whether what is typed in the window is a secret.  Entering one,
 * nothing composed stays shown; leaving one, what was typed there is
 * forgotten.
 */
static void
run_text_secret_set(
	int secret)
{
	/* The composition shown goes away. */
	if (secret && !run_window.text_secret) {
		run_window.preedit[0] = '\0';
		run_window.preedit_begin = -1;
		run_window.preedit_end = -1;
		run_window.preedit_changed = 1;
	}

	/* So does the text committed, going into a secret or out of one. */
	if ((secret != 0) != (run_window.text_secret != 0))
		run_window.last_commit[0] = '\0';

	/* The window shows and logs by it. */
	run_window.text_secret = secret;
}

/*
 * Tells the text input what stands before the cursor, which an input method
 * reads to take back what it committed: the grid's commits, while nothing
 * else was typed after them.  The screen's text is not told: the
 * terminal cannot tell the shell's line from its prompt or a program's
 * output.  A secret and a text input turned off are told by
 * run_text_apply, and the settings' page tells its own fields'.
 */
static void
run_text_surrounding(
	void)
{
	const char *text;
	size_t length;

	/* Only while ordinary text is asked for. */
	if (run_text_state != RUN_TEXT_NORMAL)
		return;

	/* Nothing to take back on a picture's or view's tab, or while the search bar takes the text. */
	text = NULL;
	length = 0U;
	if (!run_window.picture_active &&
	    !run_window.view_active &&
	    !run_window.search_open &&
	    !run_window.close_open &&
	    run_window.last_commit[0] != '\0') {
		text = run_window.last_commit;
		length = strlen(text);
	}

	/* Sent only when it changes. */
	kl_window_text_context(run_window.kui, text, length, length, 0U, KL_TEXT_PURPOSE_NORMAL);
}

/* Tells a picture's or view's tab's text input: off while the user keeps it off, else ordinary (never the grid's secret). */
static void
run_text_picture(void)
{
	/* The user's choice. */
	if (run_input_method_off) {
		run_text_apply(RUN_TEXT_OFF);
	} else {
		run_text_apply(RUN_TEXT_NORMAL);
	}
}

/*
 * Tells the window's text input that the active shell reads a secret, so
 * that the keys reach it as they are and nothing is composed or learned:
 * sudo, su, ssh and passwd turn the echo off and keep the whole line.  A
 * full-screen program that turns the echo off with the line (an editor,
 * ICANON off) keeps the input method.  The text input is off while the user
 * keeps it off (Session > Disable Input Method), for a password the
 * connection cannot see being asked.
 */
static void
run_secret_follow(
	struct terminal_connection *connection)
{
	unsigned mode;
	uint32_t tab;
	int secret;
	int changed;
	int target_display;
	int error;

	/* The settings' page asks for the text input itself while its tab is active. */
	if (run_window.page_active) {
		run_target_display_apply(0);
		run_text_secret_set(0);
		run_text_state = RUN_TEXT_UNKNOWN;
		return;
	}

	mode = 0U;
	error = ENOTSUP;
	if (connection != NULL)
		error = connection->ops->mode(connection, &mode);
	target_display = (error == 0 && (mode & TERMINAL_MODE_TARGET_DISPLAY) != 0U);
	run_target_display_apply(target_display);
	if (target_display)
		return;

	/* A picture's or view's tab has text input as the user left it. */
	if (run_window.picture_active || run_window.view_active)
		return;

	/* The active connection's modes; one that cannot tell them keeps what its own tab told before. */
	tab = 0U;
	if (run_tab_count > 0U)
		tab = run_tabs[run_active].id;
	secret = 0;
	if (tab == run_secret_tab)
		secret = run_secret;
	run_secret_tab = tab;

	/* A secret: no echo, on a whole line. */
	if (error == 0) {
		secret = 0;
		if ((mode & TERMINAL_MODE_ECHO) == 0U && (mode & TERMINAL_MODE_LINES) != 0U)
			secret = 1;
	}

	/* The secret as the connection tells it now. */
	changed = 0;
	if (secret != run_secret)
		changed = 1;
	run_secret = secret;

	/* The text input for what is typed: off for the user, told secret, or ordinary. */
	if (run_input_method_off) {
		run_text_apply(RUN_TEXT_OFF);

		/* A soft keyboard may still type with the input method off: a secret stays out of the log. */
		run_text_secret_set(run_secret);
	} else if (run_secret) {
		run_text_apply(RUN_TEXT_SECRET);
	} else {
		run_text_apply(RUN_TEXT_NORMAL);
	}

	/* The log line the tests read when the secret changed. */
	if (changed) {
		printf("ZTERM IME secret=%d\n", secret);
		fflush(stdout);
	}
}

/*
 * Writes the keys typed to the shell; returns nonzero once the shell has
 * gone.  What its input has no room for stays for a later round (the
 * shell tells when there is room).
 */
static int
run_write_shell(
	struct terminal_connection *connection)
{
	size_t count;
	int error;

	/* Text being pasted goes first, as much as the terminal takes. */
	if (run_paste_written < run_paste_length) {
		error = connection->ops->write(connection, (const unsigned char *)run_paste + run_paste_written, run_paste_length - run_paste_written, &count);
		if (error != 0)
			return 1;

		/* What was written is not written again. */
		run_paste_written += count;
	}

	/* Nothing typed. */
	if (run_window.input_length == 0U)
		return 0;

	/* The bytes typed, as many as the input takes. */
	error = connection->ops->write(connection, run_window.input, run_window.input_length, &count);
	if (error != 0)
		return 1;

	/* What was written leaves the buffer. */
	terminal_perf_step("write", (unsigned)count);
	memmove(run_window.input, run_window.input + count, run_window.input_length - count);
	run_window.input_length -= count;

	/* Succeeded: the keys went to the shell. */
	return 0;
}

/*
 * Carries out the actions the menus chose.  Returns 1 when one closes the
 * terminal, -1 when one failed, 0 otherwise.
 */
static int
run_menu_actions(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	uint32_t action;
	int status;

	/* Each action in the order it was chosen. */
	for (;;) {
		action = terminal_menu_take(&run_window);
		if (action == TERMINAL_ACTION_NONE)
			break;

		/* What the action does. */
		status = 0;
		switch (action) {
		case TERMINAL_ACTION_NEW_WINDOW:
			/* Another terminal, in a window of its own. */
			run_new_window(options, run);
			break;
		case TERMINAL_ACTION_CLOSE:
			/* The terminal ends unless a view or the program asks to confirm first. */
			if (!run_confirm_window_close(options, run))
				break;
			return 1;
		case TERMINAL_ACTION_NEW_TAB:
			/* Another shell, in a tab of its own. */
			status = run_tab_new(options, run);
			break;
		case TERMINAL_ACTION_CLOSE_TAB:
			/* The active tab closes unless it asks to confirm first; the last one's end ends the terminal. */
			if (!run_confirm_tab_close(options, run, run_active))
				break;
			status = run_tab_close(options, run, run_active);
			if (status != 0)
				return 1;
			break;
		case TERMINAL_ACTION_COPY:
			/* The selected text into the terminal's clipboard (the settings' or view's while active; a picture has none). */
			if (run_window.page_active)
				run_page_copy();
			else if (run_window.view_active)
				run_view_copy();
			else if (!run_window.picture_active)
				run_copy();
			break;
		case TERMINAL_ACTION_PASTE:
			/* The clipboard's text to the shell, as if typed (into the settings' or view's while active; a picture's program pastes its own). */
			if (run_window.page_active)
				run_page_paste();
			else if (run_window.view_active)
				run_view_paste();
			else if (!run_window.picture_active)
				run_start_paste();
			break;
		case TERMINAL_ACTION_SELECT_ALL:
			/* The whole screen is selected until a key is typed (not the settings' page, a picture, nor a view). */
			if (run_window.page_active || run_window.picture_active || run_window.view_active)
				break;
			run_screen->selected = 1;
			run_screen->changed = 1;
			break;
		case TERMINAL_ACTION_ZOOM_IN:
			/* The text a step larger, or one of the fixed sizes below. */
			status = run_zoom(options, run, run->pixels + TERMINAL_PIXELS_STEP);
			break;
		case TERMINAL_ACTION_ZOOM_OUT:
			status = run_zoom(options, run, run->pixels - TERMINAL_PIXELS_STEP);
			break;
		case TERMINAL_ACTION_ZOOM_NORMAL:
			status = run_zoom(options, run, options->pixels);
			break;
		case TERMINAL_ACTION_SIZE_SMALL:
			status = run_zoom(options, run, TERMINAL_PIXELS_SMALL);
			break;
		case TERMINAL_ACTION_SIZE_MEDIUM:
			status = run_zoom(options, run, TERMINAL_PIXELS_MEDIUM);
			break;
		case TERMINAL_ACTION_SIZE_LARGE:
			status = run_zoom(options, run, TERMINAL_PIXELS_LARGE);
			break;
		case TERMINAL_ACTION_SIZE_HUGE:
			status = run_zoom(options, run, TERMINAL_PIXELS_HUGE);
			break;
		case TERMINAL_ACTION_FULLSCREEN:
			/* The compositor's configure says whether it happened. */
			if (run_window.fullscreen)
				terminal_window_set_fullscreen(&run_window, 0);
			else
				terminal_window_set_fullscreen(&run_window, 1);
			break;
		case TERMINAL_ACTION_INTERRUPT:
			/* ^C, as if typed. */
			terminal_window_type(&run_window, "\003", 1U);
			break;
		case TERMINAL_ACTION_END_OF_FILE:
			/* ^D, as if typed. */
			terminal_window_type(&run_window, "\004", 1U);
			break;
		case TERMINAL_ACTION_CLEAR:
			/* The cursor home and the screen erased. */
			terminal_screen_write(run_screen, (const unsigned char *)"\033[H\033[2J", 7U);
			break;
		case TERMINAL_ACTION_RESET:
			/* The screen as it started, at its size, with the width setting kept. */
			terminal_screen_init(run_screen, run->columns, run->rows);
			terminal_screen_set_ambiguous_wide(run_screen, run->ambiguous_wide);
			break;
		case TERMINAL_ACTION_AMBIGUOUS_WIDE:
			/* Ambiguous-width characters written from now on take the other width. */
			run_ambiguous_wide(options, run);
			break;
		case TERMINAL_ACTION_FIND:
			/* The search bar opens with the text looked for last; the settings' page, a picture and a view have none. */
			if (!run_window.page_active && !run_window.picture_active && !run_window.view_active)
				run_find(0);
			break;
		case TERMINAL_ACTION_FIND_NEXT:
			/* The next older match. */
			if (!run_window.page_active && !run_window.picture_active && !run_window.view_active)
				run_find(1);
			break;
		case TERMINAL_ACTION_FIND_PREVIOUS:
			/* The next newer match. */
			if (!run_window.page_active && !run_window.picture_active && !run_window.view_active)
				run_find(-1);
			break;
		case TERMINAL_ACTION_THEME_DARK:
			run_theme(options, run, TERMINAL_THEME_DARK);
			break;
		case TERMINAL_ACTION_THEME_LIGHT:
			run_theme(options, run, TERMINAL_THEME_LIGHT);
			break;
		case TERMINAL_ACTION_THEME_CONTRAST:
			run_theme(options, run, TERMINAL_THEME_CONTRAST);
			break;
		case TERMINAL_ACTION_INPUT_METHOD_OFF:
			/* The input method off until chosen again; the text input follows on this round. */
			if (run_input_method_off)
				run_input_method_off = 0;
			else
				run_input_method_off = 1;
			run_secret_follow(run->connection);
			printf("ZTERM IME menu-off=%d\n", run_input_method_off);
			break;
		case TERMINAL_ACTION_FORGET_PASSPHRASES:
			/* The program forgets the passphrases it keeps. */
			if (options->forget_passphrases != NULL)
				options->forget_passphrases(options->data);
			break;
		case TERMINAL_ACTION_SETTINGS:
			/* The settings' tab, opened or chosen (a program without them has none). */
			status = run_tab_settings(options, run);
			break;
		case TERMINAL_ACTION_COPY_ON_SELECT:
			/* A selection copied as well, or not, from now on and kept for the next run. */
			run_copy_on_select_switch(options, run);
			break;
		case TERMINAL_ACTION_OPEN_SFTP:
			/* Opens an SFTP tab on the active terminal tab's connection. */
			if (options->open_sftp != NULL &&
			    run_tab_count > 0U &&
			    !run_tabs[run_active].settings &&
			    run_tabs[run_active].picture == NULL &&
			    run_tabs[run_active].view == NULL)
				status = options->open_sftp(options->data, run->connection);
			break;
		case TERMINAL_ACTION_OPEN_VI:
			/* Opens a file in an embedded vi tab. */
			if (options->open_vi != NULL)
				status = run_open_vi_tab(options, run, NULL);
			break;
		case TERMINAL_ACTION_HIDE_X11_KEYBOARD:
			/* Toggles hiding the soft keyboard on X11 tabs and persists the choice. */
			run_hide_x11_keyboard_switch(options, run);
			break;
		case TERMINAL_ACTION_ABOUT:
			/* A line about the terminal on the screen (there are no dialogs). */
			if (options->about != NULL)
				terminal_screen_write(run_screen, (const unsigned char *)options->about, strlen(options->about));
			break;
		default:
			/* An action this terminal does not have. */
			break;
		}

		/* A failed action ends the terminal. */
		if (status != 0)
			return -1;

		/* The settings' page shows what the action changed. */
		if (run_window.page_active)
			terminal_page_shown(&run_window);

		/* The log line the tests read. */
		printf("ZTERM ACTION run=%s action=%u\n", options->token, action);
		fflush(stdout);
	}

	/* Succeeded: every action was carried out. */
	return 0;
}

/* Describes the terminal's state for the menus. */
static void
run_menu_state(
	const struct terminal_run_options *options,
	const struct run_state *run,
	struct terminal_menu_state *state)
{
	const struct terminal_view_ops *view;

	/* Disables menu actions until their initial state is supplied. */
	memset(state, 0, sizeof(*state));

	/* The first menu exists before the first tab has a screen to select from. */
	if (run_window.view_active && run_tab_count > 0U) {
		view = run_tabs[run_active].view;
		if (view != NULL && view->can_copy != NULL)
			state->selection = view->can_copy(run->connection);
	} else if (run_screen != NULL) {
		/* A selected cell or range enables actions on the terminal's text. */
		if (run_screen->selected || run_screen->range)
			state->selection = 1;
	}

	/* Clipboard, type size, fullscreen and the width setting do not depend on a tab. */
	if (run_window.view_active && run_tab_count > 0U && run_tabs[run_active].view != NULL && run_tabs[run_active].view->can_paste != NULL)
		state->clipboard = run_tabs[run_active].view->can_paste(run->connection);
	else
		state->clipboard = terminal_clipboard_has_text(&run_window);
	state->pixels = run->pixels;
	state->fullscreen = run_window.fullscreen;
	state->ambiguous_wide = run->ambiguous_wide;
	state->theme = run->theme;
	state->can_find_again = 0;
	if (!run_window.page_active && !run_window.picture_active && !run_window.view_active && run_window.search_length != 0U)
		state->can_find_again = 1;
	state->input_method_off = run_input_method_off;
	state->hide_x11_keyboard = run_hide_x11_keyboard;
	if (options->can_open_sftp != NULL &&
	    run_tab_count > 0U &&
	    !run_tabs[run_active].settings &&
	    run_tabs[run_active].picture == NULL &&
	    run_tabs[run_active].view == NULL)
		state->can_open_sftp = options->can_open_sftp(options->data, run->connection);
}

/*
 * Opens a new window the program's way (another terminal, apart from this
 * one: it keeps nothing of this terminal's); a program without new
 * windows does nothing.
 */
static void
run_new_window(
	const struct terminal_run_options *options,
	const struct run_state *run)
{
	/* Nothing of the run is handed over. */
	(void)run;

	/* The program's own way, from this window. */
	if (options->new_window == NULL)
		return;
	options->new_window(options->data, run_window.app, run_window.kui);
}

/*
 * Draws the text at another size (within TERMINAL_PIXELS_MIN and _MAX):
 * the grid that fits the window is made again and told to the shell.
 * Returns 0, or -1 when the font cannot be drawn at all any more.
 */
static int
run_zoom(
	const struct terminal_run_options *options,
	struct run_state *run,
	unsigned pixels)
{
	int error;

	/* The size stays within the bounds. */
	if (pixels < TERMINAL_PIXELS_MIN)
		pixels = TERMINAL_PIXELS_MIN;
	if (pixels > TERMINAL_PIXELS_MAX)
		pixels = TERMINAL_PIXELS_MAX;

	/* An unchanged size does nothing. */
	if (pixels == run->pixels)
		return 0;

	/* The font at the new size (at the screen's scale), once no frame reads the atlas; a size it cannot give keeps the old one. */
	(void)terminal_display_idle(run_display);
	error = terminal_font_resize(&run_font, run_font_pixels(run, pixels));
	if (error == ENOMEM) {
		run->operation = "terminal_font_resize";
		errno = error;
		return -1;
	}

	/* A size the font cannot be measured at is not taken. */
	if (error != 0)
		return 0;

	/* The size the menus show and Zoom In and Out step from, kept for the next run. */
	run->pixels = pixels;
	run->kept_pixels = pixels;
	error = run_save_settings(run);
	if (error != 0)
		printf("ZTERM SETTINGS save-failed error=%d\n", error);

	/* The grid that fits the window at the new size, for every tab, told to each shell. */
	run_grid(run->width, run->height, &run->columns, &run->rows);
	run_fit_tabs(run);

	/* The active grid is drawn again. */
	run_screen->changed = 1;

	/* Succeeded: the next frame draws at the new size. */
	printf("ZTERM ZOOM run=%s pixels=%u columns=%u rows=%u\n", options->token, pixels, run->columns, run->rows);
	fflush(stdout);
	return 0;
}

/*
 * Draws the text at the window's new scale (moved to another screen, or
 * the screen's scale changed): the same size at 96 dots an inch, the
 * font at the scale's pixels, the grid that fits the window made again
 * and told to the shell, and the settings' page drawn again.  Returns 0,
 * or -1 when the font cannot be drawn at all any more.
 */
static int
run_rescale(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	unsigned previous;
	unsigned scale;
	int error;

	/* The scale told (none is the base one); an unchanged one does nothing. */
	run_window.rescaled = 0;
	scale = run_window.scale;
	if (scale == 0U)
		scale = KL_SCALE_BASE;
	if (scale == run->scale)
		return 0;

	/* The font at the size at the new scale, once no frame reads the atlas; a size it cannot give keeps the old scale. */
	(void)terminal_display_idle(run_display);
	previous = run->scale;
	run->scale = scale;
	error = terminal_font_resize(&run_font, run_font_pixels(run, run->pixels));
	if (error == ENOMEM) {
		run->operation = "terminal_font_resize";
		errno = error;
		return -1;
	}

	/* A size the font cannot be measured at is not taken. */
	if (error != 0) {
		run->scale = previous;
		return 0;
	}

	/* The padding at the new scale. */
	run_font.padding = run_padding(run);

	/* The grid that fits the window at the new cell, for every tab, told to each shell. */
	run_grid(run->width, run->height, &run->columns, &run->rows);
	run_fit_tabs(run);

	/* The active grid, or the settings' page, is drawn again. */
	run_screen->changed = 1;
	terminal_page_shown(&run_window);

	/* The new scale, cell and grid, in the log. */
	printf("ZTERM SCALE run=%s scale=%u cell=%ux%u columns=%u rows=%u\n",
	       options->token,
	       scale,
	       run_font.cell_width,
	       run_font.cell_height,
	       run->columns,
	       run->rows);
	fflush(stdout);

	/* Succeeded: the next frame draws at the new scale. */
	return 0;
}

/*
 * Turns View > Treat Ambiguous-Width Characters as Wide over: every tab's
 * grid gives the next Ambiguous characters the other width (what is on
 * the screens stays as it is), and the settings file keeps the choice for
 * the next run.
 */
static void
run_ambiguous_wide(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	unsigned index;
	int error;

	/* The other setting; the menu shows it checked or not on the next refresh. */
	if (run->ambiguous_wide) {
		run->ambiguous_wide = 0;
	} else {
		run->ambiguous_wide = 1;
	}

	/* Every tab's grid follows at once. */
	for (index = 0U; index < run_tab_count; index++)
		terminal_screen_set_ambiguous_wide(run_tabs[index].screen, run->ambiguous_wide);

	/* The settings file keeps it; a failed write leaves this run changed and is reported. */
	error = run_save_settings(run);

	/* The log line the tests read. */
	printf("ZTERM AMBIGUOUS run=%s wide=%d saved=%d\n", options->token, run->ambiguous_wide, error);
	fflush(stdout);
}

/* Keeps the run's settings for the next run; returns 0 or an errno value. */
static int
run_save_settings(
	const struct run_state *run)
{
	struct terminal_settings settings;
	int error;

	/* The width setting, the font's size kept (0: none) and the theme. */
	memset(&settings, 0, sizeof(settings));
	settings.ambiguous_wide = run->ambiguous_wide;
	settings.font_size = run->kept_pixels;
	settings.theme = run->theme;
	settings.copy_on_select = run_copy_on_select;
	settings.hide_x11_keyboard = run_hide_x11_keyboard;

	/* The settings file keeps them. */
	error = terminal_settings_save(&settings);
	if (error != 0)
		return error;

	/* Succeeded: the next run reads them. */
	return 0;
}

/*
 * Draws the window in a colour theme (View > Theme), kept for
 * the next run.
 */
static void
run_theme(
	const struct terminal_run_options *options,
	struct run_state *run,
	unsigned theme)
{
	int error;

	/* The theme the window is drawn in from the next frame. */
	run->theme = theme;
	run_window.theme = theme;
	run_screen->changed = 1;

	/* The settings file keeps it; a failed write leaves this run changed and is reported. */
	error = run_save_settings(run);

	/* The log line the tests read. */
	printf("ZTERM THEME run=%s theme=%u saved=%d\n", options->token, theme, error);
	fflush(stdout);
}

/*
 * Opens the search bar (Edit > Find, step 0), or takes a step to the
 * next older (1) or newer (-1) match of the text looked for last; a step
 * without a text opens the bar instead.
 */
static void
run_find(
	int step)
{
	/* The question before closing gives way to the search. */
	run_window.close_open = 0;

	/* The bar opens, showing the text looked for last; the main loop finds it again. */
	if (step == 0 || run_window.search_length == 0U) {
		run_window.search_open = 1;
		run_window.search_kept = 1;
		run_window.search_edited = 1;
		return;
	}

	/* The step, taken with the bar open. */
	run_window.search_open = 1;
	run_window.search_kept = 0;
	run_window.search_step = step;
}

/*
 * Finds the search bar's text: a text that changed is looked
 * for back from the bottom of the window, a step goes on from the match
 * shown; a match found is brought into the window and marked.
 */
static void
run_search(
	const struct terminal_run_options *options)
{
	uint32_t query[TERMINAL_SEARCH_LENGTH];
	unsigned long from_line;
	unsigned long line;
	unsigned from_column;
	unsigned column;
	unsigned cells;
	size_t count;
	int direction;
	int edited;
	int found;
	char room[TYPED_LOG_ROOM];
	const char *said;

	/* Only a changed text or a step asks for a search. */
	if (!run_window.search_edited && run_window.search_step == 0)
		return;

	/* A closed bar marks nothing; the window is drawn without it. */
	if (!run_window.search_open) {
		run_window.search_edited = 0;
		run_window.search_step = 0;
		run_window.search_found = 0;
		run_screen->changed = 1;
		printf("ZTERM SEARCH run=%s closed\n", options->token);
		fflush(stdout);
		return;
	}

	/* The text's characters. */
	count = terminal_search_decode(run_window.search_query, run_window.search_length, query, TERMINAL_SEARCH_LENGTH);

	/* A changed text from below the window's last row back; a step from the match shown, its way. */
	direction = 1;
	from_line = run_screen->scrolled - run_screen->view + run_screen->rows;
	from_column = 0U;
	edited = run_window.search_edited;
	if (!edited && run_window.search_found) {
		direction = run_window.search_step;
		from_line = run_window.search_line;
		from_column = run_window.search_column;
	}

	/* The change and the step are taken. */
	run_window.search_edited = 0;
	run_window.search_step = 0;

	/* The match; none keeps the view where it is. */
	found = terminal_search_find(run_screen, query, count, from_line, from_column, direction, &line, &column, &cells);
	if (found) {
		run_window.search_found = 1;
		run_window.search_line = line;
		run_window.search_column = column;
		run_window.search_cells = cells;
		terminal_search_show(run_screen, line);
	} else if (edited) {
		/* A changed text that is nowhere has no match to show; a step past the last keeps the one shown. */
		run_window.search_found = 0;
	}

	/* The bar and the marks are drawn again. */
	run_screen->changed = 1;

	/* The log line the tests read: the query only when asked for. */
	said = typed_log_text(room, run_window.search_query);
	printf("ZTERM SEARCH run=%s query=%s found=%d line=%lu column=%u cells=%u view=%u\n",
	       options->token,
	       said,
	       found,
	       run_window.search_line,
	       run_window.search_column,
	       run_window.search_cells,
	       run_screen->view);
	fflush(stdout);
}

/* Copies the selected text to the clipboard (Edit > Copy: the pointer's range, or the whole screen selected). */
static void
run_copy(void)
{
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;

	/* Nothing is copied without a selection. */
	if (!run_screen->selected && !run_screen->range)
		return;

	/* The text, as it is on the screen now. */
	run_clipboard_length = terminal_screen_text(run_screen, run_clipboard, sizeof(run_clipboard));
	said_length = typed_log_bytes(length_room, run_clipboard_length);
	printf("ZTERM COPY%s\n", said_length);
	fflush(stdout);

	/* It is the selection other clients paste (clipboard.c). */
	terminal_clipboard_set(&run_window, run_clipboard, run_clipboard_length);
}

/*
 * Starts pasting the clipboard into the shell (Edit > Paste): line breaks
 * become carriage returns, as the Enter key sends them.
 */
static void
run_start_paste(void)
{
	int own;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;

	/* Another client's selection is received first (the terminal's own copy is already here). */
	own = terminal_clipboard_own(&run_window);
	if (!own)
		run_clipboard_length = terminal_clipboard_receive(&run_window, run_clipboard, sizeof(run_clipboard));

	/* The clipboard's text, line breaks turned into what Enter sends; the main loop writes it as the shell takes it. */
	run_paste_begin(run_clipboard, run_clipboard_length, 1);
	said_length = typed_log_bytes(length_room, run_clipboard_length);
	printf("ZTERM PASTE%s\n", said_length);
	fflush(stdout);
}

/*
 * Pastes the primary selection into the shell (a middle click):
 * line breaks become carriage returns, as the Enter key sends them.
 */
static void
run_primary_paste(void)
{
	size_t length;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;

	/* A paste still being written is not interrupted. */
	if (run_paste_written < run_paste_length)
		return;

	/* The primary selection's text (the terminal's own, or another client's). */
	length = terminal_primary_receive(&run_window, run_received, sizeof(run_received));

	/* Line breaks are what Enter sends; the main loop writes it as the shell takes it. */
	run_paste_begin(run_received, length, 1);
	said_length = typed_log_bytes(length_room, length);
	printf("ZTERM PASTE primary%s\n", said_length);
	fflush(stdout);
}

/*
 * Opens a new tab with a connection of its own, at the grid's size, and
 * makes it the active one.  Returns 0, or -1 with errno set when the
 * connection cannot be opened (a full window has no new tab and returns 0).
 */
static int
run_tab_new(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	const struct terminal_connector *connector;
	struct terminal_connection *connection;
	struct run_tab *tab;
	struct terminal_screen *screen;
	unsigned width;
	unsigned height;
	int error;

	/* A full window has no new tab. */
	if (run_tab_count == TERMINAL_TABS)
		return 0;

	/* The tab's grid. */
	screen = malloc(sizeof(*screen));
	if (screen == NULL) {
		errno = ENOMEM;
		return -1;
	}

	/* Empty, at the grid's size, with the window's width setting. */
	terminal_screen_init(screen, run->columns, run->rows);
	terminal_screen_set_ambiguous_wide(screen, run->ambiguous_wide);

	/* Its connection, at the grid's size, which writes the tab's first title. */
	connector = options->connector;
	tab = &run_tabs[run_tab_count];
	memset(tab, 0, sizeof(*tab));
	width = run->columns * run_font.cell_width;
	height = run->rows * run_font.cell_height;
	error = connector->open(connector->data,
				run_window.app,
				run_tab_next,
				run->columns,
				run->rows,
				width,
				height,
				tab->title,
				sizeof(tab->title),
				&connection);
	if (error != 0) {
		free(screen);
		errno = error;
		return -1;
	}

	/* The tab, at the end, with its ID. */
	tab->screen = screen;
	tab->connection = connection;
	tab->id = run_tab_next;
	run_tab_next++;
	run_tab_count++;

	/* Succeeded: it is the active one. */
	run_tab_switch(run, run_tab_count - 1U);
	printf("ZTERM TAB new run=%s id=%u count=%u\n", options->token, tab->id, run_tab_count);
	fflush(stdout);
	return 0;
}

/*
 * Opens a normal terminal grid tab for an already-created connection and
 * makes it the active one.  Closes connection without error if the window
 * already holds TERMINAL_TABS.
 */
static int
run_tab_connection_open(
	const struct terminal_run_options *options,
	struct run_state *run,
	struct terminal_connection *connection,
	const char *title)
{
	struct terminal_screen *screen;
	struct run_tab *tab;

	/* Rejects when no connection was provided or the window is full. */
	if (connection == NULL || run_tab_count == TERMINAL_TABS) {
		if (connection != NULL)
			connection->ops->close(connection);
		printf("ZTERM TAB refused run=%s count=%u\n", options->token, run_tab_count);
		fflush(stdout);
		return 0;
	}

	/* Allocates the tab's terminal screen. */
	screen = malloc(sizeof(*screen));
	if (screen == NULL) {
		connection->ops->close(connection);
		errno = ENOMEM;
		return -1;
	}

	/* Initializes the grid and registers the tab. */
	terminal_screen_init(screen, run->columns, run->rows);
	terminal_screen_set_ambiguous_wide(screen, run->ambiguous_wide);

	/* Populates the tab slot with its title. */
	tab = &run_tabs[run_tab_count];
	memset(tab, 0, sizeof(*tab));
	tab->screen = screen;
	tab->connection = connection;
	tab->id = run_tab_next;
	if (title != NULL && title[0] != '\0')
		run_title_copy(tab->title, sizeof(tab->title), title);
	else
		(void)snprintf(tab->title, sizeof(tab->title), "Terminal %u", tab->id);
	run_tab_next++;
	run_tab_count++;

	/* Notifies the connection of its size and activates the new tab. */
	run_tell_size(run, connection);
	run_tab_switch(run, run_tab_count - 1U);
	printf("ZTERM TAB new run=%s id=%u count=%u\n", options->token, tab->id, run_tab_count);
	fflush(stdout);
	return 0;
}

/*
 * Asks options->open_vi to open path (or prompt when path is NULL) and opens
 * a terminal grid tab for it.  Cancellation (ECANCELED) is not an error.
 */
static int
run_open_vi_tab(
	const struct terminal_run_options *options,
	struct run_state *run,
	const char *path)
{
	struct terminal_connection *vi_conn;
	char vi_title[TERMINAL_TITLE];
	int vi_err;

	/* Invokes the program's vi opener and opens the resulting tab. */
	vi_conn = NULL;
	vi_title[0] = '\0';
	vi_err = options->open_vi(options->data, &run_window, run->columns, run->rows,
	    path, vi_title, sizeof(vi_title), &vi_conn);
	if (vi_err == 0 && vi_conn != NULL)
		return run_tab_connection_open(options, run, vi_conn, vi_title);
	if (vi_err == ECANCELED)
		return 0;
	return -1;
}

/* Makes a tab the active one: its grid is drawn and its shell takes the keys. */
static void
run_tab_switch(
	struct run_state *run,
	unsigned index)
{
	int leaving_picture;
	int found;

	/* Only a tab that is there. */
	if (index >= run_tab_count)
		return;

	/* The active tab's grid and shell. */
	run_active = index;
	run_screen = run_tabs[index].screen;
	run->connection = run_tabs[index].connection;

	/* The picture's or view's tab that had the keyboard loses it (one closed is told nothing); the inputs queued were the tab's before. */
	if (run_picture_focused != 0U && run_picture_focused != run_tabs[index].id) {
		found = run_tab_find(run_picture_focused);
		if (found >= 0) {
			if (run_tabs[found].picture != NULL)
				run_picture_focus((unsigned)found, 0);
			else if (run_tabs[found].view != NULL)
				run_view_focus((unsigned)found, 0);
		}
		run_picture_focused = 0U;
	}
	if (run_view_shown != 0U && run_view_shown != run_tabs[index].id) {
		found = run_tab_find(run_view_shown);
		if (found >= 0 && run_tabs[found].view != NULL && run_tabs[found].view->shown != NULL)
			run_tabs[found].view->shown(run_tabs[found].connection, &run_window, 0);
		run_view_shown = 0U;
	}
	leaving_picture = run_window.picture_active || run_window.view_active;
	run_window.picture_active = 0;
	run_window.view_active = 0;
	run_window.picture_event_count = 0U;
	run_window.view_drop_count = 0U;
	run_x11_keyboard_follow();

	/* The settings' tab takes the window's input; a grid's tab gets the text input back as its connection left it. */
	if (run_tabs[index].settings) {
		run_window.page_active = 1;
		terminal_page_shown(&run_window);
	} else if (run_window.page_active) {
		run_window.page_active = 0;
		run_text_state = RUN_TEXT_UNKNOWN;
	}

	/* A picture's or view's tab takes the window's input as it comes, and the keyboard when the window has it. */
	if (run_tabs[index].picture != NULL) {
		run_window.picture_active = 1;
		run_text_picture();
		if (run_window.focused)
			run_picture_focus(index, 1);
	} else if (run_tabs[index].view != NULL) {
		unsigned mode = 0U;
		int is_target = (run_tabs[index].connection->ops->mode(run_tabs[index].connection, &mode) == 0 &&
				 (mode & TERMINAL_MODE_TARGET_DISPLAY) != 0U);
		run_window.view_active = 1;
		if (is_target) {
			run_target_display_apply(1);
		} else {
			run_target_display_apply(0);
			run_text_picture();
		}
		if (run_tabs[index].view->shown != NULL) {
			run_tabs[index].view->shown(run_tabs[index].connection, &run_window, 1);
			run_view_shown = run_tabs[index].id;
		}
		if (run_window.focused)
			run_view_focus(index, 1);
	} else if (leaving_picture && !run_tabs[index].settings) {
		run_target_display_apply(0);
		run_text_state = RUN_TEXT_UNKNOWN;
	}
	run_secret_follow(run->connection);

	/* The last commit was typed in the tab before, so no deletion takes it back in this one. */
	run_window.last_commit[0] = '\0';

	/* Moving to another tab takes the question before closing away (the tab closes only if asked again). */
	if (run_window.close_open && run_window.close_tab != run_tabs[index].id)
		run_window.close_open = 0;

	/* The keys not yet sent belonged to the tab before; its grid is drawn, without the other tab's search. */
	run_window.input_length = 0;
	run_window.search_open = 0;
	run_window.search_found = 0;
	run_screen->changed = 1;
	printf("ZTERM TAB active id=%u\n", run_tabs[index].id);
	fflush(stdout);
}

/*
 * Closes a tab: its connection is hung up on (a shell's process is reaped
 * by the library), its grid freed, and a neighbour becomes active when it
 * was.  Returns 1 when it was the last
 * tab (the terminal ends), 0 otherwise.
 */
static int
run_tab_close(
	const struct terminal_run_options *options,
	struct run_state *run,
	unsigned index)
{
	struct run_tab *tab;
	uint32_t id;

	/* Only a tab that is there. */
	if (index >= run_tab_count)
		return run_tab_count == 0U;

	/* Its connection, hung up on and closed. */
	tab = &run_tabs[index];
	id = tab->id;
	if (tab->view != NULL && tab->view->shown != NULL && id == run_view_shown) {
		tab->view->shown(tab->connection, &run_window, 0);
		run_view_shown = 0U;
	}
	if (id == run_picture_focused)
		run_picture_focused = 0U;
	tab->connection->ops->close(tab->connection);
	tab->connection = NULL;

	/* Its grid. */
	free(tab->screen);

	/* The tabs after it move up. */
	run_tab_count--;
	memmove(&run_tabs[index], &run_tabs[index + 1U], (run_tab_count - index) * sizeof(run_tabs[0]));
	printf("ZTERM TAB closed run=%s id=%u count=%u\n", options->token, id, run_tab_count);
	fflush(stdout);

	/* The last tab: the terminal ends (no connection is active). */
	if (run_tab_count == 0U) {
		run_target_display_apply(0);
		run_screen = NULL;
		run->connection = NULL;
		return 1;
	}

	/* The tab now at its place (or the last one) is active when it was; otherwise the active one may have moved up. */
	if (index == run_active) {
		if (index >= run_tab_count)
			index = run_tab_count - 1U;
		run_tab_switch(run, index);
	} else if (index < run_active) {
		run_tab_switch(run, run_active - 1U);
	}

	/* Succeeded: tabs remain. */
	return 0;
}

/* Finds a tab by its ID; -1 when there is none. */
static int
run_tab_find(
	uint32_t id)
{
	unsigned index;

	/* Each tab. */
	for (index = 0; index < run_tab_count; index++) {
		/* The tab with the ID. */
		if (run_tabs[index].id == id)
			return (int)index;
	}

	/* None. */
	return -1;
}

/*
 * Carries out what the titlebar asked of the tabs: a new tab, one chosen,
 * one closed.  Returns 1 when the last tab closed, -1 when a shell could
 * not be started, 0 otherwise.
 */
static int
run_tab_requests(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	struct terminal_tab_request request;
	int taken;
	int found;
	int status;

	/* Each request in the order it came. */
	for (;;) {
		taken = terminal_tabs_take(&run_window, &request);
		if (taken == 0)
			break;

		/* A new tab. */
		status = 0;
		if (request.kind == TERMINAL_TAB_NEW)
			status = run_tab_new(options, run);
		if (status != 0)
			return -1;

		/* A tab chosen, or closed, that is still there. */
		found = run_tab_find(request.id);
		if (found < 0)
			continue;

		/* A tab chosen is shown. */
		if (request.kind == TERMINAL_TAB_ACTIVATE)
			run_tab_switch(run, (unsigned)found);

		/* A tab closed goes unless it asks to confirm first; the last one ends the run. */
		if (request.kind == TERMINAL_TAB_CLOSE) {
			if (!run_confirm_tab_close(options, run, (unsigned)found))
				continue;
			status = run_tab_close(options, run, (unsigned)found);
			if (status != 0)
				return 1;
		}
	}

	/* Succeeded: the tabs are as asked. */
	return 0;
}

/*
 * Shows the tabs in the titlebar (tabs.c sends only a change): each tab's
 * title is the one its shell set (OSC 0 or 2), else "Shell N".  The
 * window's title follows the active tab's.
 */
static void
run_tabs_show(
	const struct terminal_run_options *options)
{
	struct terminal_tab_view views[TERMINAL_TABS];
	const char *title;
	unsigned index;
	int same;
	char room[TYPED_LOG_ROOM];
	const char *said;

	/* Each tab's ID and title. */
	for (index = 0; index < run_tab_count; index++) {
		views[index].id = run_tabs[index].id;
		title = run_tabs[index].title;
		if (run_tabs[index].screen->title[0] != '\0')
			title = run_tabs[index].screen->title;
		run_title_copy(views[index].title, sizeof(views[index].title), title);
	}

	/* With the active one. */
	if (run_tab_count == 0U)
		return;
	terminal_tabs_show(&run_window, views, run_tab_count, run_tabs[run_active].id);

	/* The window's title: the active tab's, or the application's name in the user's language; only a change is sent. */
	title = kl_tr(options->title);
	if (run_tabs[run_active].screen->title[0] != '\0')
		title = run_tabs[run_active].screen->title;
	same = strcmp(title, run_window_title);
	if (same == 0)
		return;
	run_title_copy(run_window_title, sizeof(run_window_title), title);
	kl_window_set_title(run_window.kui, run_window_title);

	/* The log line the tests read: a title may name a command the person typed, so only its length unless asked for. */
	said = typed_log_text(room, run_window_title);
	printf("ZTERM TITLE tab=%u title=%s\n", run_tabs[run_active].id, said);
	fflush(stdout);
}

/* Copies a title as far as it fits, never cutting a UTF-8 character in two. */
static void
run_title_copy(
	char *to,
	size_t size,
	const char *from)
{
	size_t length;

	/* The bytes that fit, less a character's leading part the cut would leave. */
	length = strlen(from);
	if (length >= size) {
		length = size - 1U;
		while (length > 0U && ((unsigned char)from[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* Succeeded: the copy, ended. */
	memcpy(to, from, length);
	to[length] = '\0';
}

/* Pastes what was dropped on the window into the active shell, as a paste is. */
static void
run_drop_paste(void)
{
	size_t length;

	/* The dropped text (file names as quoted words). */
	length = terminal_clipboard_drop(&run_window, run_received, sizeof(run_received));

	/* As it is; the main loop writes it as the shell takes it. */
	run_paste_begin(run_received, length, 0);
}

/*
 * Starts writing a paste to the active connection: the text with its line
 * breaks turned into what Enter sends (lines nonzero) or as it is, between
 * ESC [ 200 ~ and ESC [ 201 ~ when the program asked for bracketed paste.
 * A bracketed paste leaves out the text's ESC bytes, so the text cannot end
 * the bracket before its end.
 */
static void
run_paste_begin(
	const char *text,
	size_t length,
	int lines)
{
	size_t index;
	size_t at;
	int bracketed;

	/* The opening bracket, when the program asked for it. */
	at = 0U;
	bracketed = 0;
	if (run_screen != NULL && run_screen->bracketed_paste)
		bracketed = 1;
	if (bracketed) {
		memcpy(run_paste, RUN_PASTE_START, sizeof(RUN_PASTE_START) - 1U);
		at = sizeof(RUN_PASTE_START) - 1U;
	}

	/* The text, a byte at a time (the buffer holds the largest text and both brackets). */
	for (index = 0U; index < length; index++) {
		/* An ESC in a bracketed paste is left out. */
		if (bracketed && text[index] == '\033')
			continue;

		/* A line break is what Enter sends; every other byte is itself. */
		if (lines && text[index] == '\n') {
			run_paste[at] = '\r';
		} else {
			run_paste[at] = text[index];
		}

		/* Moves past the byte written. */
		at++;
	}

	/* The closing bracket. */
	if (bracketed) {
		memcpy(run_paste + at, RUN_PASTE_END, sizeof(RUN_PASTE_END) - 1U);
		at += sizeof(RUN_PASTE_END) - 1U;
	}

	/* The main loop writes it from its start. */
	run_paste_length = at;
	run_paste_written = 0;

	/* What was committed last is no longer before the cursor. */
	run_window.last_commit[0] = '\0';
}

/* Takes the pointer's events: the left button selects, or drags the selected text out. */
static void
run_pointer(void)
{
	const struct terminal_pointer_event *event;
	unsigned index;

	/* Each event, oldest first. */
	for (index = 0U; index < run_window.pointer_event_count; index++) {
		event = &run_window.pointer_events[index];
		if (event->kind == TERMINAL_POINTER_MIDDLE)
			run_primary_paste();
		else if (event->kind == TERMINAL_POINTER_PRESS)
			run_pointer_press(event);
		else if (event->kind == TERMINAL_POINTER_HOLD)
			run_pointer_hold(event);
		else if (event->kind == TERMINAL_POINTER_MOTION)
			run_pointer_motion(event);
		else if (event->kind == TERMINAL_POINTER_LET_GO)
			run_pointer_let_go(event);
		else
			run_pointer_release(event);
	}

	/* Succeeded: all taken. */
	run_window.pointer_event_count = 0U;
}

/*
 * A press of the left button: inside the range it may start a drag; with
 * Shift it extends the selection to the cell; otherwise one click starts a
 * selection, two select a word, three a line, and a drag after two or
 * three clicks goes on by whole words or lines.
 */
static void
run_pointer_press(
	const struct terminal_pointer_event *event)
{
	unsigned column;
	unsigned long line;
	unsigned from;
	unsigned to;
	int again;
	int inside;
	int extend;

	/* The cell, and whether the press repeats the last click there. */
	run_cell(event->x, event->y, &column, &line);
	again = 0;
	if (run_clicks > 0U &&
	    event->time - run_click_time <= RUN_CLICK_MS &&
	    column == run_click_column &&
	    line == run_click_line)
		again = 1;
	run_click_time = event->time;
	run_click_column = column;
	run_click_line = line;

	/* The pointer is on the grid where it pressed: no edge scrolls yet. */
	run_pointer_x = event->x;
	run_pointer_y = event->y;
	run_edge = 0;

	/*
	 * Shift and a click extend the selection there from where the last
	 * one started (any earlier press set that place).
	 */
	extend = 0;
	if ((event->modifiers & TERMINAL_MODIFIER_SHIFT) != 0U && run_clicks > 0U)
		extend = 1;
	if (extend) {
		run_clicks = 1U;
		run_unit = 1U;
		run_unit_moved = 1;
		run_selecting = 1;
		run_range(run_anchor_column, run_anchor_line, column, line);
		return;
	}

	/*
	 * A press while a tap's click on the range waits: on the
	 * range it may drag it out (a tap-and-drag) or end a double tap;
	 * elsewhere the wait ends and the range goes as the tap meant.
	 */
	inside = terminal_screen_in_range(run_screen, column, line);
	if (run_tap_clear_at != 0U) {
		run_tap_clear_at = 0U;
		if (inside) {
			run_drag_armed = 1;
			run_tap_second = 1;
			run_press_x = event->x;
			run_press_y = event->y;
			run_press_serial = event->serial;
			run_clicks = 1U;
			return;
		}

		/* Elsewhere: the range goes. */
		run_range_clear();
	}

	/* A press inside the range, not a repeated click, may drag it out. */
	if (inside && !again) {
		run_drag_armed = 1;
		run_press_x = event->x;
		run_press_y = event->y;
		run_press_serial = event->serial;
		run_clicks = 1U;
		return;
	}

	/* A second press soon after a tap may be a tap-and-drag: decided by its first move. */
	run_tap_drag = 0;
	if (again &&
	    run_clicks == 1U &&
	    run_last_tap)
		run_tap_drag = 1;

	/* How many clicks, up to three (a fourth starts again at one). */
	if (again)
		run_clicks = run_clicks % 3U + 1U;
	else
		run_clicks = 1U;
	run_screen->selected = 0;
	run_screen->changed = 1;

	/* The held button selects by the clicks' unit until it is released. */
	run_selecting = 1;
	run_unit = run_clicks;
	run_unit_moved = 0;

	/* One: the selection starts here and follows the pointer. */
	if (run_clicks == 1U) {
		run_screen->range = 0;
		run_anchor_column = column;
		run_anchor_line = line;
		return;
	}

	/* Two or three: the word or the line under the pointer is the range, and a drag grows from it. */
	run_unit_bounds(run_unit, column, line, &from, &to);
	run_unit_from[0] = from;
	run_unit_from[1] = line;
	run_unit_to[0] = to;
	run_unit_to[1] = line;
	run_anchor_column = from;
	run_anchor_line = line;
	run_range(from, line, to, line);

	/* Said, and the primary selection. */
	if (run_clicks == 2U)
		run_selected_log("word");
	else
		run_selected_log("line");
}

/*
 * The second press of a finger's long press: a double click held.  The click
 * before it came at one time, as a touch pad's tap does, but no tap-and-drag is
 * meant: the drag after it grows by whole words.
 */
static void
run_pointer_hold(
	const struct terminal_pointer_event *event)
{
	/* The word under the finger, and its first move decides nothing. */
	run_pointer_press(event);
	run_tap_drag = 0;
}

/*
 * Gives the first and the last column of the unit a cell is in: the cell
 * itself (1), its word, or the one character that is not a word's (2), or
 * its whole line (3).
 */
static void
run_unit_bounds(
	unsigned unit,
	unsigned column,
	unsigned long line,
	unsigned *from,
	unsigned *to)
{
	int word;

	/* A cell is its own unit. */
	*from = column;
	*to = column;
	if (unit <= 1U)
		return;

	/* A line runs across the grid. */
	if (unit >= 3U) {
		*from = 0U;
		*to = run_screen->columns - 1U;
		return;
	}

	/* A word: its letters to the left. */
	word = run_word_character(column, line);
	while (word && *from > 0U) {
		word = run_word_character(*from - 1U, line);
		if (word)
			(*from)--;
	}

	/* And to its right. */
	word = run_word_character(column, line);
	while (word && *to + 1U < run_screen->columns) {
		word = run_word_character(*to + 1U, line);
		if (word)
			(*to)++;
	}
}

/*
 * Grows a word or line selection to the unit under the pointer: the range
 * keeps the word or line first chosen and runs to the far end of the
 * pointer's unit on whichever side it is.
 */
static void
run_unit_extend(
	unsigned column,
	unsigned long line)
{
	unsigned from;
	unsigned to;
	int before;

	/* The unit under the pointer. */
	run_unit_bounds(run_unit, column, line, &from, &to);

	/* The pointer's unit before the first chosen one runs the range backward, otherwise forward. */
	before = 0;
	if (line < run_unit_from[1])
		before = 1;
	else if (line == run_unit_from[1] && from < run_unit_from[0])
		before = 1;
	if (before) {
		run_range(from, line, run_unit_to[0], run_unit_to[1]);
	} else {
		run_range(run_unit_from[0], run_unit_from[1], to, line);
	}

	/* The range changed since the press. */
	run_unit_moved = 1;
}

/* A motion: it drags the range out once it moves far enough from a press inside it, or extends a selection. */
static void
run_pointer_motion(
	const struct terminal_pointer_event *event)
{
	char text[4096];
	size_t length;
	unsigned column;
	unsigned long line;
	int32_t dx;
	int32_t dy;
	int32_t top;
	int32_t bottom;
	int edge;

	/* A press inside the range, moved far enough: the range's text is dragged out. */
	if (run_drag_armed) {
		dx = event->x - run_press_x;
		dy = event->y - run_press_y;
		if (dx > -RUN_DRAG_DISTANCE &&
		    dx < RUN_DRAG_DISTANCE &&
		    dy > -RUN_DRAG_DISTANCE &&
		    dy < RUN_DRAG_DISTANCE)
			return;
		run_drag_armed = 0;
		length = terminal_screen_text(run_screen, text, sizeof(text));
		terminal_clipboard_drag(&run_window, text, length, run_press_serial);
		return;
	}

	/* A selection follows the pointer from where it started. */
	if (!run_selecting)
		return;
	run_pointer_x = event->x;
	run_pointer_y = event->y;

	/*
	 * A tap-and-drag that leaves its cell is a drag of characters from the
	 * tapped cell, not a double click's drag by words (a touch
	 * pad's tap then a finger moved, where a hand would press the pad).
	 */
	if (run_tap_drag) {
		run_cell(event->x, event->y, &column, &line);
		if (column != run_click_column || line != run_click_line) {
			run_tap_drag = 0;
			run_clicks = 1U;
			run_unit = 1U;
			run_anchor_column = run_click_column;
			run_anchor_line = run_click_line;
			run_screen->range = 0;
			run_screen->changed = 1;
		}
	}

	/*
	 * Past the grid's top the view scrolls back into the scrollback, past
	 * its bottom toward the live screen: a step at once, then one every
	 * RUN_EDGE_MS while the pointer stays there.
	 */
	top = (int32_t)run_font.padding;
	bottom = top + (int32_t)(run_screen->rows * run_font.cell_height);
	edge = 0;
	if (event->y < top)
		edge = 1;
	else if (event->y >= bottom)
		edge = -1;
	if (edge != 0 && edge != run_edge)
		run_edge_at = terminal_clock();
	run_edge = edge;

	/* The selection runs to the pointer's cell. */
	run_select_to_pointer();
}

/*
 * Extends the held selection to the cell nearest the pointer's last place:
 * by words or lines after a double or triple click, else a
 * cell at a time.
 */
static void
run_select_to_pointer(void)
{
	unsigned column;
	unsigned long line;

	/* The cell, on the lines the view shows now. */
	run_cell(run_pointer_x, run_pointer_y, &column, &line);

	/* After a double or triple click, by whole words or lines. */
	if (run_unit > 1U) {
		run_unit_extend(column, line);
		return;
	}

	/* A cell at a time; the pressed cell alone selects nothing yet. */
	if (column == run_anchor_column &&
	    line == run_anchor_line &&
	    !run_screen->range)
		return;
	run_range(run_anchor_column, run_anchor_line, column, line);
}

/*
 * Scrolls the view a step while a held selection's pointer is past the
 * grid's top or bottom, and runs the selection onto the line the edge
 * then shows.  The farther past the edge, the more lines a
 * step scrolls.
 */
static void
run_edge_scroll(
	uint64_t now)
{
	int32_t beyond;
	unsigned lines;
	int moved;

	/* Only a held selection with the pointer past an edge, once its step is due. */
	if (!run_selecting || run_edge == 0)
		return;
	if (now < run_edge_at)
		return;

	/* How far past the edge, in pixels (at least one). */
	if (run_edge > 0) {
		beyond = (int32_t)run_font.padding - run_pointer_y;
	} else {
		beyond = run_pointer_y - (int32_t)run_font.padding - (int32_t)(run_screen->rows * run_font.cell_height) + 1;
	}

	/* A pointer that has just come back counts as one pixel past. */
	if (beyond < 1)
		beyond = 1;

	/* A line for each cell's height past the edge, up to a limit. */
	lines = 1U + (unsigned)(beyond - 1) / run_font.cell_height;
	if (lines > RUN_EDGE_LINES)
		lines = RUN_EDGE_LINES;

	/* The step, and when the next is due; at the scrollback's end or on the live screen nothing moves. */
	run_edge_at = now + RUN_EDGE_MS;
	moved = terminal_screen_scroll_view(run_screen, run_edge * (int)lines);
	if (!moved)
		return;

	/* The selection reaches the line now at the edge. */
	run_select_to_pointer();
	run_view_log("edge");
}

/* Scrolls the view as the wheel's notches and Shift+Page Up or Down asked. */
static void
run_scroll(void)
{
	unsigned page;
	int lines;
	int moved;

	/* Nothing asked, nothing to scroll. */
	if (run_window.scroll_notches == 0 && run_window.scroll_pages == 0)
		return;

	/* A few lines a notch; a page is the grid's rows less one, which stays in sight. */
	page = run_screen->rows - 1U;
	if (page == 0U)
		page = 1U;
	lines = run_window.scroll_notches * RUN_WHEEL_LINES + run_window.scroll_pages * (int)page;
	run_window.scroll_notches = 0;
	run_window.scroll_pages = 0;

	/* The view moves within the scrollback. */
	moved = terminal_screen_scroll_view(run_screen, lines);
	if (!moved)
		return;

	/* A held selection runs onto the lines now under the pointer. */
	if (run_selecting)
		run_select_to_pointer();

	/* Said, for the tests. */
	run_view_log("scroll");
}

/* A release: a press inside the range that did not drag clears it (a click); a selection ends. */
static void
run_pointer_release(
	const struct terminal_pointer_event *event)
{
	/* The edge stops scrolling with the button's release. */
	run_edge = 0;

	/* A release at the press's own time ends a touch pad's tap; a held press is a hand's. */
	run_last_tap = 0;
	if (event->time == run_click_time)
		run_last_tap = 1;
	run_tap_drag = 0;

	/*
	 * A click inside the range clears it, and a Shift click later extends
	 * from there.  A touch pad's tap waits first for the tap-and-drag that
	 * may follow; the second tap of a double tap on the range
	 * selects the word, as a double click does.
	 */
	if (run_drag_armed) {
		run_drag_armed = 0;
		if (run_tap_second) {
			run_tap_second = 0;
			run_select_word(run_click_column, run_click_line);
			return;
		}

		/* A tap's click waits for its drag. */
		if (run_last_tap) {
			run_tap_clear_at = terminal_clock() + RUN_TAP_DRAG_MS;
			return;
		}

		/* A hand's click clears it now. */
		run_range_clear();
		return;
	}

	/* A selection made by the pointer's move. */
	if (!run_selecting)
		return;
	run_selecting = 0;

	/* A word or line selection says so only when the drag grew it (the press said the first one). */
	if (run_unit == 2U) {
		if (run_unit_moved)
			run_selected_log("words");
		return;
	}

	/* The same for lines. */
	if (run_unit == 3U) {
		if (run_unit_moved)
			run_selected_log("lines");
		return;
	}

	/* A cell selection, dragged or extended with Shift. */
	if (run_screen->range)
		run_selected_log("drag");
}

/*
 * The held button is given up without its release's click: a selection
 * being made ends where it is, and a press waiting to drag the range leaves
 * the range as it is.
 */
static void
run_pointer_let_go(
	const struct terminal_pointer_event *event)
{
	/* A press waiting on the range: nothing is dragged and nothing cleared. */
	if (run_drag_armed) {
		run_drag_armed = 0;
		run_tap_second = 0;
		return;
	}

	/* A selection being made ends as its release ends it. */
	if (run_selecting)
		run_pointer_release(event);
}

/* Clears the range a tap on it left waiting, once no tap-and-drag came in time. */
static void
run_tap_expire(
	uint64_t now)
{
	/* Nothing waits, or not yet. */
	if (run_tap_clear_at == 0U || now < run_tap_clear_at)
		return;

	/* Succeeded: the tap's click clears the range as a click does. */
	run_tap_clear_at = 0U;
	run_range_clear();
}

/* Clears the range as a click inside it does: a Shift click later extends from the clicked cell. */
static void
run_range_clear(void)
{
	/* No range; the anchor at the click. */
	run_screen->range = 0;
	run_screen->changed = 1;
	run_anchor_column = run_click_column;
	run_anchor_line = run_click_line;
}

/* Selects the word under a cell, as a double click does (the second tap of a double tap on the range). */
static void
run_select_word(
	unsigned column,
	unsigned long line)
{
	unsigned from;
	unsigned to;

	/* The word's bounds, the range on them, a drag after it by words. */
	run_clicks = 2U;
	run_unit = 2U;
	run_unit_moved = 0;
	run_unit_bounds(run_unit, column, line, &from, &to);
	run_unit_from[0] = from;
	run_unit_from[1] = line;
	run_unit_to[0] = to;
	run_unit_to[1] = line;
	run_anchor_column = from;
	run_anchor_line = line;
	run_range(from, line, to, line);

	/* Said, and the primary selection. */
	run_selected_log("word");
}

/*
 * Gives the cell under a point of the surface, the nearest one for a point
 * outside the grid: its column, and the line the view shows on its row.
 */
static void
run_cell(
	int32_t x,
	int32_t y,
	unsigned *column,
	unsigned long *line)
{
	unsigned row;

	/* From the grid's padded top left, with the text moved by the view's offset within a line, a cell's size at a time. */
	x -= (int32_t)run_font.padding;
	y -= (int32_t)run_font.padding + run_screen->view_offset;
	if (x < 0)
		x = 0;
	if (y < 0)
		y = 0;
	*column = (unsigned)x / run_font.cell_width;
	row = (unsigned)y / run_font.cell_height;

	/* The nearest cell inside the grid. */
	if (*column >= run_screen->columns)
		*column = run_screen->columns - 1U;
	if (row >= run_screen->rows)
		row = run_screen->rows - 1U;

	/* Succeeded: the line on that row, in the scrollback when the view is back. */
	*line = terminal_screen_view_line(run_screen, row);
}

/* Selects the cells from one to another, in whichever order they come. */
static void
run_range(
	unsigned from_column,
	unsigned long from_line,
	unsigned to_column,
	unsigned long to_line)
{
	unsigned long first[2];
	unsigned long last[2];
	int later;

	/* The first in reading order first. */
	later = 0;
	if (from_line > to_line)
		later = 1;
	else if (from_line == to_line && from_column > to_column)
		later = 1;
	if (later) {
		first[0] = to_column;
		first[1] = to_line;
		last[0] = from_column;
		last[1] = from_line;
	} else {
		first[0] = from_column;
		first[1] = from_line;
		last[0] = to_column;
		last[1] = to_line;
	}

	/* The same range as shown (the pointer moved within a cell): nothing to draw anew. */
	if (run_screen->range &&
	    run_screen->range_from[0] == first[0] &&
	    run_screen->range_from[1] == first[1] &&
	    run_screen->range_to[0] == last[0] &&
	    run_screen->range_to[1] == last[1])
		return;

	/* Succeeded: drawn anew. */
	run_screen->range_from[0] = first[0];
	run_screen->range_from[1] = first[1];
	run_screen->range_to[0] = last[0];
	run_screen->range_to[1] = last[1];
	run_screen->range = 1;
	run_screen->changed = 1;
}

/* Tells whether a cell's character belongs to a word (not a space nor one of the characters that part words in a shell). */
static int
run_word_character(
	unsigned column,
	unsigned long line)
{
	const struct terminal_cell *cell;
	uint32_t codepoint;
	const char *found;

	/* A line no longer kept has no words. */
	cell = terminal_screen_line_cell(run_screen, column, line);
	if (cell == NULL)
		return 0;

	/* A blank or a space parts words, unless combining characters are drawn over it. */
	codepoint = cell->codepoint;
	if (codepoint == 0U ||
	    codepoint == ' ' ||
	    codepoint == '\t') {
		if (cell->marks == 0U)
			return 0;
		return 1;
	}

	/* Any other character but the shell's punctuation is a word's. */
	if (codepoint >= 0x80U)
		return 1;
	found = strchr("\"'`()[]{}<>|;&,", (int)codepoint);
	if (found != NULL)
		return 0;

	/* Succeeded: a word's. */
	return 1;
}

/* Logs what the pointer selected: how, where (column, line) and how many bytes of text. */
static void
run_selected_log(
	const char *how)
{
	size_t length;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;
	int shown;

	/* The range's text, whole (as long as the buffer holds), into what the primary selection sends. */
	length = terminal_screen_text(run_screen, run_primary, sizeof(run_primary));
	said_length = typed_log_bytes(length_room, length);

	/* Where it ends tells its length too, so the end is said only with the length. */
	shown = typed_log_shown();
	if (shown)
		printf("ZTERM SELECT how=%s from=%lu,%lu to=%lu,%lu%s\n", how, run_screen->range_from[0], run_screen->range_from[1], run_screen->range_to[0], run_screen->range_to[1], said_length);
	else
		printf("ZTERM SELECT how=%s from=%lu,%lu\n", how, run_screen->range_from[0], run_screen->range_from[1]);
	fflush(stdout);

	/* The selected text is the primary selection. */
	terminal_primary_set(&run_window, run_primary, length);

	/* And the clipboard's, when the run copies a selection at once. */
	if (run_copy_on_select)
		run_copy();
}

/*
 * Logs where the view is: how it moved, how many lines back from the live
 * screen it is, how many lines the scrollback keeps and how many have
 * ever scrolled off.
 */
static void
run_view_log(
	const char *how)
{
	/* One line, for the tests. */
	printf("ZTERM VIEW how=%s back=%u history=%u scrolled=%lu\n", how, run_screen->view, run_screen->history_count, run_screen->scrolled);
	fflush(stdout);
}

/*
 * Runs the fingers for one round: gives them the screen's
 * view, takes their events, sets the view they moved to, and queues the
 * pointer's presses, releases and motions they made for run_pointer.  A
 * long press's hold is a press held on the selection (which a
 * drag then takes out), elsewhere a double click held (the word under the
 * finger, grown by words); a finger lifted from a hold without having moved
 * opens the context menu.
 */
static void
run_touch_round(void)
{
	struct terminal_touch_pointer made;
	unsigned kinds[3];
	unsigned kind_count;
	unsigned kind;
	unsigned index;
	unsigned column;
	unsigned long line;
	unsigned view;
	int offset;
	int moved;
	int taken;
	int inside;
	int cancelled;

	/* The screen's view, and the fingers' events (whether one is a cancel: what it ends opens no menu). */
	run_touch.scale = run_window.scale;
	terminal_touch_layout(&run_touch, run_screen, run_font.cell_height, run_screen->history_count,
			      run_screen->rows * run_font.cell_height, run_screen->view, run_screen->view_offset);
	cancelled = 0;
	for (index = 0U; index < run_window.touch_count; index++) {
		if (run_window.touches[index].type == TERMINAL_TOUCH_CANCEL)
			cancelled = 1;
		terminal_touch_event(&run_touch, &run_window.touches[index]);
	}
	run_window.touch_count = 0U;

	/* Time moves on for them; a new view is shown. */
	run_touch_due = terminal_touch_tick(&run_touch, terminal_touch_clock());
	moved = terminal_touch_view(&run_touch, &view, &offset);
	if (moved) {
		run_screen->view = view;
		run_screen->view_offset = offset;
		run_screen->changed = 1;
	}

	/* The pointer's events they made, after the pointer's own. */
	for (;;) {
		taken = terminal_touch_take_pointer(&run_touch, &made);
		if (!taken)
			break;

		/* A hold is a press on the selection, or a double click held elsewhere; the rest are what they say. */
		kinds[0] = made.kind;
		kind_count = 1U;
		if (made.kind == TERMINAL_TOUCH_HOLD) {
			run_cell(made.x, made.y, &column, &line);
			inside = terminal_screen_in_range(run_screen, column, line);
			kinds[0] = TERMINAL_POINTER_PRESS;
			if (!inside) {
				kinds[1] = TERMINAL_POINTER_RELEASE;
				kinds[2] = TERMINAL_POINTER_HOLD;
				kind_count = 3U;
			}

			/* A lift that has not moved from here opens the context menu. */
			run_hold_still = 1;
			run_hold_x = made.x;
			run_hold_y = made.y;
			run_hold_column = column;
			run_hold_line = line;

			/* Records which held selection supplied the pointer press. */
			printf("ZTERM TOUCH hold on-selection=%d\n", inside);
			fflush(stdout);
		}

		/* A tap's press is no hold: its release is its own. */
		if (made.kind == TERMINAL_TOUCH_PRESS)
			run_hold_still = 0;

		/* A finger that left the held cell, or went far enough to drag, is not still. */
		run_cell(made.x, made.y, &column, &line);
		if (column != run_hold_column ||
		    line != run_hold_line ||
		    made.x - run_hold_x >= RUN_DRAG_DISTANCE ||
		    run_hold_x - made.x >= RUN_DRAG_DISTANCE ||
		    made.y - run_hold_y >= RUN_DRAG_DISTANCE ||
		    run_hold_y - made.y >= RUN_DRAG_DISTANCE)
			run_hold_still = 0;

		/*
		 * The still finger's lift opens the context menu, and what is
		 * selected stays (a cancelled finger opens none).
		 */
		if (made.kind == TERMINAL_TOUCH_RELEASE && run_hold_still) {
			run_hold_still = 0;
			kinds[0] = TERMINAL_POINTER_LET_GO;
			if (!cancelled)
				terminal_menu_context(&run_window, made.x, made.y);
		}

		/* Each, queued (a full queue drops it). */
		for (kind = 0U; kind < kind_count; kind++)
			run_touch_queue(kinds[kind], &made);
	}
}

/* Queues a pointer event the fingers made, at their place and time (a full queue drops it). */
static void
run_touch_queue(
	unsigned kind,
	const struct terminal_touch_pointer *made)
{
	struct terminal_pointer_event *event;

	/* Room for it. */
	if (run_window.pointer_event_count >= TERMINAL_POINTER_EVENTS)
		return;

	/* The event, after the others. */
	event = &run_window.pointer_events[run_window.pointer_event_count];
	run_window.pointer_event_count++;
	event->kind = kind;
	event->x = made->x;
	event->y = made->y;
	event->time = made->time;
	event->serial = made->serial;
	event->modifiers = run_window.modifiers;
}

/*
 * Tells the input method where the cursor's cell is on the window (surface
 * pixels), or the search bar's caret while it is open, so that its
 * candidate list opens beside the text being composed; libkeiland sends only a change.
 */
static void
run_text_cursor(void)
{
	unsigned column;
	int x;
	int y;

	/* The cursor's cell, on the rows the view shows (a view scrolled back moves it down). */
	x = (int)run_font.padding + (int)(run_screen->cursor_column * run_font.cell_width);
	y = (int)run_font.padding + (int)((run_screen->cursor_row + run_screen->view) * run_font.cell_height) + run_screen->view_offset;

	/* While the search bar is open: its caret's cell on the last row, where the composed text shows. */
	if (run_window.search_open && run_screen->rows != 0U) {
		column = terminal_search_bar_column(run_window.search_query, run_window.search_length, run_screen->ambiguous_wide);
		x = (int)run_font.padding + (int)(column * run_font.cell_width);
		y = (int)run_font.padding + (int)((run_screen->rows - 1U) * run_font.cell_height);
	}

	/* While a part of the composed text is converted: that part's first cell, kept on the grid. */
	column = run_preedit_cells();
	x += (int)(column * run_font.cell_width);
	if (run_screen->columns != 0U && x > (int)run_font.padding + (int)((run_screen->columns - 1U) * run_font.cell_width))
		x = (int)run_font.padding + (int)((run_screen->columns - 1U) * run_font.cell_width);

	/* The cell's rectangle. */
	kl_window_text_cursor(run_window.kui, x, y, (int)run_font.cell_width, (int)run_font.cell_height);
}

/* Counts the cells of the composed text before the part being converted (none while no part is). */
static unsigned
run_preedit_cells(void)
{
	struct ka_compose_range range;
	uint32_t codepoint;
	size_t count;
	size_t next;
	size_t at;
	unsigned cells;
	int wide;

	/* The part being converted, if any. */
	ka_compose_range_of(run_window.preedit, strlen(run_window.preedit), run_window.preedit_begin, run_window.preedit_end, &range);
	if (!range.focused)
		return 0U;

	/* Each character before it, one at a time. */
	cells = 0U;
	for (at = 0U; at < range.begin; at = next) {
		next = at + 1U;
		while (next < range.begin && ((unsigned char)run_window.preedit[next] & 0xc0U) == 0x80U)
			next++;

		/* One that only combines with another takes no cell. */
		count = terminal_search_decode(run_window.preedit + at, next - at, &codepoint, 1U);
		if (count == 0U)
			continue;

		/* A wide one takes two. */
		cells++;
		wide = terminal_width_wide(codepoint, run_screen->ambiguous_wide);
		if (wide)
			cells++;
	}

	/* Reports the cells. */
	return cells;
}

/*
 * Gives the pixels a font size is drawn at on the screen: the size, at 96
 * dots an inch, times the screen's scale in 96ths (the same size at the
 * scale of 96).
 */
static unsigned
run_font_pixels(
	const struct run_state *run,
	unsigned pixels)
{
	unsigned drawn;

	/* The size at the screen's scale, rounded to the nearest pixel. */
	drawn = (pixels * run->scale + 48U) / 96U;

	/* Reports the size drawn at. */
	return drawn;
}

/*
 * Gives the space between the window's edge and the grid in the screen's
 * pixels: TERMINAL_PADDING at the screen's scale in 96ths, rounded.
 */
static unsigned
run_padding(
	const struct run_state *run)
{
	unsigned padding;

	/* The padding at the scale, rounded to the nearest pixel. */
	padding = (TERMINAL_PADDING * run->scale + 48U) / 96U;

	/* Reports the padding. */
	return padding;
}

/*
 * Gives a length of the screen's pixels at 100 % (a window's options'
 * width and height): the pixels over the scale in 96ths, rounded up so
 * that the grid fits.
 */
static uint32_t
run_window_units(
	const struct run_state *run,
	unsigned pixels)
{
	uint32_t units;

	/* The pixels at 100 %, none lost. */
	units = (uint32_t)(((uint64_t)pixels * KL_SCALE_BASE + run->scale - 1U) / run->scale);

	/* Reports the length at 100 %. */
	return units;
}

/*
 * Opens the settings' tab (Shell > Settings), or chooses it when it is
 * open; chosen again on it, the item goes back to the tab it came from.
 * A program without the settings, or a full window, has none.  Returns 0,
 * or -1 with errno set when memory runs out.
 */
static int
run_tab_settings(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	int found;
	int status;

	/* A program without the settings has no such tab. */
	if (options->page == NULL)
		return 0;

	/* On the settings' tab, the tab it came from, when it is still there. */
	if (run_tabs[run_active].settings) {
		found = run_tab_find(run_page_from);
		if (found >= 0)
			run_tab_switch(run, (unsigned)found);
		return 0;
	}

	/* The settings' tab, from the active one. */
	status = run_tab_settings_open(options, run, run_active);
	if (status < 0)
		return -1;

	/* Succeeded: the settings' tab is the active one, when there is room for it. */
	return 0;
}

/*
 * Makes the settings' tab the active one, from a tab (the one Shell >
 * Settings goes back to): the open one is chosen, or a new one is made at
 * the end.  A program without the settings, or a full window, has none.
 * Returns 0, or -1 with errno set when memory runs out.
 */
static int
run_tab_settings_open(
	const struct terminal_run_options *options,
	struct run_state *run,
	unsigned from)
{
	struct run_tab *tab;
	struct terminal_screen *screen;
	unsigned index;
	int error;

	/* A program without the settings has no such tab. */
	if (options->page == NULL)
		return 0;

	/* The settings' tab that is open is chosen. */
	for (index = 0U; index < run_tab_count; index++) {
		if (run_tabs[index].settings) {
			run_page_from = run_tabs[from].id;
			run_tab_switch(run, index);
			return 0;
		}
	}

	/* A full window has no new tab. */
	if (run_tab_count == TERMINAL_TABS)
		return 0;

	/* The page, made the first time; without memory for it there is no tab. */
	error = terminal_page_open(options->page, options->page_font, options->page_fallback);
	if (error != 0) {
		printf("ZTERM SETTINGS none error=%d\n", error);
		fflush(stdout);
		return 0;
	}

	/* The tab's grid, which is never shown (every tab has one). */
	screen = malloc(sizeof(*screen));
	if (screen == NULL) {
		errno = ENOMEM;
		return -1;
	}

	/* An empty grid of the window's size. */
	terminal_screen_init(screen, run->columns, run->rows);

	/* The tab, at the end, with its ID; the tab it came from is kept. */
	tab = &run_tabs[run_tab_count];
	memset(tab, 0, sizeof(*tab));
	tab->screen = screen;
	tab->connection = &run_page_connection;
	tab->id = run_tab_next;
	tab->settings = 1;
	run_title_copy(tab->title, sizeof(tab->title), RUN_SETTINGS_TITLE);
	run_page_from = run_tabs[from].id;
	run_tab_next++;
	run_tab_count++;

	/* Succeeded: it is the active one. */
	run_tab_switch(run, run_tab_count - 1U);
	printf("ZTERM TAB new run=%s id=%u count=%u settings=1\n", options->token, tab->id, run_tab_count);
	fflush(stdout);
	return 0;
}

/*
 * Draws the settings' page and shows it, when an input or something that
 * moves asks for a frame and the window can take one; a frame that only
 * lit another widget is drawn and shown by its parts.  Returns 0, or -1
 * when the drawing failed.
 */
static int
run_page_frame(
	struct run_state *run)
{
	struct terminal_page_parts parts;
	struct terminal_page_state state;
	const uint32_t *pixels;
	uint64_t drawn_us;
	uint64_t shown_us;
	uint64_t started;
	unsigned wants;
	int moving;
	int asked;
	int wait;
	int status;
	int error;

	/* Nothing asks for a frame. */
	moving = terminal_page_moving();
	if (!moving)
		return 0;

	/* The window has not taken the last frame yet: the page waits for it. */
	wait = terminal_window_frame_wait(&run_window, terminal_clock());
	if (wait != 0)
		return 0;

	/* What the page shows of the run. */
	memset(&state, 0, sizeof(state));
	state.pixels = run->pixels;
	state.theme = run->theme;
	state.ambiguous_wide = run->ambiguous_wide;
	state.copy_on_select = run_copy_on_select;
	state.scale = run->scale;

	/* The page's frame, at the drawing's size (why it was asked for, and its time, for the measurement). */
	wants = terminal_page_wants();
	started = terminal_perf_now_us();
	status = terminal_page_draw(&run_window, &state, run->width, run->height, &pixels, &parts);
	if (status != 0) {
		run->operation = "terminal_page_draw";
		errno = status;
		return -1;
	}
	drawn_us = terminal_perf_now_us();

	/* Another widget lit that changed nothing on the frame: nothing to show. */
	if (pixels == NULL) {
		run_page_perf(wants, NULL, 0, (uint64_t)run->width * run->height, drawn_us - started, 0U);
		return 0;
	}

	/* Shown in the grid's place, whole or by its parts, with the frame callback asked for it. */
	asked = terminal_window_frame_ask(&run_window, terminal_clock());
	status = terminal_display_page(run_display, pixels, run->width, run->height, parts.rect, parts.count);
	run->operation = terminal_display_operation(run_display, &run->result);
	error = 0;
	if (status != 0)
		error = EIO;
	terminal_window_frame_shown(&run_window, asked, error);
	shown_us = terminal_perf_now_us();
	run_page_perf(wants, &parts, status, (uint64_t)run->width * run->height, drawn_us - started, shown_us - drawn_us);

	/* The window's buffers are all still with the compositor: draw again when one returns. */
	if (status == EBUSY) {
		run->present_busy = 1;
		terminal_page_shown(&run_window);
		return 0;
	}

	/* A drawing out of date is remade, and the page drawn again. */
	if (status == EAGAIN) {
		run->present_busy = 0;
		run_window.resized = 1;
		terminal_page_shown(&run_window);
		return 0;
	}

	/* Any other failure ends the terminal. */
	if (status != 0)
		return -1;

	/* Succeeded: the page is on the window. */
	run->present_busy = 0;
	return 0;
}

/*
 * Sums a frame of the settings' page for the ZTERM PAGE line (only while
 * the measurement is on, TERMINAL_PERF=1) and writes the line every
 * RUN_PAGE_PERF_MS while the page draws: the frames, why they were asked
 * for (dirty: an input or an action, moving: something moving by itself,
 * lit: another widget lit), how many were shown whole, by parts, or not
 * at all (a lighting that changed nothing), how many the window refused
 * (busy, stale), the share of the frame's pixels shown, and the mean and
 * longest milliseconds of the drawing and of the showing.
 */
static void
run_page_perf(
	unsigned wants,
	const struct terminal_page_parts *parts,
	int status,
	uint64_t frame_pixels,
	uint64_t draw_us,
	uint64_t show_us)
{
	struct run_page_sums *sums;
	double shown;
	uint64_t now;
	unsigned index;
	int on;

	/* Only for a measurement. */
	on = terminal_perf_on();
	if (!on)
		return;

	/* Why it was asked for. */
	sums = &run_page_sums;
	sums->frames++;
	if ((wants & TERMINAL_PAGE_WANTS_DIRTY) != 0U)
		sums->dirty++;
	if ((wants & TERMINAL_PAGE_WANTS_MOVING) != 0U)
		sums->moving++;
	if ((wants & TERMINAL_PAGE_WANTS_LIT) != 0U)
		sums->lit++;

	/* What was shown of the frame, as a share of its pixels. */
	if (parts == NULL) {
		sums->none++;
	} else if (parts->count == 0U) {
		sums->whole++;
		sums->area += 1.0;
	} else {
		sums->parts++;
		shown = 0.0;
		for (index = 0U; index < parts->count; index++)
			shown += (double)parts->rect[index].width * (double)parts->rect[index].height;
		if (frame_pixels != 0U)
			sums->area += shown / (double)frame_pixels;
	}
	if (status != 0)
		sums->refused++;

	/* The times. */
	sums->draw_total += draw_us;
	if (draw_us > sums->draw_most)
		sums->draw_most = draw_us;
	sums->show_total += show_us;
	if (show_us > sums->show_most)
		sums->show_most = show_us;

	/* The line, every RUN_PAGE_PERF_MS. */
	now = terminal_perf_now_us();
	if (sums->since == 0U)
		sums->since = now;
	if (now - sums->since < (uint64_t)RUN_PAGE_PERF_MS * 1000U)
		return;
	printf("ZTERM PAGE frames=%u dirty=%u moving=%u lit=%u whole=%u parts=%u none=%u refused=%u area=%.3f draw=%.2f/%.2f show=%.2f/%.2f\n",
	       sums->frames, sums->dirty, sums->moving, sums->lit, sums->whole, sums->parts, sums->none, sums->refused, sums->area,
	       (double)sums->draw_total / 1000.0 / (double)sums->frames, (double)sums->draw_most / 1000.0,
	       (double)sums->show_total / 1000.0 / (double)sums->frames, (double)sums->show_most / 1000.0);
	fflush(stdout);

	/* The sums start again. */
	memset(sums, 0, sizeof(*sums));
	sums->since = now;
}

/* Copies the settings' page's selection (or the text it set aside) to the clipboard. */
static void
run_page_copy(void)
{
	size_t length;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;

	/* The page's text, the terminal's clipboard from now on; no text leaves the clipboard as it is, but an empty text the page set aside empties it. */
	length = terminal_page_copy_text(run_clipboard, sizeof(run_clipboard));
	if (length == 0U && !terminal_page_copy_emptied())
		return;
	run_clipboard_length = length;
	said_length = typed_log_bytes(length_room, run_clipboard_length);
	printf("ZTERM COPY%s\n", said_length);
	fflush(stdout);

	/* It is the selection other clients paste. */
	terminal_clipboard_set(&run_window, run_clipboard, run_clipboard_length);
}

/* Pastes the clipboard's text into the settings' page's field. */
static void
run_page_paste(void)
{
	int own;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;

	/* Another client's selection is received first (the terminal's own copy is already here). */
	own = terminal_clipboard_own(&run_window);
	if (!own)
		run_clipboard_length = terminal_clipboard_receive(&run_window, run_clipboard, sizeof(run_clipboard));

	/* Into the field with the keyboard. */
	terminal_page_paste(run_clipboard, run_clipboard_length);
	said_length = typed_log_bytes(length_room, run_clipboard_length);
	printf("ZTERM PASTE settings%s\n", said_length);
	fflush(stdout);
}

/*
 * Turns copy-on-select over (Settings > Behavior): a selection is copied
 * to the clipboard as well from now on, or not, and the settings keep it
 * for the next run.
 */
static void
run_copy_on_select_switch(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	int error;

	/* The other setting. */
	if (run_copy_on_select)
		run_copy_on_select = 0;
	else
		run_copy_on_select = 1;

	/* Kept; a failed write leaves this run changed and is reported. */
	error = run_save_settings(run);

	/* The log line the tests read. */
	printf("ZTERM COPY-ON-SELECT run=%s on=%d saved=%d\n", options->token, run_copy_on_select, error);
	fflush(stdout);
}

/*
 * Updates whether the soft keyboard is suppressed for the currently active tab.
 */
static void
run_x11_keyboard_follow(void)
{
	int suppress;

	suppress = (run_target_display ||
		    (run_hide_x11_keyboard &&
		     run_tab_count > 0U &&
		     run_tabs[run_active].picture != NULL &&
		     run_tabs[run_active].picture->is_x11));
	kl_window_suppress_keyboard(run_window.kui, suppress);
}

/*
 * Toggles View > Hide keyboard for X11 tabs, saves it, and applies it to the active tab.
 */
static void
run_hide_x11_keyboard_switch(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	int error;

	(void)options;
	run_hide_x11_keyboard = !run_hide_x11_keyboard;
	error = run_save_settings(run);
	(void)error;
	run_x11_keyboard_follow();
}

/* Reads nothing: the settings' tab's connection has no other end. */
static size_t
run_page_read(
	struct terminal_connection *connection,
	unsigned char *buffer,
	size_t size)
{
	(void)connection;
	(void)buffer;
	(void)size;

	/* Reports nothing to read. */
	return 0U;
}

/* Takes every byte and sends it nowhere. */
static int
run_page_write(
	struct terminal_connection *connection,
	const unsigned char *bytes,
	size_t size,
	size_t *written)
{
	(void)connection;
	(void)bytes;

	/* Succeeded: all taken. */
	*written = size;
	return 0;
}

/* Hears the grid's size, which nothing needs. */
static int
run_page_resize(
	struct terminal_connection *connection,
	unsigned columns,
	unsigned rows,
	unsigned width,
	unsigned height)
{
	(void)connection;
	(void)columns;
	(void)rows;
	(void)width;
	(void)height;

	/* Succeeded: nothing to tell. */
	return 0;
}

/* Cannot tell the input's modes: there is no other end. */
static int
run_page_mode(
	const struct terminal_connection *connection,
	unsigned *mode)
{
	(void)connection;
	(void)mode;

	/* Reports that it cannot tell. */
	return ENOTSUP;
}

/* No application's event is the settings' tab's. */
static unsigned
run_page_event(
	struct terminal_connection *connection,
	const struct kl_app_event *event)
{
	(void)connection;
	(void)event;

	/* Reports none of its own. */
	return 0U;
}

/* Has nothing waiting. */
static unsigned
run_page_pending(
	const struct terminal_connection *connection)
{
	(void)connection;

	/* Reports nothing. */
	return 0U;
}

/* Hangs up on nothing: the connection is the run's and holds nothing. */
static void
run_page_close(
	struct terminal_connection *connection)
{
	(void)connection;
}

/*
 * Opens a tab for each picture a connection told it has (its
 * TERMINAL_READY_TAB of this round), each made the active one; a full
 * window refuses the rest, which the other end then shows another way.
 * Returns 0, or -1 with errno set when memory runs out.
 */
static int
run_tabs_take(
	const struct terminal_run_options *options,
	struct run_state *run,
	const unsigned *ready,
	const uint32_t *told)
{
	struct terminal_connection *connection;
	struct terminal_connection *opened;
	unsigned count;
	unsigned index;
	int status;

	/* The tabs there were at the round's wait (a tab opened here moves none of them). */
	count = run_tab_count;
	for (index = 0U; index < count && index < TERMINAL_TABS; index++) {
		/* A connection told that it has new tabs, of the tab told. */
		if ((ready[index] & TERMINAL_READY_TAB) == 0U || run_tabs[index].id != told[index])
			continue;
		connection = run_tabs[index].connection;
		if (connection->ops->take == NULL)
			continue;

		/* Each new tab's connection it has. */
		for (;;) {
			opened = connection->ops->take(connection);
			if (opened == NULL)
				break;
			if (opened->ops->view != NULL)
				status = run_tab_view_open(options, run, opened);
			else if (opened->ops->picture != NULL)
				status = run_tab_picture_open(options, run, opened);
			else
				status = run_tab_connection_open(options, run, opened, NULL);
			if (status != 0)
				return -1;
		}
	}

	/* Succeeded: every new tab is open, or refused. */
	return 0;
}

/*
 * Opens a picture's tab for a connection at the end and makes it the
 * active one; a full window, or a connection that is not a picture's,
 * has no tab (it is refused and closed).  Returns 0, or -1 with errno
 * set when memory runs out (the connection is then closed).
 */
static int
run_tab_picture_open(
	const struct terminal_run_options *options,
	struct run_state *run,
	struct terminal_connection *connection)
{
	const struct terminal_picture_ops *picture;
	struct terminal_screen *screen;
	struct run_tab *tab;

	/* A full window, or a connection the run cannot show: the other end keeps it another way. */
	picture = connection->ops->picture;
	if (picture == NULL || run_tab_count == TERMINAL_TABS) {
		if (picture != NULL)
			picture->refuse(connection);
		connection->ops->close(connection);
		printf("ZTERM TAB refused run=%s count=%u\n", options->token, run_tab_count);
		fflush(stdout);
		return 0;
	}

	/* The tab's grid, which is never shown (every tab has one; its title is the picture's). */
	screen = malloc(sizeof(*screen));
	if (screen == NULL) {
		connection->ops->close(connection);
		errno = ENOMEM;
		return -1;
	}

	/* An empty grid of the window's size. */
	terminal_screen_init(screen, run->columns, run->rows);

	/* The tab, at the end, with its ID and the picture's title. */
	tab = &run_tabs[run_tab_count];
	memset(tab, 0, sizeof(*tab));
	tab->screen = screen;
	tab->connection = connection;
	tab->id = run_tab_next;
	tab->picture = picture;
	picture->title(connection, screen->title, sizeof(screen->title));
	run_title_copy(tab->title, sizeof(tab->title), screen->title);
	run_tab_next++;
	run_tab_count++;

	/* The picture fills the grid's place. */
	run_tell_size(run, connection);

	/* Succeeded: it is the active one. */
	run_tab_switch(run, run_tab_count - 1U);
	printf("ZTERM TAB new run=%s id=%u count=%u picture=1\n", options->token, tab->id, run_tab_count);
	fflush(stdout);
	return 0;
}

/* Takes a picture's news: its title, and its picture drawn again when its tab is shown. */
static void
run_picture_output(
	unsigned index,
	unsigned ready)
{
	struct run_tab *tab;

	/* Only news. */
	if ((ready & TERMINAL_READY_OUTPUT) == 0U)
		return;

	/* The title, which the tabs and the window show; the picture is drawn again. */
	tab = &run_tabs[index];
	tab->picture->title(tab->connection, tab->screen->title, sizeof(tab->screen->title));
	tab->screen->changed = 1;
}

/* Gives the active picture's tab the window's inputs queued for it, oldest first. */
static void
run_picture_inputs(void)
{
	struct run_tab *tab;
	const struct terminal_picture_event *event;
	unsigned index;
	unsigned pending_flags;

	/* Nothing queued, or no picture to take it. */
	if (run_window.picture_event_count == 0U)
		return;
	if (!run_window.picture_active || run_tab_count == 0U) {
		if (!run_window.view_active || run_tab_count == 0U)
			run_window.picture_event_count = 0U;
		return;
	}

	/* Each input in turn; the window's focus tells which tab has the keyboard. */
	tab = &run_tabs[run_active];
	for (index = 0U; index < run_window.picture_event_count; index++) {
		event = &run_window.picture_events[index];
		tab->picture->input(tab->connection, event);
		if (event->kind != TERMINAL_PICTURE_FOCUS)
			continue;
		run_picture_focused = 0U;
		if (event->pressed)
			run_picture_focused = tab->id;
	}

	/* All taken; if the picture marked itself dirty, draw in this round. */
	run_window.picture_event_count = 0U;
	pending_flags = tab->connection->ops->pending(tab->connection);
	if ((pending_flags & TERMINAL_READY_OUTPUT) != 0U)
		tab->screen->changed = 1;
}

/* Tells a picture's tab that it has the keyboard, or lost it. */
static void
run_picture_focus(
	unsigned index,
	int focused)
{
	struct terminal_picture_event event;
	struct run_tab *tab;

	/* Only a picture's tab. */
	tab = &run_tabs[index];
	if (tab->picture == NULL)
		return;

	/* The focus, as the window would give it. */
	memset(&event, 0, sizeof(event));
	event.kind = TERMINAL_PICTURE_FOCUS;
	event.pressed = focused;
	tab->picture->input(tab->connection, &event);

	/* Which tab has it now. */
	run_picture_focused = 0U;
	if (focused)
		run_picture_focused = tab->id;
}

/*
 * Draws the active picture's tab and shows it in the grid's place, when
 * it changed and the window can take a frame.  Returns 0, or -1 when the
 * drawing failed or memory ran out.
 */
static int
run_picture_frame(
	struct run_state *run)
{
	struct run_tab *tab;
	uint32_t *grown;
	size_t count;
	int asked;
	int wait;
	int status;
	int error;

	/* Nothing changed. */
	if (!run_screen->changed)
		return 0;

	/* The window has not taken the last frame yet: the picture waits for it. */
	wait = terminal_window_frame_wait(&run_window, terminal_clock());
	if (wait != 0)
		return 0;

	/* Pixels for the drawing's size. */
	count = (size_t)run->width * (size_t)run->height;
	if (count == 0U)
		return 0;
	if (count > run_picture_count) {
		grown = realloc(run_picture_pixels, count * sizeof(*grown));
		if (grown == NULL) {
			run->operation = "run_picture_frame";
			errno = ENOMEM;
			return -1;
		}
		run_picture_pixels = grown;
		run_picture_count = count;
	}

	/* The picture, at the drawing's size. */
	tab = &run_tabs[run_active];
	asked = terminal_window_frame_ask(&run_window, terminal_clock());
	status = tab->picture->draw(tab->connection, run_picture_pixels, run->width, run->height);
	if (status != 0) {
		run->operation = "terminal_picture_draw";
		errno = status;
		terminal_window_frame_shown(&run_window, asked, EIO);
		return -1;
	}

	/* Shown in the grid's place. */
	status = terminal_display_page(run_display, run_picture_pixels, run->width, run->height, NULL, 0U);
	run->operation = terminal_display_operation(run_display, &run->result);
	error = 0;
	if (status != 0)
		error = EIO;
	terminal_window_frame_shown(&run_window, asked, error);

	/* The window's buffers are all still with the compositor: draw again when one returns. */
	if (status == EBUSY) {
		run->present_busy = 1;
		return 0;
	}

	/* A drawing out of date is remade, and the picture drawn again. */
	if (status == EAGAIN) {
		run->present_busy = 0;
		run_window.resized = 1;
		return 0;
	}

	/* Any other failure ends the terminal. */
	if (status != 0)
		return -1;

	/* Succeeded: the picture is on the window. */
	run->present_busy = 0;
	run_screen->changed = 0;
	return 0;
}

/*
 * Opens a program's view tab for a connection at the end and makes it the
 * active one; a full window, or a connection without view ops, has no tab
 * (it is refused and closed).  Returns 0, or -1 with errno set when memory
 * runs out (the connection is then closed).
 */
static int
run_tab_view_open(
	const struct terminal_run_options *options,
	struct run_state *run,
	struct terminal_connection *connection)
{
	const struct terminal_view_ops *view;
	struct terminal_screen *screen;
	struct run_tab *tab;

	/* A full window, or a connection without view ops: the program keeps it another way. */
	view = connection->ops->view;
	if (view == NULL || run_tab_count == TERMINAL_TABS) {
		if (view != NULL && view->refuse != NULL)
			view->refuse(connection);
		connection->ops->close(connection);
		printf("ZTERM TAB refused run=%s count=%u\n", options->token, run_tab_count);
		fflush(stdout);
		return 0;
	}

	/* The tab's grid, which is never shown (every tab has one; its title is the view's). */
	screen = malloc(sizeof(*screen));
	if (screen == NULL) {
		connection->ops->close(connection);
		errno = ENOMEM;
		return -1;
	}

	/* An empty grid of the window's size. */
	terminal_screen_init(screen, run->columns, run->rows);

	/* The tab, at the end, with its ID and the view's title. */
	tab = &run_tabs[run_tab_count];
	memset(tab, 0, sizeof(*tab));
	tab->screen = screen;
	tab->connection = connection;
	tab->id = run_tab_next;
	tab->view = view;
	if (view->title != NULL)
		view->title(connection, screen->title, sizeof(screen->title));
	run_title_copy(tab->title, sizeof(tab->title), screen->title);
	run_tab_next++;
	run_tab_count++;

	/* The view fills the grid's place. */
	run_tell_size(run, connection);

	/* Succeeded: it is the active one. */
	run_tab_switch(run, run_tab_count - 1U);
	printf("ZTERM TAB new run=%s id=%u count=%u view=1\n", options->token, tab->id, run_tab_count);
	fflush(stdout);
	return 0;
}

/* Takes a view tab's news: its title, and its pixels drawn again when shown. */
static void
run_view_output(
	unsigned index,
	unsigned ready)
{
	struct run_tab *tab;

	/* Only news. */
	if ((ready & TERMINAL_READY_OUTPUT) == 0U)
		return;

	/* The title, which the tabs and the window show; the view is drawn again. */
	tab = &run_tabs[index];
	if (tab->view->title != NULL)
		tab->view->title(tab->connection, tab->screen->title, sizeof(tab->screen->title));
	tab->screen->changed = 1;
}

/* Gives the active view tab the window's inputs queued for it, oldest first. */
static void
run_view_inputs(void)
{
	struct run_tab *tab;
	const struct terminal_picture_event *event;
	unsigned index;
	unsigned pending_flags;

	/* Nothing queued, or no view to take it. */
	if (run_window.picture_event_count == 0U)
		return;
	if (!run_window.view_active || run_tab_count == 0U) {
		if (!run_window.picture_active || run_tab_count == 0U)
			run_window.picture_event_count = 0U;
		return;
	}

	/* Each input in turn; the window's focus tells which tab has the keyboard. */
	tab = &run_tabs[run_active];
	for (index = 0U; index < run_window.picture_event_count; index++) {
		event = &run_window.picture_events[index];
		if (tab->view->input != NULL)
			tab->view->input(tab->connection, event);
		if (event->kind != TERMINAL_PICTURE_FOCUS)
			continue;
		run_picture_focused = 0U;
		if (event->pressed)
			run_picture_focused = tab->id;
	}

	/* All taken; if the view marked itself dirty, draw in this round. */
	run_window.picture_event_count = 0U;
	pending_flags = tab->connection->ops->pending(tab->connection);
	if ((pending_flags & TERMINAL_READY_OUTPUT) != 0U)
		tab->screen->changed = 1;
}

/* Gives the active view tab the drag-and-drop events queued for it, answering enter and motion. */
static void
run_view_drops(void)
{
	struct run_tab *tab;
	const struct terminal_drop_event *event;
	unsigned actions;
	unsigned index;

	/* Nothing queued, or no view to take it. */
	if (!run_window.view_active || run_tab_count == 0U) {
		run_window.view_drop_count = 0U;
		return;
	}
	if (run_window.view_drop_count == 0U)
		return;

	/* Each drop event in turn; enter and motion answer the compositor with the view's accepted actions. */
	tab = &run_tabs[run_active];
	for (index = 0U; index < run_window.view_drop_count; index++) {
		event = &run_window.view_drops[index];
		actions = 0U;
		if (tab->view->drop != NULL)
			actions = tab->view->drop(tab->connection, &run_window, event);
		if (event->kind == TERMINAL_DROP_ENTER || event->kind == TERMINAL_DROP_MOTION)
			kl_window_answer_drop(run_window.kui, actions, actions);
		else if (event->kind == TERMINAL_DROP_DROP && tab->view->drop == NULL)
			kl_window_finish_drop(run_window.kui, 0U);
	}

	/* All taken. */
	run_window.view_drop_count = 0U;
}

/* Tells a view tab that it has the keyboard, or lost it. */
static void
run_view_focus(
	unsigned index,
	int focused)
{
	struct terminal_picture_event event;
	struct run_tab *tab;

	/* Only a view tab. */
	tab = &run_tabs[index];
	if (tab->view == NULL)
		return;

	/* The focus, as the window would give it. */
	memset(&event, 0, sizeof(event));
	event.kind = TERMINAL_PICTURE_FOCUS;
	event.pressed = focused;
	if (tab->view->input != NULL)
		tab->view->input(tab->connection, &event);

	/* Which tab has it now. */
	run_picture_focused = 0U;
	if (focused)
		run_picture_focused = tab->id;
}

/*
 * Draws the active view tab and shows it in the grid's place, when it
 * changed and the window can take a frame.  Returns 0, or -1 when the
 * drawing failed or memory ran out.
 */
static int
run_view_frame(
	struct run_state *run)
{
	struct terminal_view_state state;
	struct run_tab *tab;
	uint32_t *grown;
	size_t count;
	int asked;
	int wait;
	int status;
	int error;

	/* Nothing changed. */
	if (!run_screen->changed)
		return 0;

	/* The window has not taken the last frame yet: the view waits for it. */
	wait = terminal_window_frame_wait(&run_window, terminal_clock());
	if (wait != 0)
		return 0;

	/* Pixels for the drawing's size. */
	count = (size_t)run->width * (size_t)run->height;
	if (count == 0U)
		return 0;
	if (count > run_picture_count) {
		grown = realloc(run_picture_pixels, count * sizeof(*grown));
		if (grown == NULL) {
			run->operation = "run_view_frame";
			errno = ENOMEM;
			return -1;
		}
		run_picture_pixels = grown;
		run_picture_count = count;
	}

	/* What the view is drawn with. */
	memset(&state, 0, sizeof(state));
	state.scale = run->scale;
	state.theme = run->theme;
	state.pixels = run->pixels;

	/* The view, at the drawing's size. */
	tab = &run_tabs[run_active];
	asked = terminal_window_frame_ask(&run_window, terminal_clock());
	status = 0;
	if (tab->view->draw != NULL)
		status = tab->view->draw(tab->connection, &state, run_picture_pixels, run->width, run->height);
	if (status != 0) {
		run->operation = "terminal_view_draw";
		errno = status;
		terminal_window_frame_shown(&run_window, asked, EIO);
		return -1;
	}

	/* Shown in the grid's place. */
	status = terminal_display_page(run_display, run_picture_pixels, run->width, run->height, NULL, 0U);
	run->operation = terminal_display_operation(run_display, &run->result);
	error = 0;
	if (status != 0)
		error = EIO;
	terminal_window_frame_shown(&run_window, asked, error);

	/* The window's buffers are all still with the compositor: draw again when one returns. */
	if (status == EBUSY) {
		run->present_busy = 1;
		return 0;
	}

	/* A drawing out of date is remade, and the view drawn again. */
	if (status == EAGAIN) {
		run->present_busy = 0;
		run_window.resized = 1;
		return 0;
	}

	/* Any other failure ends the terminal. */
	if (status != 0)
		return -1;

	/* Succeeded: the view is on the window. */
	run->present_busy = 0;
	run_screen->changed = 0;
	return 0;
}

/* Copies the active view tab's selection to the clipboard. */
static void
run_view_copy(void)
{
	const struct terminal_view_ops *view;
	size_t length;
	char length_room[TYPED_LOG_ROOM];
	const char *said_length;

	/* Only a view with copy. */
	if (!run_window.view_active || run_tab_count == 0U)
		return;
	view = run_tabs[run_active].view;
	if (view == NULL || view->copy == NULL)
		return;

	/* The view's text, the terminal's clipboard from now on. */
	length = view->copy(run_tabs[run_active].connection, run_clipboard, sizeof(run_clipboard));
	if (length == 0U)
		return;
	run_clipboard_length = length;
	said_length = typed_log_bytes(length_room, run_clipboard_length);
	printf("ZTERM COPY%s\n", said_length);
	fflush(stdout);

	/* It is the selection other clients paste. */
	terminal_clipboard_set(&run_window, run_clipboard, run_clipboard_length);
}

/* Pastes the clipboard's text into the active view tab. */
static void
run_view_paste(void)
{
	const struct terminal_view_ops *view;
	int own;

	/* Only a view with paste. */
	if (!run_window.view_active || run_tab_count == 0U)
		return;
	view = run_tabs[run_active].view;
	if (view == NULL || view->paste == NULL)
		return;

	/* Another client's selection is received first (the terminal's own copy is already here). */
	own = terminal_clipboard_own(&run_window);
	if (!own)
		run_clipboard_length = terminal_clipboard_receive(&run_window, run_clipboard, sizeof(run_clipboard));

	/* Into the view. */
	view->paste(run_tabs[run_active].connection, run_clipboard, run_clipboard_length);
}

/*
 * Asks a tab's view and the program whether a user-initiated close of the
 * tab may proceed, and, for a shell with a program running, the user: the
 * question's bar is then shown, and asking again while it is shown is the
 * answer.  Switches to the tab and returns 0 when it keeps the tab open, or
 * returns 1 to allow closing.
 */
static int
run_confirm_tab_close(
	const struct terminal_run_options *options,
	struct run_state *run,
	unsigned index)
{
	struct run_tab *tab;
	int allow;
	int busy;

	/* Only a tab that is there. */
	if (index >= run_tab_count)
		return 1;
	tab = &run_tabs[index];

	/* Asked again while the question is shown for this tab. */
	if (run_window.close_open && !run_window.close_whole && run_window.close_tab == tab->id) {
		run_window.close_open = 0;
		return 1;
	}

	/* A view tab's own confirmation. */
	if (tab->view != NULL && tab->view->confirm_close != NULL) {
		allow = tab->view->confirm_close(tab->connection, &run_window);
		if (!allow) {
			run_tab_switch(run, index);
			return 0;
		}
	}

	/* The program's confirmation for any tab. */
	if (options->confirm_close != NULL) {
		allow = options->confirm_close(options->data, &run_window, tab->connection);
		if (!allow)
			return 0;
	}

	/* A program running in the shell: asked first. */
	busy = run_tab_busy(index);
	if (busy) {
		run_close_ask(run, index, 0);
		return 0;
	}

	/* Allowed. */
	return 1;
}

/*
 * Asks every open view tab and the program whether closing the window may
 * proceed, and the user when a program runs in a shell (the question's bar
 * on that tab, the active one first; asking again while it is shown is the
 * answer).  Switches to the blocking tab and returns 0 when one keeps the
 * window open, or returns 1 to allow closing.
 */
static int
run_confirm_window_close(
	const struct terminal_run_options *options,
	struct run_state *run)
{
	unsigned index;
	int allow;
	int busy;

	/* Asked again while the question is shown for the window. */
	if (run_window.close_open && run_window.close_whole) {
		run_window.close_open = 0;
		return 1;
	}

	/* Each open view tab. */
	for (index = 0U; index < run_tab_count; index++) {
		if (run_tabs[index].view == NULL || run_tabs[index].view->confirm_close == NULL)
			continue;
		allow = run_tabs[index].view->confirm_close(run_tabs[index].connection, &run_window);
		if (!allow) {
			run_tab_switch(run, index);
			return 0;
		}
	}

	/* The program's confirmation for the whole window. */
	if (options->confirm_close != NULL) {
		allow = options->confirm_close(options->data, &run_window, NULL);
		if (!allow)
			return 0;
	}

	/* A program running in a shell: asked first, on the active tab when it is one. */
	busy = run_tab_busy(run_active);
	if (busy) {
		run_close_ask(run, run_active, 1);
		return 0;
	}
	for (index = 0U; index < run_tab_count; index++) {
		busy = run_tab_busy(index);
		if (busy) {
			run_close_ask(run, index, 1);
			return 0;
		}
	}

	/* Allowed. */
	return 1;
}

/* Whether a shell's tab has a program running (one whose connection cannot tell has none). */
static int
run_tab_busy(
	unsigned index)
{
	const struct run_tab *tab;
	unsigned mode;
	int error;

	/* Only a grid's tab: the settings', a picture's and a view's ask their own way, or not at all. */
	if (index >= run_tab_count)
		return 0;
	tab = &run_tabs[index];
	if (tab->settings || tab->picture != NULL || tab->view != NULL)
		return 0;
	if (tab->connection == NULL || tab->connection->ops->mode == NULL)
		return 0;

	/* The connection's modes. */
	mode = 0U;
	error = tab->connection->ops->mode(tab->connection, &mode);
	if (error != 0)
		return 0;

	/* Succeeded: busy or not. */
	return (mode & TERMINAL_MODE_BUSY) != 0U;
}

/* Shows the question before closing on a tab (in place of the search bar), for the tab or the whole window. */
static void
run_close_ask(
	struct run_state *run,
	unsigned index,
	int whole)
{
	/* The tab the question is about is shown. */
	run_tab_switch(run, index);
	run_window.search_open = 0;
	run_window.search_found = 0;

	/* The question, looked at again in a while. */
	run_window.close_open = 1;
	run_window.close_answer = 0;
	run_window.close_whole = whole;
	run_window.close_tab = run_tabs[index].id;
	run->close_check = terminal_clock() + RUN_CLOSE_CHECK_MS;
	run_screen->changed = 1;
	printf("ZTERM CLOSE ask id=%u whole=%d\n", run_tabs[index].id, whole);
	fflush(stdout);
}

/*
 * Takes the question before closing away once its tab's program ended (when
 * the tab told something, and every half second), and draws the grid again
 * when the question came or went.
 */
static void
run_close_follow(
	struct run_state *run,
	const unsigned *ready)
{
	uint64_t now;
	int found;
	int busy;
	int due;

	/* The program looked at again when the tab wrote or ended, or its time came. */
	if (run_window.close_open) {
		now = terminal_clock();
		found = run_tab_find(run_window.close_tab);
		due = now >= run->close_check;
		if (found >= 0 && (unsigned)found < TERMINAL_TABS && (ready[found] & (TERMINAL_READY_OUTPUT | TERMINAL_READY_EXIT)) != 0U)
			due = 1;
		if (due) {
			run->close_check = now + RUN_CLOSE_CHECK_MS;
			busy = 0;
			if (found >= 0)
				busy = run_tab_busy((unsigned)found);
			if (!busy)
				run_window.close_open = 0;
		}
	}

	/* The bar came or went: the grid is drawn again. */
	if (run_window.close_open != run->close_shown) {
		run->close_shown = run_window.close_open;
		if (run_screen != NULL)
			run_screen->changed = 1;
	}
}
