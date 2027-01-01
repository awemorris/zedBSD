/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of terminal, a VT100 terminal in a window of libkeiland.
 *
 * screen.c keeps the character grid and interprets what the program on the
 * other end writes; width.c says how many cells a character takes;
 * marks.c keeps the combining characters drawn over a cell's own;
 * settings.c keeps the terminal's settings between runs; keys.c turns the
 * window's key codes into the bytes a program reads; font.c draws the
 * glyphs of a monospaced TrueType font into an atlas; render-build.c
 * turns the grid into the quads a frame draws; window.c holds the window
 * (libkeiland's application and window) and turns its input into the
 * terminal's; menu.c gives the window its menus (Shell, Edit, View,
 * Session, Help) through libkeiland; tabs.c gives it the window's tabs;
 * clipboard.c and primary.c paste, drop and drag through libkeiland's
 * window; run.c runs a connection for each tab and ties them together.
 *
 * What differs between the programs that share this terminal is behind
 * five boundaries, each chosen when the program is linked: the other end
 * of a tab (connection.h: connection-process.c runs a program on a
 * pseudo-terminal), the drawing (display.h: display-vulkan.c draws with
 * Vulkan through render.c, display-cpu.c with the processor through
 * render-cpu.c), the pacing of the frames (terminal_window_frame_*:
 * frame-wayland.c waits for the compositor's frame callback, frame-timer.c
 * for a fixed time), the settings kept between runs (terminal_settings_*)
 * and the program's entry (run.h: main.c calls terminal_run).
 */

#ifndef TERMINAL_H
#define TERMINAL_H

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>
#include <truetype/truetype.h>

#include "marks.h"
#include "pace.h"
#include "touch.h"
#include "width.h"

/* The other end of a tab (connection.h). */
struct terminal_connection;

/* The largest grid the terminal keeps, whatever the window's size. */
#define TERMINAL_MAX_COLUMNS	240U
#define TERMINAL_MAX_ROWS	100U

/*
 * The scrollback holds this many lines that scrolled off the top of the
 * screen at the greatest width, more on a narrower grid (its cells are
 * packed at the grid's width), and at most TERMINAL_HISTORY_ROWS.
 */
#define TERMINAL_HISTORY	1000U
#define TERMINAL_HISTORY_ROWS	8000U

/* How a row goes on in the next one (terminal_screen_line_wrap). */
#define TERMINAL_WRAP_NONE	0	/* it does not: a line break, or nothing, follows */
#define TERMINAL_WRAP_FULL	1	/* its last cell was written and the text went on */
#define TERMINAL_WRAP_SHORT	2	/* a wide character did not fit in its last cell, which is no text */

/* How many numeric parameters one control sequence keeps. */
#define TERMINAL_PARAMETERS	16

/* The longest OSC string kept (the rest is dropped), and the longest title one sets (UTF-8 bytes). */
#define TERMINAL_OSC		256U
#define TERMINAL_TITLE		128U

/* The space between the window's edge and the grid, in pixels at 100 % (the font's padding is it at the screen's scale). */
#define TERMINAL_PADDING	8U

/* The default colours: light grey on a dark blue-grey, as 0xRRGGBB. */
#define TERMINAL_FOREGROUND	0xdcdfe6U
#define TERMINAL_BACKGROUND	0x1d2230U

/* The background of selected cells, a muted blue. */
#define TERMINAL_SELECTION	0x3a5a98U

/*
 * The colour themes of View > Theme: the dark one the
 * terminal always had (TERMINAL_FOREGROUND on TERMINAL_BACKGROUND), a light
 * one, and white on black.  The cells keep the dark theme's colours for
 * the text's default ones; the drawing puts the theme's in their place.
 */
#define TERMINAL_THEME_DARK	0U
#define TERMINAL_THEME_LIGHT	1U
#define TERMINAL_THEME_CONTRAST	2U
#define TERMINAL_THEMES		3U

/* The room for the bytes typed and committed that wait to be written to the shell. */
#define TERMINAL_INPUT_BYTES	8192U

/* The longest text Edit > Find looks for, in bytes and in characters. */
#define TERMINAL_SEARCH_BYTES	128U
#define TERMINAL_SEARCH_LENGTH	64U

/* The font sizes zooming stays within, its step, and the sizes the View menu names. */
#define TERMINAL_PIXELS_MIN	8U
#define TERMINAL_PIXELS_MAX	32U
#define TERMINAL_PIXELS_STEP	2U
#define TERMINAL_PIXELS_SMALL	12U
#define TERMINAL_PIXELS_MEDIUM	16U
#define TERMINAL_PIXELS_LARGE	20U
#define TERMINAL_PIXELS_HUGE	24U

/* How many menu choices, and tab requests, wait for the main loop at most. */
#define TERMINAL_ACTIONS	16U

/* The most tabs (shells) one window has (ten, as far as the keys of the tabs' places reach), and the longest tab title. */
#define TERMINAL_TABS		10U
#define TERMINAL_TAB_TITLE	64U

/* How many pointer events wait for the main loop at most. */
#define TERMINAL_POINTER_EVENTS	32U

/* How many touch inputs wait for the main loop at most. */
#define TERMINAL_TOUCH_EVENTS	256U

/* How many inputs of a picture's tab wait for the main loop at most. */
#define TERMINAL_PICTURE_EVENTS	64U

/* How many drag-and-drop events of a view tab wait for the main loop at most. */
#define TERMINAL_VIEW_DROPS	16U

/* The kinds of a view tab's drag-and-drop events (terminal_drop_event). */
#define TERMINAL_DROP_ENTER	1U
#define TERMINAL_DROP_MOTION	2U
#define TERMINAL_DROP_LEAVE	3U
#define TERMINAL_DROP_DROP	4U

/*
 * The kinds of a picture's tab's inputs (connection.h): a key pressed or
 * released, text an input method typed, the pointer moved, a button
 * pressed or released, the wheel turned, the keyboard's focus coming or
 * going, and the pointer leaving the window.
 */
#define TERMINAL_PICTURE_KEY	1U
#define TERMINAL_PICTURE_TEXT	2U
#define TERMINAL_PICTURE_MOTION	3U
#define TERMINAL_PICTURE_BUTTON	4U
#define TERMINAL_PICTURE_AXIS	5U
#define TERMINAL_PICTURE_FOCUS		6U
#define TERMINAL_PICTURE_LEAVE		7U
#define TERMINAL_PICTURE_TOUCH_DOWN	8U
#define TERMINAL_PICTURE_TOUCH_MOVE	9U
#define TERMINAL_PICTURE_TOUCH_UP	10U
#define TERMINAL_PICTURE_TOUCH_CANCEL	11U

/*
 * The kinds of pointer events the main loop takes: the left button pressed or
 * released, a motion, the middle button's press, the second press of a finger's
 * long press (a double click held, whose drag grows by words), and the left
 * button given up for the context menu (its hold ends and what is selected
 * stays).
 */
#define TERMINAL_POINTER_PRESS		1U
#define TERMINAL_POINTER_RELEASE	2U
#define TERMINAL_POINTER_MOTION		3U
#define TERMINAL_POINTER_MIDDLE		4U
#define TERMINAL_POINTER_HOLD		5U
#define TERMINAL_POINTER_LET_GO		6U

/* What the titlebar asks of the tabs (tabs.c): none, a new tab, one chosen, one to close. */
#define TERMINAL_TAB_NONE	0U
#define TERMINAL_TAB_NEW	1U
#define TERMINAL_TAB_ACTIVATE	2U
#define TERMINAL_TAB_CLOSE	3U

/*
 * The actions the menus' items report (menu.c); the main loop carries them
 * out.  They are numbers of the terminal's own, apart from the items' IDs.
 */
enum terminal_action {
	TERMINAL_ACTION_NONE,
	TERMINAL_ACTION_NEW_WINDOW,
	TERMINAL_ACTION_CLOSE,
	TERMINAL_ACTION_COPY,
	TERMINAL_ACTION_PASTE,
	TERMINAL_ACTION_SELECT_ALL,
	TERMINAL_ACTION_ZOOM_IN,
	TERMINAL_ACTION_ZOOM_OUT,
	TERMINAL_ACTION_ZOOM_NORMAL,
	TERMINAL_ACTION_SIZE_SMALL,
	TERMINAL_ACTION_SIZE_MEDIUM,
	TERMINAL_ACTION_SIZE_LARGE,
	TERMINAL_ACTION_SIZE_HUGE,
	TERMINAL_ACTION_FULLSCREEN,
	TERMINAL_ACTION_INTERRUPT,
	TERMINAL_ACTION_END_OF_FILE,
	TERMINAL_ACTION_CLEAR,
	TERMINAL_ACTION_RESET,
	TERMINAL_ACTION_ABOUT,
	TERMINAL_ACTION_NEW_TAB,
	TERMINAL_ACTION_CLOSE_TAB,
	TERMINAL_ACTION_AMBIGUOUS_WIDE,
	TERMINAL_ACTION_FIND,
	TERMINAL_ACTION_FIND_NEXT,
	TERMINAL_ACTION_FIND_PREVIOUS,
	TERMINAL_ACTION_THEME_DARK,
	TERMINAL_ACTION_THEME_LIGHT,
	TERMINAL_ACTION_THEME_CONTRAST,
	TERMINAL_ACTION_INPUT_METHOD_OFF,
	TERMINAL_ACTION_FORGET_PASSPHRASES,
	TERMINAL_ACTION_SETTINGS,
	TERMINAL_ACTION_COPY_ON_SELECT,
	TERMINAL_ACTION_OPEN_SFTP,
	TERMINAL_ACTION_OPEN_VI,
	TERMINAL_ACTION_HIDE_X11_KEYBOARD
};

/*
 * The colours of a theme, as 0xRRGGBB: the text's default
 * foreground and background, the selection's background, a match's
 * background and the current match's, the text on a match, and the
 * search bar's background.
 */
struct terminal_theme {
	uint32_t foreground;
	uint32_t background;
	uint32_t selection;
	uint32_t match;
	uint32_t current;
	uint32_t match_text;
	uint32_t bar;
};

/*
 * One tab as the titlebar shows it: its ID (not 0) and its title.
 */
struct terminal_tab_view {
	uint32_t id;
	char title[TERMINAL_TAB_TITLE];
};

/* One thing the titlebar asked of the tabs: its kind (TERMINAL_TAB_*) and the tab (0 for a new one). */
struct terminal_tab_request {
	unsigned kind;
	uint32_t id;
};

/*
 * What the menus show of the terminal's state: whether something is
 * selected (Copy), whether the clipboard holds text (Paste), the font's
 * size (Zoom, Text Size), whether the window is fullscreen and whether
 * Ambiguous-width characters are wide, the theme, whether there is a
 * text to find again and whether the user turned
 * the input method off (Session > Disable Input Method).
 */
struct terminal_menu_state {
	int selection;
	int clipboard;
	unsigned pixels;
	int fullscreen;
	int ambiguous_wide;
	unsigned theme;
	int can_find_again;
	int input_method_off;
	int can_open_sftp;
	int hide_x11_keyboard;
};

/*
 * The terminal's own settings kept between runs (settings.c, the desktop's
 * settings terminal.* through libkeiland; the program's own file for
 * another program): whether Ambiguous-width characters are wide, the
 * font's size in pixels, the colour theme and whether the text the
 * pointer selects is copied to the clipboard as well.  All zero is the
 * default (a size of 0: the size the terminal is started with).
 */
struct terminal_settings {
	int ambiguous_wide;
	unsigned font_size;
	unsigned theme;
	int copy_on_select;
	int hide_x11_keyboard;
};

/* The keys' modes (terminal_window.key_modes): DECCKM's cursor keys and DECKPAM's keypad. */
#define TERMINAL_KEYS_CURSOR	0x1U
#define TERMINAL_KEYS_KEYPAD	0x2U

/* The modifier bits of wl_keyboard.modifiers, as the compositor reports them. */
#define TERMINAL_MODIFIER_SHIFT		0x01U
#define TERMINAL_MODIFIER_CONTROL	0x04U
#define TERMINAL_MODIFIER_ALT		0x08U

/*
 * One character cell of the grid.
 *
 * A wide character takes two cells; the second is a continuation with no
 * character of its own.  Combining characters are kept with the cell of
 * the character they follow.
 */
struct terminal_cell {
	/* The character shown, a Unicode code point. */
	uint32_t codepoint;

	/* Its colours, as 0xRRGGBB. */
	uint32_t foreground;
	uint32_t background;

	/* Nonzero for the right half of a wide character. */
	uint8_t continuation;

	/* The list of combining characters drawn over it (marks.h), 0 for none. */
	uint16_t marks;
};

/*
 * A cell the caller follows through a change of the grid's size: the
 * column and the line, numbered as the screen's lines are.
 */
struct terminal_place {
	unsigned column;
	unsigned long line;

	/* Set when the cell's text is no longer kept. */
	int gone;
};

/* A cell stays 16 bytes, as the grids and the scrollback hold very many: a larger one does not compile. */
typedef char terminal_cell_size_check[sizeof(struct terminal_cell) == 16U ? 1 : -1];

/*
 * What the main screen has to itself while a program has the alternate one:
 * its cells (as many as the grid has, row after row), its cursor, the place
 * ESC 7 saved and the colours of new characters.
 */
struct terminal_aside {
	struct terminal_cell cells[TERMINAL_MAX_COLUMNS * TERMINAL_MAX_ROWS];
	unsigned cursor_column;
	unsigned cursor_row;
	unsigned saved_column;
	unsigned saved_row;
	int wrap_pending;
	uint32_t foreground;
	uint32_t background;
	int inverse;
	int bold;

	/* How each row goes on in the next. */
	uint8_t row_wraps[TERMINAL_MAX_ROWS];
};

/*
 * The character grid and the state of the byte stream that fills it.
 *
 * One lives for the terminal's whole run; a change of the width lays the
 * rows that go on in the next one out again, and the rows the screen has
 * no room for go to the scrollback.
 */
struct terminal_screen {
	/* The grid's size in cells and its cells, row after row. */
	unsigned columns;
	unsigned rows;
	struct terminal_cell cells[TERMINAL_MAX_COLUMNS * TERMINAL_MAX_ROWS];

	/* Where the next character goes, and where ESC 7 saved it. */
	unsigned cursor_column;
	unsigned cursor_row;
	unsigned saved_column;
	unsigned saved_row;

	/*
	 * Nonzero while a character written in the last column has left the
	 * cursor there with its wrap still to come (the right margin of xterm
	 * and the VT100, terminfo's am and xenl).  The
	 * next printed character wraps first; a carriage return, a line feed,
	 * a move or an edit cancels the wrap, and SGR and the modes keep it.
	 */
	int wrap_pending;

	/* Whether the cursor is shown (DECTCEM, CSI ? 25 h / l). */
	int cursor_visible;

	/*
	 * Whether a program has the alternate screen (CSI ? 1049, ? 47, ? 1047),
	 * whose rows are never kept in the scrollback, and, while it does, the
	 * main screen that it left: it comes back when the program leaves.
	 */
	int alternate;
	struct terminal_aside aside;

	/*
	 * The keys' modes the program set: the cursor keys send ESC O, not
	 * ESC [ (DECCKM, CSI ? 1 h / l); the keypad sends its application
	 * sequences, not its characters (DECKPAM ESC =, DECKPNM ESC >); a paste
	 * is sent between ESC [ 200 ~ and ESC [ 201 ~ (bracketed paste,
	 * CSI ? 2004 h / l).  All are off after a reset.
	 */
	int cursor_keys_application;
	int keypad_application;
	int bracketed_paste;

	/* The rows scrolled by a line feed at the bottom (DECSTBM), inclusive. */
	unsigned scroll_top;
	unsigned scroll_bottom;

	/* The colours new characters get, and whether they are swapped (SGR 7). */
	uint32_t foreground;
	uint32_t background;
	int inverse;
	int bold;

	/*
	 * Whether Ambiguous-width characters written from now on take two cells
	 * (View > Treat Ambiguous-Width Characters as Wide).  Cells
	 * already written keep their width.
	 */
	int ambiguous_wide;

	/* The parser: 0 text, 1 after ESC, 2 in a CSI sequence, 3 in an OSC string, 4 after ESC of a string's end. */
	int parser_state;
	int parameters[TERMINAL_PARAMETERS];
	int parameter_count;
	int private_mode;

	/*
	 * The OSC string being read (its first TERMINAL_OSC - 1 bytes), and the
	 * title OSC 0 or 2 last set (empty until one is set).
	 */
	char osc[TERMINAL_OSC];
	unsigned osc_length;
	char title[TERMINAL_TITLE];

	/* A UTF-8 sequence in progress: the value so far, its least legal value and how many bytes remain. */
	uint32_t utf8_value;
	uint32_t utf8_minimum;
	unsigned utf8_remaining;

	/* Nonzero once a change needs a new frame. */
	int changed;

	/* Nonzero while the whole screen is selected (Edit > Select All), until a key is typed. */
	int selected;

	/*
	 * A range selected with the pointer: whether there is one,
	 * and its first and last cells (column, line) in reading order.  A line
	 * is numbered from the first the screen ever showed, so the range stays
	 * on its text while the text scrolls.
	 */
	int range;
	unsigned long range_from[2];
	unsigned long range_to[2];

	/*
	 * The scrollback: the lines that scrolled off the top of
	 * the whole screen, a ring of lines of as many cells as the grid is
	 * wide (TERMINAL_HISTORY, TERMINAL_HISTORY_ROWS), where the oldest
	 * line is in the ring and how many are kept.  scrolled counts every line that ever
	 * scrolled off, so the screen's row r is line scrolled + r and the
	 * oldest line kept is line scrolled - history_count.  view is how many
	 * lines back from the live screen the window shows (0: the live
	 * screen); new output keeps a view that is back on the same text.
	 * view_offset moves the text down by that many pixels
	 * within a line while the fingers scroll it smoothly (negative past the
	 * live screen, a line or more past the oldest line kept); the wheel and
	 * the keys set it back to 0.
	 */
	struct terminal_cell history[TERMINAL_HISTORY * TERMINAL_MAX_COLUMNS];
	/* How each row of the screen, and each line of the scrollback in its slot of the ring, goes on in the next. */
	uint8_t row_wraps[TERMINAL_MAX_ROWS];
	uint8_t history_wraps[TERMINAL_HISTORY_ROWS];
	unsigned history_first;
	unsigned history_count;
	unsigned long scrolled;
	unsigned view;
	int view_offset;
};

/*
 * One pointer event for the main loop: its kind
 * (TERMINAL_POINTER_*), where it was in the surface, in pixels, its time in
 * milliseconds and its serial (a press's starts a drag).
 */
struct terminal_pointer_event {
	unsigned kind;
	int32_t x;
	int32_t y;
	uint32_t time;
	uint32_t serial;
	uint32_t modifiers;
};

/*
 * One input of a picture's tab, as the window had it: its kind
 * (TERMINAL_PICTURE_*), a key's or a button's evdev code, whether it is
 * pressed (a focus: whether it came), where the pointer is (the window's
 * pixels), the wheel's distance and the text typed (UTF-8).
 */
struct terminal_picture_event {
	unsigned kind;
	uint32_t code;
	int pressed;
	int32_t id;
	int32_t x;
	int32_t y;
	double dx;
	double dy;
	uint32_t modifiers;
	char text[KL_WINDOW_TEXT_MAX];
};

/*
 * One drag-and-drop event for a program's view tab: its kind
 * (TERMINAL_DROP_*), the types offered (KL_DROP_*), where the pointer is
 * in the window (pixels) and the modifiers held.
 */
struct terminal_drop_event {
	unsigned kind;
	unsigned types;
	int32_t x;
	int32_t y;
	uint32_t modifiers;
};

/*
 * What a program's view tab is drawn with: the screen's scale in 96ths
 * (KL_SCALE_BASE is 100 %), the colour theme (TERMINAL_THEME_*) and the
 * terminal's font size at 96 dots an inch.
 */
struct terminal_view_state {
	unsigned scale;
	unsigned theme;
	unsigned pixels;
};

/*
 * The glyph atlas: every character drawn so far, one cell-sized slot each,
 * or two slots side by side for a character drawn two cells wide.
 *
 * The pixels live in an image the renderer owns; the atlas only decides
 * which slot holds which character and draws into the slot.  A character
 * with combining characters that its font has no composed form of has a
 * slot of its own, the characters drawn over the base.  Slot 0 is a solid
 * block the cursor is drawn with.
 */
struct terminal_font {
	/* The font file, kept in memory for the face, and the face. */
	void *data;
	size_t size;
	struct truetype_face *face;

	/*
	 * The fallback font, which draws the characters the face
	 * has no glyph for (CJK): its file, kept in memory, and its face (NULL
	 * without one).  It is drawn at the face's size.  fallback_chosen
	 * is set when the user chose the file (not the one the fonts'
	 * directory brings): it then draws its characters before the
	 * scripts' fonts.
	 */
	void *fallback_data;
	size_t fallback_size;
	struct truetype_face *fallback_face;
	int fallback_chosen;

	/*
	 * The colour emoji font, which draws in its own colours the characters
	 * neither the face nor the fallback has: its path (the caller's, NULL
	 * for none), whether it has been tried (it is opened the first time
	 * such a character is drawn, and a file that cannot be opened is not
	 * tried again), its file, kept in memory, and its face.
	 */
	const char *emoji_path;
	int emoji_tried;
	void *emoji_data;
	size_t emoji_size;
	struct truetype_face *emoji_face;

	/*
	 * The fonts of other scripts and of signs (libtruetype's enum
	 * truetype_script): the directory they are in (the caller's, set once
	 * the font is open, NULL for none), the scripts tried (bit script - 1;
	 * each is read the first time a character needs it), and for each its
	 * file, kept in memory, and its face (NULL without one).
	 */
	const char *script_directory;
	uint64_t scripts_tried;
	void *script_data[TRUETYPE_SCRIPTS];
	struct truetype_face *script_faces[TRUETYPE_SCRIPTS];

	/* The size glyphs are drawn at, in pixels. */
	unsigned pixels_size;

	/* The cell size in pixels and where the baseline is from the cell's top. */
	unsigned cell_width;
	unsigned cell_height;
	int baseline;

	/* The space between the window's edge and the grid in pixels: TERMINAL_PADDING at the screen's scale, set by the caller. */
	unsigned padding;

	/* The atlas image's size, its pixels (B8G8R8A8, borrowed from the renderer) and its row pitch. */
	unsigned atlas_width;
	unsigned atlas_height;
	unsigned char *pixels;
	size_t row_pitch;

	/*
	 * The box of the pixels written since the renderer last took them to
	 * the GPU's image, in pixels (left and top inclusive, right and bottom
	 * exclusive); empty when right is 0.  The renderer empties it.
	 */
	unsigned dirty_left;
	unsigned dirty_top;
	unsigned dirty_right;
	unsigned dirty_bottom;

	/* How many slots there are and how many are used. */
	unsigned slots;
	unsigned used;

	/*
	 * How many slots characters with combining characters have of their
	 * own, and how many table entries of such characters share another
	 * slot (terminal_font_cluster_slot keeps both to a part of the atlas).
	 */
	unsigned cluster_used;
	unsigned shared_used;

	/*
	 * The first of the two slots side by side that hold the replacement
	 * character two cells wide, which a wide character shows when the
	 * atlas is full.
	 */
	unsigned wide_replacement;

	/*
	 * The characters in the slots: an open-addressing table from code point
	 * to slot.  A character drawn two cells wide is a key of its own (the
	 * code point with FONT_WIDE_KEY), in the first of two slots side by
	 * side, so that the same character can be in narrow and wide cells.
	 * A character drawn with combining characters has the number of their
	 * list (marks.h) in the key's upper 32 bits.
	 */
	uint64_t *keys;
	uint32_t *values;
	unsigned table_size;

	/*
	 * Which slots hold a colour glyph, one byte a slot (nonzero for
	 * colour): such a slot holds the glyph's premultiplied colours rather
	 * than a coverage, and the quads that show it say so to the drawing.
	 */
	unsigned char *colours;
};

/*
 * The floats of one vertex (position and atlas place, then the two
 * colours), and the vertices of one quad.  The foreground's alpha is how
 * the atlas is read: 1 for a coverage between the two colours, 0 for a
 * colour glyph's own premultiplied colours over the background.
 */
#define TERMINAL_VERTEX_FLOATS	12U
#define TERMINAL_QUAD_VERTICES	6U

/* The most rows of a view the drawing keeps (a view between lines shows one more at each end). */
#define TERMINAL_RENDER_ROWS	(TERMINAL_MAX_ROWS + 4U)

/* A part of a frame's vertices that was built: its first vertex and how many. */
struct terminal_render_range {
	size_t first;
	size_t count;
};

/*
 * A row of the view as it was last drawn: the frame (row_frame) it was in,
 * where its vertices start and how many, and what they depend on besides
 * its cells: its place, the cursor's column on it (-1 for none), whether
 * that cursor is the block of kana input, whether the whole screen's
 * selection covers it, and the columns of the pointer's range on it (from
 * past to for none).  valid is clear for a row not kept.
 */
struct terminal_render_row {
	int valid;
	uint64_t frame;
	size_t first;
	size_t count;
	float y;
	long cursor;
	int kana;
	int selected;
	unsigned long range_from;
	unsigned long range_to;
};

/*
 * What every row's vertices depend on besides the row's own state: the
 * theme, the font, its face and sizes, how many glyphs its atlas holds
 * (fewer means the atlas started again), the blank's slot, the grid's and
 * the image's sizes.
 */
struct terminal_render_key {
	const void *theme;
	const void *font;
	const void *face;
	unsigned pixels_size;
	unsigned cell_width;
	unsigned cell_height;
	unsigned atlas_width;
	unsigned atlas_height;
	unsigned used;
	unsigned blank;
	unsigned columns;
	unsigned rows;
	uint32_t width;
	uint32_t height;
};

/*
 * The quads of a frame (render-build.c), which the drawing shows: every
 * cell of the grid, the cursor, the search bar and the input method's
 * composed text as two triangles of six vertices that sample the glyph
 * atlas.
 *
 * One lives as long as the drawing that owns it.  Rows the same as in the
 * frame before, at the same place, are not built again: their vertices
 * stay where the frame before built them.  The parts built (ranges) are
 * what the drawing has to take again; a list that fills hands its next
 * part to store at once.
 */
struct terminal_build {
	/* The vertices, TERMINAL_VERTEX_FLOATS floats each, and how many fit. */
	float *vertices;
	size_t capacity;

	/* The parts of the frame's vertices built, in order, and how many. */
	struct terminal_render_range ranges[TERMINAL_RENDER_ROWS + 1U];
	unsigned range_count;

	/*
	 * The rows of the view as they were last built (rows, their cells in
	 * row_cells, TERMINAL_MAX_COLUMNS a row): a row the same as in the
	 * frame before, at the same place, is neither built nor stored again.
	 * row_frame counts the frames; what every row depends on beside its
	 * own state is kept in row_key, and a change of it drops them all
	 * (key_changed says the last frame's key changed).
	 */
	struct terminal_render_row *rows;
	struct terminal_cell *row_cells;
	uint64_t row_frame;
	struct terminal_render_key row_key;
	int key_changed;

	/* The size of the frame, in pixels, which the drawing sets before each frame. */
	uint32_t width;
	uint32_t height;

	/* Stores a part at once when the list of parts is full (the drawing's). */
	void (*store)(void *data, size_t first, size_t count);
	void *store_data;
};

/*
 * The window: libkeiland's application and its window (the
 * connection, the toplevel, the seat's input, the key repeat, the menus,
 * the tabs, the selections and drag and drop; the drawing shows the frames
 * on it), and what its input has left for the main loop.
 */
struct terminal_window {
	/* libkeiland's application and window. */
	struct kl_app *app;
	struct kl_window *kui;

	/* The touch inputs not yet taken by the main loop, oldest first (a full queue drops the newest). */
	struct terminal_touch_event touches[TERMINAL_TOUCH_EVENTS];
	unsigned touch_count;

	/* Where the pointer is over the surface (pixels), and its events not yet taken by the main loop. */
	int32_t pointer_x;
	int32_t pointer_y;
	struct terminal_pointer_event pointer_events[TERMINAL_POINTER_EVENTS];
	unsigned pointer_event_count;

	/* The size the compositor asked for, and whether it changed since it was last taken. */
	uint32_t width;
	uint32_t height;
	int resized;

	/* The scale the window is drawn at (in 96ths, kl_window_scale), and whether it changed since it was last taken. */
	unsigned scale;
	int rescaled;

	/* Whether the compositor asked the window to close. */
	int closed;

	/* The modifiers held, in the bits of wl_keyboard.modifiers (TERMINAL_MODIFIER_*). */
	uint32_t modifiers;

	/*
	 * The keys' modes of the active tab's program (TERMINAL_KEYS_*), which
	 * the main loop sets before the keys are read: they choose the bytes
	 * the cursor keys and the keypad send.
	 */
	unsigned key_modes;

	/*
	 * The bytes the keys pressed since the last read produced, for the
	 * shell; room for the longest commit of an input method (4000 bytes,
	 * given as several texts) with what was typed before it.
	 */
	unsigned char input[TERMINAL_INPUT_BYTES];
	size_t input_length;

	/*
	 * The input method's text being composed (text-input-v3
	 * through libkeiland's window): shown over the cells from the cursor
	 * until it is committed (its bytes then go to the shell like typed
	 * keys) or replaced; empty for none.  preedit_begin and preedit_end
	 * are the byte range of the segment being converted (-1, or equal,
	 * when there is none); preedit_changed says the main loop has to draw
	 * it again.
	 */
	char preedit[KL_WINDOW_PREEDIT_MAX];
	int32_t preedit_begin;
	int32_t preedit_end;
	int preedit_changed;

	/* The user's language changed; the main loop draws the bars over the grid in the new words. */
	int language_changed;

	/*
	 * Whether the keys type kana (kl_window_text_mode, read once a round):
	 * the cursor is then a blue block over the next character.
	 */
	int kana;

	/*
	 * Whether the active connection reads a secret (run.c tells the text
	 * input so): nothing composed is shown, and what the text input sends
	 * is not logged.
	 */
	int text_secret;

	/*
	 * The input method's committed texts, one after another while nothing
	 * else went to the shell, kept so that a deletion before the cursor
	 * (the on-screen keyboard's voice key replaces the kana it sent last,
	 * an input method takes a commit back) can be typed as that many
	 * characters' Backspace, and told to the text input as what stands
	 * before the cursor; the oldest characters go when the room is full.
	 * Empty once anything else went to the shell or another tab took over.
	 */
	char last_commit[KL_TEXT_SURROUNDING_MAX];

	/*
	 * The view's scrolling the main loop has not yet carried out:
	 * wheel notches and Shift+Page Up or Down pages, each
	 * positive going back into the scrollback and negative toward the live
	 * screen; wheel is the wheel's distance not yet a whole notch.
	 */
	int scroll_notches;
	int scroll_pages;
	double wheel;

	/* Whether the compositor last configured the window fullscreen. */
	int fullscreen;

	/* The colour theme the window is drawn in (TERMINAL_THEME_*). */
	unsigned theme;

	/*
	 * Edit > Find: whether the search bar is open (the keys
	 * then edit the text looked for instead of going to the shell), the
	 * text (UTF-8, search_length bytes), whether it changed since the main
	 * loop last looked, and a step the main loop has yet to take (1 to the
	 * next older match, -1 to the next newer, 0 none).  The main loop
	 * answers with the match it found (search_found; its line, its first
	 * column and how many cells it covers), which the drawing marks.
	 * search_kept is set while the bar shows the text of the search before,
	 * selected: what is typed takes its place.
	 */
	int search_open;
	int search_kept;
	char search_query[TERMINAL_SEARCH_BYTES];
	size_t search_length;
	int search_edited;
	int search_step;
	int search_found;
	unsigned long search_line;
	unsigned search_column;
	unsigned search_cells;

	/*
	 * The question before closing a tab or the window while a program runs
	 * in it (run.c): whether its bar is shown (the keys then answer it
	 * instead of going to the shell), whether the answer was to close, and
	 * what is to close: the whole window, or the tab of the ID (which is
	 * also the tab the bar is shown on).
	 */
	int close_open;
	int close_answer;
	int close_whole;
	uint32_t close_tab;

	/*
	 * The tabs in the titlebar (tabs.c): the tabs and the active one as
	 * last shown (and whether ever shown), and what the titlebar asked and
	 * the main loop has not yet carried out, oldest first.
	 */
	struct terminal_tab_view tabs_shown[TERMINAL_TABS];
	unsigned tabs_shown_count;
	uint32_t tabs_shown_active;
	int tabs_sent;
	struct terminal_tab_request tab_requests[TERMINAL_ACTIONS];
	unsigned tab_request_count;

	/*
	 * The menus (menu.c): whether the window shows them (not without the
	 * compositor's System Menu), whether they have Session > Disable Input
	 * Method and Session > Forget Remembered Passphrases, whether Alt+F11 is
	 * the shortcut of View > Treat Ambiguous-Width
	 * Characters as Wide and whether Alt+Enter is View > Fullscreen's in the
	 * place of F11 (the program asked for them before they open), the
	 * state they last showed, and the actions chosen but not yet carried
	 * out, oldest first.
	 */
	int menu_shown;
	int input_method_item;
	int ambiguous_wide_key;
	int fullscreen_alt_enter;
	int forget_item;
	struct terminal_menu_state menu_state;
	uint32_t actions[TERMINAL_ACTIONS];
	unsigned action_count;

	/* A drop on the window waiting for the main loop to paste it (clipboard.c). */
	int drop_pending;

	/*
	 * The settings tab (settings-page.c): whether it is the active tab
	 * (the window's input then goes to its widgets), and whether the menus
	 * have Shell > Settings (the program gave the tab what it needs).
	 */
	int page_active;
	int settings_item;
	int new_window_item;
	int open_sftp_item;
	int open_vi_item;
	int hide_x11_keyboard_item;
	int open_vi_requested;
	char open_vi_path[1024];
	int refuse_terminal_drop;

	/*
	 * A picture's tab (connection.h): whether it is the active tab (the
	 * window's keys, text and pointer then go to it as they are), and its
	 * inputs not yet taken by the main loop, oldest first (a motion takes
	 * the place of a motion just before it; a full queue drops the
	 * newest).
	 */
	int picture_active;
	struct terminal_picture_event picture_events[TERMINAL_PICTURE_EVENTS];
	unsigned picture_event_count;

	/*
	 * A program's view tab (connection.h): whether it is the active tab,
	 * its drag-and-drop events not yet taken by the main loop, and whether
	 * a drop on a non-view tab is waiting to be refused when
	 * refuse_terminal_drop is set.
	 */
	int view_active;
	struct terminal_drop_event view_drops[TERMINAL_VIEW_DROPS];
	unsigned view_drop_count;
	int view_drop_pending;

	/* Whether the window has the keyboard's focus (it has when it opens). */
	int focused;

	/*
	 * The pacing of the frames (pace.h): what the pacing's implementation
	 * awaits for the frame last shown (frame-wayland.c: the compositor's
	 * frame callback, NULL when none is awaited), and the state it keeps
	 * with the inputs.
	 */
	void *pace_callback;
	struct terminal_pace pace;
};

/* The clipboard, drops and drags (clipboard.c). */
void terminal_clipboard_set(struct terminal_window *window, const char *text, size_t length);
int terminal_clipboard_own(const struct terminal_window *window);
int terminal_clipboard_has_text(const struct terminal_window *window);
size_t terminal_clipboard_receive(struct terminal_window *window, char *text, size_t size);
size_t terminal_clipboard_drop(struct terminal_window *window, char *text, size_t size);
void terminal_clipboard_drag(struct terminal_window *window, const char *text, size_t length, uint32_t serial);

/* The primary selection (primary.c). */
void terminal_primary_set(struct terminal_window *window, const char *text, size_t length);
size_t terminal_primary_receive(struct terminal_window *window, char *text, size_t size);

/* The character grid (screen.c). */
void terminal_screen_init(struct terminal_screen *screen, unsigned columns, unsigned rows);
void terminal_screen_set_ambiguous_wide(struct terminal_screen *screen, int ambiguous_wide);
void terminal_screen_resize(struct terminal_screen *screen, unsigned columns, unsigned rows);
void terminal_screen_resize_places(struct terminal_screen *screen, unsigned columns, unsigned rows, struct terminal_place *places, unsigned count);
int terminal_screen_line_wrap(const struct terminal_screen *screen, unsigned long line);
void terminal_screen_write(struct terminal_screen *screen, const unsigned char *bytes, size_t length);
struct terminal_cell *terminal_screen_cell(struct terminal_screen *screen, unsigned column, unsigned row);
struct terminal_cell *terminal_screen_line_cell(struct terminal_screen *screen, unsigned column, unsigned long line);
unsigned long terminal_screen_view_line(const struct terminal_screen *screen, unsigned row);
int terminal_screen_scroll_view(struct terminal_screen *screen, int lines);
size_t terminal_screen_text(struct terminal_screen *screen, char *text, size_t size);
int terminal_screen_in_range(const struct terminal_screen *screen, unsigned column, unsigned long line);

/* Finding text in the scrollback and the screen (search.c). */
size_t terminal_search_decode(const char *text, size_t length, uint32_t *query, size_t capacity);
unsigned terminal_search_bar_column(const char *text, size_t length, int ambiguous_wide);
int terminal_search_find(struct terminal_screen *screen, const uint32_t *query, size_t count, unsigned long line, unsigned column, int direction, unsigned long *found_line, unsigned *found_column, unsigned *cells);
int terminal_search_line(struct terminal_screen *screen, const uint32_t *query, size_t count, unsigned long line, unsigned char *marks);
void terminal_search_show(struct terminal_screen *screen, unsigned long line);

/* The settings kept between runs (settings.c). */
void terminal_settings_load(struct terminal_settings *settings);
int terminal_settings_save(const struct terminal_settings *settings);

/* The key codes (keys.c). */
size_t terminal_key_bytes(uint32_t key, uint32_t modifiers, unsigned modes, unsigned char *bytes, size_t size);
int terminal_key_keypad(uint32_t key);

/* The glyph atlas (font.c). */
int terminal_font_open(struct terminal_font *font, const char *path, const char *companion, unsigned pixels);
int terminal_font_attach(struct terminal_font *font, unsigned char *pixels, size_t row_pitch, unsigned width, unsigned height);
int terminal_font_resize(struct terminal_font *font, unsigned pixels);
int terminal_font_fallback(struct terminal_font *font, const char *path);
void terminal_font_emoji(struct terminal_font *font, const char *path);
int terminal_font_colour(const struct terminal_font *font, unsigned slot);
unsigned terminal_font_slot(struct terminal_font *font, uint32_t codepoint);
unsigned terminal_font_wide_slot(struct terminal_font *font, uint32_t codepoint);
unsigned terminal_font_cluster_slot(struct terminal_font *font, uint32_t codepoint, unsigned marks, unsigned cells);
void terminal_font_close(struct terminal_font *font);

/* The quads of a frame (render-build.c). */
int terminal_build_open(struct terminal_build *build);
uint32_t terminal_build_frame(struct terminal_build *build, struct terminal_screen *screen, struct terminal_font *font, const struct terminal_window *window);
const struct terminal_theme *terminal_build_theme(const struct terminal_window *window);
void terminal_build_close(struct terminal_build *build);

/* The window (window.c). */
int terminal_window_open(struct terminal_window *window, const char *display, const char *application, const char *title, unsigned present, uint32_t width, uint32_t height);
int terminal_window_dispatch(struct terminal_window *window, struct terminal_connection *const *connections, unsigned count, int timeout, unsigned *ready);
void terminal_window_close(struct terminal_window *window);
void terminal_window_type(struct terminal_window *window, const char *bytes, size_t length);
void terminal_window_set_fullscreen(struct terminal_window *window, int fullscreen);
void terminal_window_set_cursor_hidden(struct terminal_window *window, int hidden);
uint64_t terminal_clock(void);
int terminal_perf_on(void);
uint64_t terminal_perf_now_us(void);
void terminal_perf_step(const char *step, unsigned bytes);

/* The pacing of the frames (frame-wayland.c or frame-timer.c). */
int terminal_window_frame_wait(const struct terminal_window *window, uint64_t now);
int terminal_window_frame_ask(struct terminal_window *window, uint64_t now);
void terminal_window_frame_shown(struct terminal_window *window, int asked, int error);
void terminal_window_frame_forget(struct terminal_window *window);

/* The tabs in the titlebar (tabs.c). */
void terminal_tabs_show(struct terminal_window *window, const struct terminal_tab_view *tabs, unsigned count, uint32_t active);
void terminal_tabs_input(struct terminal_window *window, const struct kl_window_event *event);
int terminal_tabs_take(struct terminal_window *window, struct terminal_tab_request *request);

/* The menus (menu.c). */
int terminal_menu_open(struct terminal_window *window, const struct terminal_menu_state *state);
void terminal_menu_refresh(struct terminal_window *window, const struct terminal_menu_state *state);
uint32_t terminal_menu_take(struct terminal_window *window);
void terminal_menu_chosen(struct terminal_window *window, const struct kl_window_event *event);
void terminal_menu_context(struct terminal_window *window, int x, int y);
void terminal_menu_close(struct terminal_window *window);
void terminal_menu_language(struct terminal_window *window);

#endif
